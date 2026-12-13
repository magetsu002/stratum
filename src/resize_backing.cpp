#include "resize_backing.hpp"
#include "storage_session.hpp"
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <linux/fs.h>
#include <linux/magic.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <system_error>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using Bytes = std::uint64_t;
constexpr Bytes reserve = 1ULL << 30;
constexpr Bytes metadata = 128ULL << 20;

[[noreturn]] void fail(const char* message) {
    throw std::system_error(errno, std::generic_category(), message);
}
class Fd {
    int fd_;
public:
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) fail("Open backing file"); }
    ~Fd() { ::close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
};

class Backing {
    Fd fd_;
    Bytes old_, target_;
public:
    struct statfs filesystem {};
    Backing(const fs::path& path, const std::string& id, Bytes old, Bytes target, bool preflight_only)
        : fd_(open(path.c_str(), (preflight_only ? O_RDONLY : O_RDWR) | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)),
          old_(old), target_(target) {
        if (flock(fd_.get(), LOCK_EX | LOCK_NB)) fail("Lock expansion backing");
        verify(false);
        const auto identity = id + ":" + path.filename().string();
        std::array<char, 128> actual{};
        const auto n = fgetxattr(fd_.get(), "user.stratum.identity", actual.data(), actual.size());
        if (n < 0 || std::string_view(actual.data(), static_cast<std::size_t>(n)) != identity)
            throw std::runtime_error("Expansion backing identity mismatch");
        if (fstatfs(fd_.get(), &filesystem)) fail("Inspect backing filesystem");
        if (filesystem.f_type != EXT4_SUPER_MAGIC && filesystem.f_type != BTRFS_SUPER_MAGIC)
            throw std::runtime_error("Unsupported expansion filesystem");
        if (filesystem.f_type == BTRFS_SUPER_MAGIC) {
            long flags = 0;
            if (ioctl(fd_.get(), FS_IOC_GETFLAGS, &flags)) fail("Inspect Btrfs flags");
            if (!(flags & FS_NOCOW_FL)) throw std::runtime_error("Expansion requires Btrfs NOCOW");
        }
    }
    void verify(bool complete) const {
        struct stat st {};
        if (fstat(fd_.get(), &st)) fail("Inspect backing file");
        if (!S_ISREG(st.st_mode) || st.st_uid != 0 || st.st_nlink != 1 ||
            (st.st_mode & 077) || st.st_size < 0 || st.st_blocks < 0)
            throw std::runtime_error("Unsafe expansion backing");
        const auto length = static_cast<Bytes>(st.st_size);
        if (length < old_ || length > target_ || (complete && length != target_) ||
            static_cast<Bytes>(st.st_blocks) < (complete ? target_ : old_) / 512)
            throw std::runtime_error("Unexpected expansion backing size or reservation");
    }
    void preflight() const {
        if (old_ == target_) return;
        struct statvfs usage {};
        if (fstatvfs(fd_.get(), &usage)) fail("Inspect expansion free space");
        if ((usage.f_flag & ST_RDONLY) || !usage.f_frsize ||
            usage.f_bavail > std::numeric_limits<Bytes>::max() / usage.f_frsize)
            throw std::runtime_error("Invalid expansion free space");
        // Conservative on retry: reserve the entire delta even if some of it
        // already exists. Never count an unverified tail as allocated space.
        const auto available = static_cast<Bytes>(usage.f_bavail) * usage.f_frsize;
        if (available < reserve || target_ - old_ > available - reserve)
            throw std::runtime_error("Insufficient expansion free space with reserve");
    }
    void grow() const {
        // Linux fallocate, without a userspace fallback. Retry only the new
        // range, including any partially allocated tail. Never truncate.
        if (target_ != old_ &&
            fallocate(fd_.get(), 0, static_cast<off_t>(old_), static_cast<off_t>(target_ - old_)))
            fail("Reserve expansion tail");
        if (fsync(fd_.get())) fail("Flush expansion backing");
        verify(true);
    }
};
bool same_fs(const struct statfs& a, const struct statfs& b) {
    return a.f_type == b.f_type && a.f_fsid.__val[0] == b.f_fsid.__val[0] &&
           a.f_fsid.__val[1] == b.f_fsid.__val[1];
}

}

namespace {
void backing_operation(const stratum::ResizeIntent& expected, bool stop_after_origin,
                       const fs::path& directory, const fs::path& cache_directory, bool preflight_only) {
    std::ifstream cmdline("/proc/cmdline");
    std::string word;
    bool guest = false;
    while (cmdline >> word) if (word == "stratum.lifecycle_test=1") guest = true;
    if ((!guest && !preflight_only) || getuid() != 0 || geteuid() != 0)
        throw std::runtime_error("Disposable guest only");
    stratum::validate_resize_intent(expected);
    const auto detached = [&] {
        stratum::StorageSession::require_detached(directory / "origin.img", cache_directory / "cache.img",
                                                 cache_directory / "metadata.img", expected.id);
    };
    detached();
    Backing origin(directory / "origin.img", expected.id, expected.old_origin, expected.new_origin, preflight_only);
    Backing cache(cache_directory / "cache.img", expected.id, expected.old_cache, expected.new_cache, preflight_only);
    Backing meta(cache_directory / "metadata.img", expected.id, metadata, metadata, preflight_only);
    if (same_fs(origin.filesystem, cache.filesystem) || !same_fs(cache.filesystem, meta.filesystem))
        throw std::runtime_error("Qualification requires separate origin and cache filesystems");
    origin.preflight();
    cache.preflight();
    detached();
    if (preflight_only) return;
    origin.grow();
    std::cout << "ORIGIN_TAIL_RESERVED\n" << std::flush;
    if (!stop_after_origin) {
        cache.grow();
        meta.verify(true);
        std::cout << "CACHE_TAIL_RESERVED\n" << std::flush;
    }
}

}

void preflight_backing_growth(const stratum::ResizeIntent& expected,
                              const fs::path& directory, const fs::path& cache_directory) {
    backing_operation(expected, false, directory, cache_directory, true);
}

void qualify_backing_growth(const stratum::VolumeLock& lock,
                            const stratum::ResizeIntent& expected, bool stop_after_origin,
                            const fs::path& directory, const fs::path& cache_directory) {
    if (lock.read() != expected) throw std::runtime_error("Expansion intent mismatch");
    backing_operation(expected, stop_after_origin, directory, cache_directory, false);
}
