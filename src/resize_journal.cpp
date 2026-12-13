#include "resize_journal.hpp"
#include <array>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <sys/file.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace stratum {
namespace {
constexpr char journal[] = "resize.intent";
constexpr std::uint64_t block = 256 * 1024;
constexpr std::uint64_t cache_limit = 32ULL * 1024 * 1024 * 1024;
[[noreturn]] void fail(const char* message) {
    throw std::system_error(errno, std::generic_category(), message);
}
class Fd {
    int fd_;
public:
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) fail("Open resize intent"); }
    ~Fd() { ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
};
void validate(const ResizeIntent& i) {
    const auto aligned = [](std::uint64_t n) {
        return n && n % block == 0 &&
            n <= static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());
    };
    if (i.id.size() != 32 || i.id.find_first_not_of("0123456789abcdef") != std::string::npos ||
        !aligned(i.old_origin) || !aligned(i.old_cache) ||
        !aligned(i.new_origin) || !aligned(i.new_cache) ||
        i.old_cache >= i.old_origin || i.new_cache >= i.new_origin ||
        i.old_cache > cache_limit || i.new_cache > cache_limit ||
        i.new_origin < i.old_origin || i.new_cache < i.old_cache ||
        (i.new_origin == i.old_origin && i.new_cache == i.old_cache))
        throw std::runtime_error("Invalid offline expansion intent");
}
std::string encode(const ResizeIntent& i) {
    validate(i);
    return "STRATUM_RESIZE_V1\n" + i.id + "\n" +
        std::to_string(i.old_origin) + "\n" + std::to_string(i.old_cache) + "\n" +
        std::to_string(i.new_origin) + "\n" + std::to_string(i.new_cache) + "\n";
}
std::uint64_t number(const std::string& s) {
    std::uint64_t value{};
    const auto r = std::from_chars(s.data(), s.data() + s.size(), value);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size())
        throw std::runtime_error("Invalid resize intent size");
    return value;
}
ResizeIntent decode(const std::string& data) {
    std::istringstream in(data);
    std::array<std::string, 6> fields;
    for (auto& field : fields)
        if (!std::getline(in, field)) throw std::runtime_error("Incomplete resize intent");
    if (fields[0] != "STRATUM_RESIZE_V1") throw std::runtime_error("Unknown resize intent format");
    ResizeIntent i{fields[1], number(fields[2]), number(fields[3]), number(fields[4]), number(fields[5])};
    if (encode(i) != data) throw std::runtime_error("Noncanonical resize intent");
    return i;
}
}

void validate_resize_intent(const ResizeIntent& intent) { validate(intent); }

VolumeLock::VolumeLock(const std::filesystem::path& directory)
    : dir_(::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
    if (dir_ < 0) fail("Open volume directory lock");
    struct stat st {};
    if (fstat(dir_, &st) || !S_ISDIR(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & 022) || flock(dir_, LOCK_EX | LOCK_NB)) {
        ::close(dir_);
        throw std::runtime_error("Invalid or busy volume directory");
    }
}
VolumeLock::~VolumeLock() { ::close(dir_); }

bool VolumeLock::retain_in_child() const {
    return fcntl(dir_, F_SETFD, 0) == 0;
}

bool VolumeLock::pending() const {
    struct stat st {};
    if (fstatat(dir_, journal, &st, AT_SYMLINK_NOFOLLOW) == 0) return true;
    if (errno == ENOENT) return false;
    fail("Inspect resize intent");
}

void VolumeLock::begin(const ResizeIntent& i) const {
    const auto data = encode(i);
    Fd fd(openat(dir_, journal, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    // Leave even a partial intent in place on error. Never allow allocation
    // until the full intent and its directory entry have been flushed.
    std::size_t offset = 0;
    while (offset < data.size()) {
        const auto n = write(fd.get(), data.data() + offset, data.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("Write resize intent");
        if (!n) throw std::runtime_error("Short resize intent write");
        offset += static_cast<std::size_t>(n);
    }
    if (fsync(fd.get()) || fsync(dir_)) fail("Persist resize intent");
}

ResizeIntent VolumeLock::read() const {
    Fd fd(openat(dir_, journal, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    struct stat st {};
    if (fstat(fd.get(), &st) || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & 077) || st.st_nlink != 1 || st.st_size <= 0 || st.st_size > 512)
        throw std::runtime_error("Unsafe or incomplete resize intent");
    std::string data;
    std::array<char, 512> buffer{};
    for (;;) {
        const auto n = ::read(fd.get(), buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) fail("Read resize intent");
        if (!n) break;
        data.append(buffer.data(), static_cast<std::size_t>(n));
        if (data.size() > buffer.size()) throw std::runtime_error("Oversized resize intent");
    }
    return decode(data);
}

void VolumeLock::retire(const ResizeIntent& expected) const {
    if (read() != expected) throw std::runtime_error("Resize intent changed");
    if (unlinkat(dir_, journal, 0) || fsync(dir_)) fail("Retire resize intent");
}
}
