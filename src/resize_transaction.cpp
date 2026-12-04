#include "resize_transaction.hpp"
#include "resize_backing.hpp"
#include "storage_session.hpp"
#include <array>
#include <cerrno>
#include <cstdlib>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <system_error>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
[[noreturn]] void fail(const char* message) {
    throw std::system_error(errno, std::generic_category(), message);
}
class Fd {
    int fd_;
public:
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) fail("Open resize file"); }
    ~Fd() { ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
};
std::string manifest(const stratum::ResizeIntent& i, bool expanded, const fs::path& cache_directory, bool guard = false) {
    return std::string(guard ? "version=4\n" : "version=3\n") + "state=prepared\nid=" + i.id +
        "\norigin_bytes=" + std::to_string(expanded ? i.new_origin : i.old_origin) +
        "\ncache_bytes=" + std::to_string(expanded ? i.new_cache : i.old_cache) +
        "\nmetadata_bytes=134217728\ncache_directory=" + cache_directory.string() + "\n";
}
std::string read_manifest(int fd, const std::string& id) {
    struct stat st {};
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        st.st_nlink != 1 || (st.st_mode & 077) || st.st_size <= 0 || st.st_size > 8192)
        throw std::runtime_error("Unsafe resize manifest");
    std::array<char, 64> tag{};
    const auto n = fgetxattr(fd, "user.stratum.formatted", tag.data(), tag.size());
    if (n != static_cast<ssize_t>(id.size()) ||
        std::string_view(tag.data(), id.size()) != id)
        throw std::runtime_error("Missing or mismatched format marker");
    std::string result;
    std::array<char, 1024> buffer{};
    for (;;) {
        const auto count = read(fd, buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) fail("Read resize manifest");
        if (!count) break;
        result.append(buffer.data(), static_cast<std::size_t>(count));
        if (result.size() > 8192) throw std::runtime_error("Oversized manifest");
    }
    return result;
}
void publish(int dir, const std::string& data, const std::string& id) {
    constexpr auto temp = "volume.conf.resize-new";
    struct stat stale {};
    if (fstatat(dir, temp, &stale, AT_SYMLINK_NOFOLLOW) == 0) {
        Fd previous(openat(dir, temp, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        if (read_manifest(previous.get(), id) != data)
            throw std::runtime_error("Unrecognized staged manifest");
        if (unlinkat(dir, temp, 0) || fsync(dir)) fail("Remove verified staged manifest");
    } else if (errno != ENOENT) fail("Inspect staged manifest");
    Fd file(openat(dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    bool renamed = false;
    try {
        std::size_t offset = 0;
        while (offset < data.size()) {
            const auto n = write(file.get(), data.data() + offset, data.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("Cannot write expanded manifest");
            offset += static_cast<std::size_t>(n);
        }
        if (fsetxattr(file.get(), "user.stratum.formatted", id.data(), id.size(), XATTR_CREATE) ||
            fsync(file.get())) fail("Persist expanded manifest");
        #ifdef STRATUM_RESIZE_TEST_HOOKS
        if (const char* fault = std::getenv("STRATUM_GUEST_RESIZE_FAULT");
            fault && std::string_view(fault) == "manifest-staged") {
            if (fsync(dir)) fail("Persist staged directory");
            std::cout << "MANIFEST_STAGED\nCRASH_READY\n" << std::flush;
            raise(SIGSTOP);
        }
        #endif
        if (renameat(dir, temp, dir, "volume.conf")) fail("Publish expanded manifest");
        renamed = true;
        if (fsync(dir)) fail("Persist manifest directory");
    } catch (...) {
        if (!renamed) unlinkat(dir, temp, 0);
        throw;
    }
}
void run_tool(const stratum::VolumeLock& lock, const char* tool, const char* option, const fs::path& device) {
    const pid_t pid = fork();
    if (pid < 0) fail("Start filesystem tool");
    if (pid == 0) {
        if (!lock.retain_in_child()) _exit(126);
        char lang[] = "LC_ALL=C";
        char* env[] = {lang, nullptr};
        char* args[] = {const_cast<char*>(tool), const_cast<char*>(option),
                        const_cast<char*>(device.c_str()), nullptr};
        if (!option) { args[1] = const_cast<char*>(device.c_str()); args[2] = nullptr; }
        execve(tool, args, env);
        _exit(127);
    }
    int status{};
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) fail("Wait for filesystem tool");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        throw std::runtime_error(std::string(tool) + " did not exit successfully");
}
std::uint64_t geometry(const fs::path& device, const std::string& id) {
    Fd fd(open(device.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat st {};
    if (fstat(fd.get(), &st) || !S_ISBLK(st.st_mode))
        throw std::runtime_error("Expected resize block device");
    std::array<unsigned char, 1024> sb{};
    if (pread(fd.get(), sb.data(), sb.size(), 1024) != static_cast<ssize_t>(sb.size()) ||
        sb[56] != 0x53 || sb[57] != 0xef)
        throw std::runtime_error("Invalid ext4 superblock");
    constexpr char hex[] = "0123456789abcdef";
    std::string actual;
    for (unsigned j = 104; j < 120; ++j) {
        actual += hex[sb[j] >> 4]; actual += hex[sb[j] & 15];
    }
    if (actual != id) throw std::runtime_error("Resize filesystem UUID mismatch");
    auto le32 = [&](unsigned offset) {
        std::uint64_t result = 0;
        for (unsigned j = 0; j < 4; ++j) result |= std::uint64_t(sb[offset+j]) << (8*j);
        return result;
    };
    const auto log = le32(24);
    if (log > 6) throw std::runtime_error("Invalid ext4 block size");
    const auto block = 1024ULL << log;
    auto blocks = le32(4);
    if (le32(96) & 0x80) blocks |= le32(336) << 32;
    if (blocks > UINT64_MAX / block) throw std::runtime_error("Filesystem geometry overflow");
    return blocks * block;
}
}

void qualify_resize_finish(const stratum::VolumeLock& lock,
                           const stratum::ResizeIntent& intent, bool leave_pending, const fs::path& directory,
                           const fs::path& cache_directory, bool legacy_guard) {
    std::ifstream cmdline("/proc/cmdline");
    std::string word;
    bool guest = false;
    while (cmdline >> word) if (word == "stratum.lifecycle_test=1") guest = true;
    if (!guest || getuid() != 0 || geteuid() != 0)
        throw std::runtime_error("Disposable guest only");
    if (lock.read() != intent) throw std::runtime_error("Resize intent mismatch");
    Fd dir(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    Fd config(openat(dir.get(), "volume.conf", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (flock(config.get(), LOCK_EX | LOCK_NB)) fail("Lock legacy manifest");
    const auto current = read_manifest(config.get(), intent.id);
    const bool published = current == manifest(intent, true, cache_directory);
    const auto guarded = manifest(intent, false, cache_directory, true);
    if (!published && current != manifest(intent, false, cache_directory) && current != guarded)
        throw std::runtime_error("Manifest does not match resize intent");
    // The guest helper verifies identities, reservation and detached devices.
    if (legacy_guard && !published && current != guarded)
        publish(dir.get(), guarded, intent.id);
    qualify_backing_growth(lock, intent, false, directory, cache_directory);
    const auto origin = fs::path(directory) / "origin.img";
    const auto cache = fs::path(cache_directory) / "cache.img";
    const auto meta = fs::path(cache_directory) / "metadata.img";
    {
        stratum::StorageSession session(origin, cache, meta, intent.id);
        const auto device = session.device();
        const auto size = geometry(device, intent.id);
        if (size != intent.old_origin && size != intent.new_origin)
            throw std::runtime_error("Unexpected inner filesystem geometry");
        if (published && size != intent.new_origin)
            throw std::runtime_error("Published geometry mismatch");
        run_tool(lock, "/usr/bin/e2fsck", "-fn", device);
        if (size != intent.new_origin) {
            run_tool(lock, "/usr/bin/e2fsck", "-fp", device);
            run_tool(lock, "/usr/bin/resize2fs", nullptr, device);
        }
        run_tool(lock, "/usr/bin/e2fsck", "-fn", device);
        if (geometry(device, intent.id) != intent.new_origin)
            throw std::runtime_error("Filesystem failed to reach target geometry");
        {
            Fd block(open(device.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC));
            if (fsync(block.get())) fail("Flush expanded filesystem");
        }
        const auto state = stratum::StorageSession::status(origin, cache, meta, intent.id, false, true);
        if (state.find("\nDirty blocks: 0\n") == std::string::npos ||
            !state.ends_with("\nCache health: rw (no needs_check flag)"))
            throw std::runtime_error("Unexpected cache health after expansion");
        session.close();
    }
    if (stratum::StorageSession::status(origin, cache, meta, intent.id) != "Closed")
        throw std::runtime_error("Resize mapping remains active");
    std::cout << "FILESYSTEM_EXPANSION_VERIFIED\n" << std::flush;
    if (!published) publish(dir.get(), manifest(intent, true, cache_directory), intent.id);
    else if (fsync(dir.get())) fail("Flush existing manifest publication");
    Fd committed(openat(dir.get(), "volume.conf", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (read_manifest(committed.get(), intent.id) != manifest(intent, true, cache_directory))
        throw std::runtime_error("Published manifest verification failed");
    std::cout << "MANIFEST_PUBLICATION_VERIFIED\n" << std::flush;
    if (!leave_pending) {
        lock.retire(intent);
        std::cout << "RESIZE_TRANSACTION_COMPLETE\n";
    }
}
