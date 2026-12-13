#include "volume_commands.hpp"
#include "storage_session.hpp"
#include "resize_journal.hpp"
#include "resize_transaction.hpp"
#include "resize_backing.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <system_error>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
[[noreturn]] void fail(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

class Fd {
    int fd_;
public:
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) fail("Open file"); }
    ~Fd() { close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
};

class LockedFile {
    Fd fd_;
public:
    explicit LockedFile(const fs::path& path)
        : fd_(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)) {
        struct stat st {};
        if (fstat(fd_.get(), &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
            st.st_uid != 0 || (st.st_mode & 077) || st.st_size <= 0 || st.st_size > 8192 ||
            flock(fd_.get(), LOCK_EX | LOCK_NB))
            throw std::runtime_error("Invalid or busy volume configuration");
    }
    std::string read_all() const {
        std::array<char, 4096> buf{};
        std::string result;
        for (;;) {
            const auto n = read(fd_.get(), buf.data(), buf.size());
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) fail("Read volume configuration");
            if (!n) return result;
            result.append(buf.data(), static_cast<std::size_t>(n));
            if (result.size() > 8192) throw std::runtime_error("Volume configuration too large");
        }
    }
    bool formatted(const std::string& id) const {
        std::array<char, 64> actual{};
        const auto n = fgetxattr(fd_.get(), "user.stratum.formatted", actual.data(), actual.size());
        if (n < 0 && errno == ENODATA) return false;
        if (n < 0) fail("Read format marker");
        if (std::string_view(actual.data(), static_cast<std::size_t>(n)) != id)
            throw std::runtime_error("Invalid format marker");
        return true;
    }
    void record_format(const std::string& id) {
        if (fsetxattr(fd_.get(), "user.stratum.formatted", id.data(), id.size(), XATTR_CREATE) ||
            fsync(fd_.get())) fail("Persist format marker");
    }
};

std::uint64_t size_value(const std::string& input) {
    std::uint64_t n{};
    const auto r = std::from_chars(input.data(), input.data() + input.size(), n);
    if (r.ec != std::errc{} || r.ptr != input.data() + input.size() || !n)
        throw std::runtime_error("Invalid configured size");
    return n;
}

void check_directory(const fs::path& path, bool traversable = false) {
    verify_privileged_directory(path);
    struct stat st {};
    if (lstat(path.c_str(), &st) ||
        ((st.st_mode & 0777) != 0700 && !(traversable && (st.st_mode & 0777) == 0711)))
        throw std::runtime_error("Expected a private, root-owned volume directory");
}

void check_file(const fs::path& path, std::uint64_t expected_size, const std::string& id, bool reserved) {
    Fd fd(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat st {};
    if (fstat(fd.get(), &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
        st.st_uid != 0 || (st.st_mode & 077) || st.st_size <= 0 ||
        static_cast<std::uint64_t>(st.st_size) != expected_size)
        throw std::runtime_error("Backing file missing, unsafe or incorrectly sized: " + path.string());
    const auto expected = id + ":" + path.filename().string();
    std::array<char, 128> actual{};
    const auto n = fgetxattr(fd.get(), "user.stratum.identity", actual.data(), actual.size());
    if (n < 0 || std::string_view(actual.data(), static_cast<std::size_t>(n)) != expected)
        throw std::runtime_error("Backing file volume identity mismatch: " + path.string());
    if (reserved && (st.st_blocks < 0 || static_cast<std::uint64_t>(st.st_blocks) < expected_size / 512))
        throw std::runtime_error("Backing file has lost its space reservation: " + path.string());
}

std::string mountinfo_path(const fs::path& path) {
    std::string result;
    for (char ch : path.string()) {
        if (ch == ' ') result += "\\040";
        else if (ch == '\\') result += "\\134";
        else result += ch;
    }
    return result;
}

// Only the exact managed ext4 mount is eligible for unmounting.
bool mounted_at(const fs::path& target, const fs::path& device = {}) {
    std::ifstream input("/proc/self/mountinfo");
    if (!input) throw std::runtime_error("Cannot inspect mount table");
    const auto expected = mountinfo_path(target);
    unsigned matches = 0;
    struct stat block {};
    if (!device.empty() && (lstat(device.c_str(), &block) || !S_ISBLK(block.st_mode)))
        throw std::runtime_error("Invalid mapped block device");
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string id, parent, dev, root, point, options, token, type;
        if (!(fields >> id >> parent >> dev >> root >> point >> options))
            throw std::runtime_error("Invalid mount table entry");
        if (point != expected) continue;
        ++matches;
        while (fields >> token && token != "-") {}
        if (!(fields >> type) || device.empty() || root != "/" || type != "ext4" ||
            dev != std::to_string(major(block.st_rdev)) + ":" + std::to_string(minor(block.st_rdev)))
            throw std::runtime_error("Data path contains an unrelated mount");
    }
    if (input.bad() || matches > 1) throw std::runtime_error("Ambiguous mount table");
    return matches == 1;
}

void verify_mountpoint(const fs::path& target) {
    check_directory(target);
    if (!fs::is_empty(target)) throw std::runtime_error("Data directory is not empty");
}

std::string filesystem_uuid(const std::string& id) {
    return id.substr(0,8) + "-" + id.substr(8,4) + "-" + id.substr(12,4) + "-" +
           id.substr(16,4) + "-" + id.substr(20,12);
}

void verify_filesystem(const fs::path& device, const std::string& id, bool flush = false) {
    Fd fd(open(device.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat st {};
    if (fstat(fd.get(), &st) || !S_ISBLK(st.st_mode)) throw std::runtime_error("Invalid filesystem device");
    std::array<unsigned char, 1024> sb{};
    ssize_t n;
    do { n = pread(fd.get(), sb.data(), sb.size(), 1024); } while (n < 0 && errno == EINTR);
    if (n != static_cast<ssize_t>(sb.size()) || sb[56] != 0x53 || sb[57] != 0xef)
        throw std::runtime_error("Expected an initialized ext4 filesystem");
    constexpr char hex[] = "0123456789abcdef";
    std::string actual;
    for (unsigned i = 104; i < 120; ++i) { actual += hex[sb[i] >> 4]; actual += hex[sb[i] & 15]; }
    if (actual != id) throw std::runtime_error("Filesystem UUID does not match the volume");
    if (flush && fsync(fd.get())) fail("Flush formatted filesystem");
}

void format_new(const fs::path& device, const std::string& id, VolumeOwner owner) {
    // No force flag, no PATH lookup, no shell and no inherited environment.
    const auto uuid = filesystem_uuid(id);
    const std::string options = "nodiscard,lazy_itable_init=0,lazy_journal_init=0,root_perms=0700,root_owner=" +
        std::to_string(owner.uid) + ":" + std::to_string(owner.gid);
    verify_privileged_directory("/usr/bin");
    struct stat st {};
    if (lstat("/usr/bin/mkfs.ext4", &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022))
        throw std::runtime_error("Trusted /usr/bin/mkfs.ext4 is unavailable");
    const pid_t pid = fork();
    if (pid < 0) fail("Start filesystem formatter");
    if (pid == 0) {
        char tool[] = "/usr/bin/mkfs.ext4";
        char quiet[] = "-q", opt[] = "-U", extended[] = "-E";
        char* args[] = {tool, quiet, opt, const_cast<char*>(uuid.c_str()), extended,
                        const_cast<char*>(options.c_str()), const_cast<char*>(device.c_str()), nullptr};
        char lang[] = "LC_ALL=C";
        char* env[] = {lang, nullptr};
        execve(tool, args, env);
        _exit(127);
    }
    int status{};
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) fail("Wait for filesystem formatter");
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error("Initial format failed; volume remains uninitialized");
    verify_filesystem(device, id, true);
}

void attach(const fs::path& device, const fs::path& target, const std::string& id) {
    if (mounted_at(target, device)) return;
    verify_mountpoint(target);
    verify_filesystem(device, id);
    if (mount(device.c_str(), target.c_str(), "ext4", MS_NOSUID | MS_NODEV, nullptr))
        fail("Open filesystem");
}
}

bool in_test_guest() {
    std::ifstream input("/proc/cmdline");
    std::string token;
    while (input >> token) if (token == "stratum.lifecycle_test=1") return true;
    return false;
}

void require_lifecycle() {
    if (getuid() == 0 && geteuid() == 0) {
        if (in_test_guest()) return;
#ifdef STRATUM_NATIVE_PILOT
        return;
#endif
    }
#ifdef STRATUM_NATIVE_PILOT
    throw std::runtime_error("Native pilot lifecycle requires a real root administrator, not a setuid executable");
#else
    throw std::runtime_error("Volume lifecycle is currently available only in the isolated test guest");
#endif
}

void verify_privileged_directory(const fs::path& directory) {
    if (!directory.is_absolute() || directory != directory.lexically_normal() ||
        fs::canonical(directory) != directory)
        throw std::runtime_error("Privileged paths must be absolute and contain no symlinks");
    for (auto path = directory; ; path = path.parent_path()) {
        struct stat st {};
        if (lstat(path.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022))
            throw std::runtime_error("Privileged paths require root-owned, non-writable ancestors: " + path.string());
        if (path == path.root_path()) break;
    }
    const auto text = directory.string();
    if (std::any_of(text.begin(), text.end(), [](unsigned char ch){ return ch < 32 || ch == 127; }))
        throw std::runtime_error("Invalid directory path");
}

int volume_command(std::string_view command, const char* directory, VolumeOwner owner) {
    require_lifecycle();
    const auto dir = fs::absolute(directory).lexically_normal();
    if (dir.filename() != "stratum-origin") throw std::runtime_error("Expected a stratum-origin directory");
    check_directory(dir, true);
    stratum::VolumeLock lifecycle(dir);
    LockedFile lock(dir / "volume.conf");
    if (lifecycle.pending())
        throw std::runtime_error("Pending resize intent; normal lifecycle blocked pending recovery");
    std::istringstream stream(lock.read_all());
    std::map<std::string, std::string> values;
    std::string line;
    while (std::getline(stream, line)) {
        const auto split = line.find('=');
        if (split == std::string::npos || split == 0 ||
            !values.emplace(line.substr(0, split), line.substr(split + 1)).second)
            throw std::runtime_error("Invalid or duplicate configuration field");
    }
    if (values.size() != 7 || (values.at("version") != "2" && values.at("version") != "3") ||
        values.at("state") != "prepared") throw std::runtime_error("Unsupported volume configuration");
    const bool full = values.at("version") == "3";
    if (!full && !in_test_guest()) throw std::runtime_error("Raw test volumes are not supported by native lifecycle");
    const auto& id = values.at("id");
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("Invalid volume identity");
    const fs::path fast(values.at("cache_directory"));
    if (!fast.is_absolute() || fast.filename() != "stratum-cache")
        throw std::runtime_error("Invalid cache directory");
    check_directory(fast);
    const auto origin = dir / "origin.img", cache = fast / "cache.img", meta = fast / "metadata.img";
    // A lost allocation reservation must not prevent closing a verified mapping.
    // File identity, size and mapping dependency checks still apply.
    const bool reserved = full && command != "close";
    check_file(origin, size_value(values.at("origin_bytes")), id, reserved);
    check_file(cache, size_value(values.at("cache_bytes")), id, reserved);
    check_file(meta, size_value(values.at("metadata_bytes")), id, reserved);
    const auto query = [&](bool remove = false, bool stats = false) {
        return stratum::StorageSession::status(origin, cache, meta, id, remove, stats);
    };
    const auto state = query();
    if (!full) {
        if (command == "initialize") throw std::runtime_error("Cannot format a prepared raw test volume");
        if (command == "close") std::cout << query(true) << '\n';
        else if (command == "status" || state != "Closed") std::cout << state << '\n';
        else {
            stratum::StorageSession session(origin, cache, meta, id);
            const auto device = session.device().string();
            session.persist();
            std::cout << "Open: " << device << '\n';
        }
        return 0;
    }
    const auto target = dir / "data";
    const bool formatted = lock.formatted(id);
    const fs::path current = state == "Closed" ? fs::path{} : fs::path(state.substr(6));
    if (command == "status") {
        const bool mounted = mounted_at(target, current);
        const auto report = current.empty() ? "Closed" : query(false, true);
        if (!terminal::enabled()) {
            std::cout << report << "\nFilesystem: "
                      << (!formatted ? "uninitialized" : mounted ? "mounted" : "not mounted")
                      << "\nData: " << target.string() << '\n';
        } else {
            std::cout << terminal::paint("Stratum volume", terminal::Tone::heading) << "\n\n";
            std::istringstream lines(report);
            std::string line;
            while (std::getline(lines, line)) {
                const auto split = line.find(':');
                if (split == std::string::npos) {
                    std::cout << terminal::paint(line, terminal::Tone::warning) << '\n';
                    continue;
                }
                const auto label = line.substr(0, split + 1);
                const auto value = line.substr(split + 1);
                if (label == "Cache blocks:") std::cout << '\n';
                std::cout << terminal::paint(label, terminal::Tone::label);
                if (label == "Dirty blocks:" || label == "Cache health:") {
                    const bool good = value == " 0" || value == " rw (no needs_check flag)";
                    std::cout << terminal::paint(value, good ? terminal::Tone::success : terminal::Tone::warning);
                } else std::cout << value;
                std::cout << '\n';
            }
            std::cout << '\n' << terminal::paint("Filesystem:", terminal::Tone::label) << ' '
                      << terminal::paint(!formatted ? "uninitialized" : mounted ? "mounted" : "not mounted",
                                         mounted && formatted ? terminal::Tone::success : terminal::Tone::warning)
                      << "\n" << terminal::paint("Data:", terminal::Tone::label) << ' ' << target.string() << '\n';
        }
        return 0;
    }
    if (command == "close") {
        if (mounted_at(target, current) && umount2(target.c_str(), 0)) fail("Close filesystem (busy)");
        std::cout << query(true) << '\n';
        return 0;
    }
    if (command == "initialize") {
        if (formatted || !current.empty()) throw std::runtime_error("Refusing to format an existing volume");
        mounted_at(target);
        verify_mountpoint(target);
        stratum::StorageSession session(origin, cache, meta, id);
        const auto device = session.device();
        format_new(device, id, owner);
        lock.record_format(id);
        attach(device, target, id);
        session.persist();
    } else {
        if (!formatted) throw std::runtime_error("Volume initialization incomplete; automatic formatting refused");
        if (!current.empty()) attach(current, target, id);
        else {
            mounted_at(target);
            verify_mountpoint(target);
            stratum::StorageSession session(origin, cache, meta, id);
            attach(session.device(), target, id);
            session.persist();
        }
    }
    std::cout << terminal::paint("Open:", terminal::Tone::success) << ' ' << target.string() << '\n';
    return 0;
}

int resize_volume(const char* directory, std::uint64_t requested_origin, std::uint64_t requested_cache, bool plan_only) {
    require_lifecycle();
    if (!plan_only && !in_test_guest()) throw std::runtime_error("Offline expansion is currently guest-test only");
    const auto dir = fs::absolute(directory).lexically_normal();
    if (dir.filename() != "stratum-origin") throw std::runtime_error("Expected a stratum-origin directory");
    check_directory(dir, true);
    stratum::VolumeLock lifecycle(dir);
    const bool resume = !requested_origin && !requested_cache;
    if (resume != lifecycle.pending())
        throw std::runtime_error(resume ? "No pending resize intent" : "Pending resize intent; use resume-resize");
    stratum::ResizeIntent intent{};
    fs::path fast;
    {
        LockedFile config(dir / "volume.conf");
        std::istringstream stream(config.read_all());
        std::map<std::string, std::string> fields;
        std::string line;
        while (std::getline(stream, line)) {
            const auto split = line.find('=');
            if (split == std::string::npos || split == 0 ||
                !fields.emplace(line.substr(0, split), line.substr(split+1)).second)
                throw std::runtime_error("Invalid resize manifest");
        }
        if (fields.size() != 7 || fields.at("state") != "prepared" ||
            (fields.at("version") != "3" && !(resume && fields.at("version") == "4")) ||
            size_value(fields.at("metadata_bytes")) != 128ULL * 1024 * 1024)
            throw std::runtime_error("Resize requires a formatted filesystem volume");
        const auto& id = fields.at("id");
        if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos ||
            !config.formatted(id))
            throw std::runtime_error("Resize requires a valid format marker");
        fast = fs::path(fields.at("cache_directory"));
        if (!fast.is_absolute() || fast.filename() != "stratum-cache")
            throw std::runtime_error("Invalid cache directory");
        check_directory(fast);
        const auto old_origin = size_value(fields.at("origin_bytes"));
        const auto old_cache = size_value(fields.at("cache_bytes"));
        const auto target = dir / "data";
        // No unrelated mount may be hidden at the managed data path.
        mounted_at(target);
        verify_mountpoint(target);
        if (resume) {
            intent = lifecycle.read();
            if (id != intent.id) throw std::runtime_error("Resize intent identity mismatch");
        } else {
            intent = {id, old_origin, old_cache, requested_origin, requested_cache};
            check_file(dir / "origin.img", old_origin, id, true);
            check_file(fast / "cache.img", old_cache, id, true);
            check_file(fast / "metadata.img", 128ULL * 1024 * 1024, id, true);
            if (stratum::StorageSession::status(dir / "origin.img", fast / "cache.img",
                                                fast / "metadata.img", id) != "Closed")
                throw std::runtime_error("Close volume before offline expansion");
            // Reject foreseeable allocation or dependency errors before creating
            // a durable intent or publishing an incompatible manifest.
            preflight_backing_growth(intent, dir, fast);
            if (plan_only) {
                std::cout << "Origin bytes: " << old_origin << " -> " << requested_origin
                          << "\nCache bytes: " << old_cache << " -> " << requested_cache
                          << "\nAdditional origin bytes: " << requested_origin - old_origin
                          << "\nAdditional cache bytes: " << requested_cache - old_cache
                          << "\nResize preflight passed; no storage changes made."
                          << "\nNative resize execution remains disabled.\n";
                return 0;
            }
            lifecycle.begin(intent);
        }
    }
    qualify_resize_finish(lifecycle, intent, false, dir, fast, true);
    std::cout << "Expanded: " << dir.string() << '\n';
    return 0;
}
