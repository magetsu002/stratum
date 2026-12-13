#include "storage_session.hpp"

#include <algorithm>
#include <array>
#include <sstream>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/dm-ioctl.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <stdexcept>
#include <string>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace stratum {
namespace {
constexpr std::uint64_t cache_block = 256 * 1024;
constexpr std::uint64_t metadata_size = 128 * 1024 * 1024;

[[noreturn]] void fail(const char* what, int code = errno) {
    throw std::system_error(code, std::generic_category(), what);
}

class Fd {
    int fd_ = -1;
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) { if (fd < 0) fail("open"); }
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { reset(); fd_ = std::exchange(other.fd_, -1); }
        return *this;
    }
    void reset() noexcept { if (fd_ >= 0) { ::close(fd_); fd_ = -1; } }
    int get() const { return fd_; }
};

class Loop {
    Fd backing_;
    Fd device_;
    dev_t dev_{};
    std::uint64_t size_{};
public:
    explicit Loop(const std::filesystem::path& path)
        : backing_(::open(path.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK)) {
        struct stat st {};
        if (fstat(backing_.get(), &st)) fail("Inspect backing file");
        if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 ||
            st.st_size % cache_block != 0)
            throw std::runtime_error("Expected a single-link, aligned regular backing file");
        size_ = static_cast<std::uint64_t>(st.st_size);
        if (flock(backing_.get(), LOCK_EX | LOCK_NB)) fail("Lock backing file");
        for (const auto& entry : std::filesystem::directory_iterator("/sys/block")) {
            const auto name = entry.path().filename().string();
            if (!name.starts_with("loop") || !std::filesystem::exists(entry.path() / "loop/backing_file"))
                continue;
            Fd active(::open(("/dev/" + name).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
            struct stat active_stat {};
            struct loop_info64 info {};
            if (fstat(active.get(), &active_stat) || !S_ISBLK(active_stat.st_mode) ||
                major(active_stat.st_rdev) != 7) throw std::runtime_error("Invalid active loop node");
            if (ioctl(active.get(), LOOP_GET_STATUS64, &info)) {
                if (errno == ENXIO) continue;
                fail("Inspect active loop");
            }
            if (info.lo_inode == st.st_ino && info.lo_device == st.st_dev)
                throw std::runtime_error("Backing file is already attached to a loop device");
        }
        Fd control(::open("/dev/loop-control", O_RDWR | O_CLOEXEC | O_NOFOLLOW));
        struct stat ctl {};
        if (fstat(control.get(), &ctl) || !S_ISCHR(ctl.st_mode) ||
            major(ctl.st_rdev) != 10 || minor(ctl.st_rdev) != 237)
            throw std::runtime_error("Invalid loop control device");
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            const int number = ioctl(control.get(), LOOP_CTL_GET_FREE);
            if (number < 0) fail("Find loop device");
            const auto node = "/dev/loop" + std::to_string(number);
            Fd candidate(::open(node.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW));
            struct stat loop {};
            if (fstat(candidate.get(), &loop) || !S_ISBLK(loop.st_mode) ||
                major(loop.st_rdev) != 7 || minor(loop.st_rdev) != static_cast<unsigned>(number))
                throw std::runtime_error("Invalid loop device node");
            struct loop_config config {};
            config.fd = static_cast<std::uint32_t>(backing_.get());
            config.info.lo_flags = LO_FLAGS_AUTOCLEAR | LO_FLAGS_DIRECT_IO;
            if (ioctl(candidate.get(), LOOP_CONFIGURE, &config)) {
                if (errno == EBUSY) continue;
                fail("Configure loop device");
            }
            // Hold the device open; autoclear detaches it after its last user closes.
            device_ = std::move(candidate);
            struct loop_info64 actual {};
            std::uint64_t length{};
            if (ioctl(device_.get(), LOOP_GET_STATUS64, &actual) ||
                ioctl(device_.get(), BLKGETSIZE64, &length)) fail("Verify loop device");
            if (!(actual.lo_flags & LO_FLAGS_AUTOCLEAR) || !(actual.lo_flags & LO_FLAGS_DIRECT_IO) ||
                actual.lo_flags & LO_FLAGS_READ_ONLY ||
                actual.lo_inode != st.st_ino || actual.lo_device != st.st_dev ||
                actual.lo_offset || length != size_)
                throw std::runtime_error("Loop identity, size or direct I/O verification failed");
            dev_ = loop.st_rdev;
            return;
        }
        throw std::runtime_error("No uncontested loop device available");
    }
    std::uint64_t size() const { return size_; }
    std::string id() const { return std::to_string(major(dev_)) + ":" + std::to_string(minor(dev_)); }
};

std::string random_id() {
    std::array<unsigned char, 16> bytes{};
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto n = getrandom(bytes.data() + offset, bytes.size() - offset, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail("Generate mapping ID", n == 0 ? EIO : errno);
        offset += static_cast<std::size_t>(n);
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (auto b : bytes) { result += hex[b >> 4]; result += hex[b & 15]; }
    return result;
}

struct alignas(8) DmBuffer {
    std::array<unsigned char, 4096> bytes{};
    dm_ioctl* header() { return reinterpret_cast<dm_ioctl*>(bytes.data()); }
    explicit DmBuffer(const std::string& uuid, const std::string& name = "") {
        auto* h = header();
        h->version[0] = DM_VERSION_MAJOR;
        h->version[1] = 0;
        h->version[2] = 0;
        h->data_size = bytes.size();
        h->data_start = sizeof(dm_ioctl);
        if (uuid.size() >= sizeof(h->uuid) || name.size() >= sizeof(h->name))
            throw std::runtime_error("Mapping identifier too long");
        std::memcpy(h->uuid, uuid.data(), uuid.size());
        std::memcpy(h->name, name.data(), name.size());
    }
};

class Mapping {
    Fd control_;
    std::string id_;
    std::string name_;
    bool owned_ = false;
    dev_t dev_{};

    void request(unsigned long op, DmBuffer& buffer, const char* operation) {
        if (ioctl(control_.get(), op, buffer.header())) fail(operation);
    }
public:
    Mapping(const Loop& origin, const Loop& cache, const Loop& meta, const std::string& identity)
        : control_(::open("/dev/mapper/control", O_RDWR | O_NOFOLLOW | O_CLOEXEC)),
          id_("STRATUM-" + (identity.empty() ? random_id() : identity)), name_("stratum-" + id_.substr(8)) {
        struct stat ctl {};
        if (fstat(control_.get(), &ctl) || !S_ISCHR(ctl.st_mode) ||
            major(ctl.st_rdev) != 10 || minor(ctl.st_rdev) != 236)
            throw std::runtime_error("Invalid device mapper control");
        if (origin.size() <= cache.size() || meta.size() != metadata_size)
            throw std::runtime_error("Invalid origin, cache or metadata sizes");

        DmBuffer create(id_, name_);
        request(DM_DEV_CREATE, create, "Create device mapper mapping");
        owned_ = true;
        try {
            DmBuffer load(id_);
            auto* h = load.header();
            h->target_count = 1;
            auto* target = reinterpret_cast<dm_target_spec*>(load.bytes.data() + h->data_start);
            target->sector_start = 0;
            target->length = origin.size() / 512;
            std::memcpy(target->target_type, "cache", 6);
            const std::string params = meta.id() + " " + cache.id() + " " + origin.id() +
                " 512 2 writethrough no_discard_passdown smq 0";
            const auto length = sizeof(dm_target_spec) + params.size() + 1;
            const auto padded = (length + 7) & ~std::size_t(7);
            if (padded > load.bytes.size() - h->data_start)
                throw std::runtime_error("Device mapper table too large");
            target->next = static_cast<std::uint32_t>(padded);
            std::memcpy(reinterpret_cast<char*>(target + 1), params.c_str(), params.size() + 1);
            request(DM_TABLE_LOAD, load, "Load cache table");
            DmBuffer resume(id_);
            request(DM_DEV_SUSPEND, resume, "Activate cache table");
            DmBuffer status(id_);
            request(DM_DEV_STATUS, status, "Verify cache mapping");
            if (!(status.header()->flags & DM_ACTIVE_PRESENT_FLAG) ||
                status.header()->target_count != 1)
                throw std::runtime_error("Cache table is not active");
            dev_ = static_cast<dev_t>(status.header()->dev);
            const auto node = device();
            struct stat st {};
            if (lstat(node.c_str(), &st) || !S_ISBLK(st.st_mode) || st.st_rdev != dev_)
                throw std::runtime_error("Device mapper node identity verification failed");
        } catch (...) {
            try { close(); } catch (...) {
                std::cerr << "Mapping rollback failed for " << id_ << '\n';
            }
            throw;
        }
    }
    ~Mapping() {
        if (owned_) {
            try { close(); } catch (const std::exception& e) {
                std::cerr << "Mapping remains active: " << id_ << ": " << e.what() << '\n';
            }
        }
    }
    void persist() noexcept { owned_ = false; }
    void close() {
        if (!owned_) return;
        DmBuffer remove(id_);
        // No force, deferred removal or filesystem unmount.
        request(DM_DEV_REMOVE, remove, "Remove cache mapping (unmount it first)");
        owned_ = false;
    }
    std::filesystem::path device() const {
        if (!owned_) throw std::runtime_error("Mapping is closed");
        return "/dev/dm-" + std::to_string(minor(dev_));
    }
};
}

struct StorageSession::Impl {
    Loop origin, cache, metadata;
    Mapping mapping;
    Impl(const std::filesystem::path& a, const std::filesystem::path& b,
         const std::filesystem::path& c, const std::string& identity)
        : origin(a), cache(b), metadata(c), mapping(origin, cache, metadata, identity) {}
};

StorageSession::StorageSession(const std::filesystem::path& origin,
                               const std::filesystem::path& cache,
                               const std::filesystem::path& metadata,
                               const std::string& identity)
    : impl_(std::make_unique<Impl>(origin, cache, metadata, identity)) {}
void StorageSession::persist() {
    if (!impl_) throw std::runtime_error("Session is closed");
    impl_->mapping.persist();
    impl_.reset();
}
namespace {
struct BackingIdentity {
    dev_t dev;
    ino_t inode;
    std::uint64_t size;
};

BackingIdentity file_identity(const std::filesystem::path& path) {
    Fd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
    struct stat st {};
    if (fstat(fd.get(), &st)) fail("Inspect backing file");
    if (!S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0 ||
        st.st_size % cache_block != 0)
        throw std::runtime_error("Invalid backing file identity");
    return {st.st_dev, st.st_ino, static_cast<std::uint64_t>(st.st_size)};
}

void verify_loop(const std::string& id, const BackingIdentity& expected) {
    if (!id.starts_with("7:") || id.size() <= 2 ||
        !std::all_of(id.begin()+2, id.end(), [](char c){ return c >= '0' && c <= '9'; }))
        throw std::runtime_error("Unexpected non-loop mapping dependency");
    const auto number = std::stoul(id.substr(2));
    Fd fd(::open(("/dev/loop" + std::to_string(number)).c_str(),
                 O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat st {};
    struct loop_info64 info {};
    std::uint64_t length{};
    if (fstat(fd.get(), &st) || !S_ISBLK(st.st_mode) ||
        major(st.st_rdev) != 7 || minor(st.st_rdev) != number ||
        ioctl(fd.get(), LOOP_GET_STATUS64, &info) || ioctl(fd.get(), BLKGETSIZE64, &length))
        throw std::runtime_error("Cannot verify active loop dependency");
    if (info.lo_device != expected.dev || info.lo_inode != expected.inode ||
        info.lo_offset || length != expected.size ||
        !(info.lo_flags & LO_FLAGS_AUTOCLEAR) || !(info.lo_flags & LO_FLAGS_DIRECT_IO) ||
        (info.lo_flags & LO_FLAGS_READ_ONLY))
        throw std::runtime_error("Active mapping does not match its backing files");
}

std::string target_params(DmBuffer& b, std::uint64_t sectors) {
    auto* h = b.header();
    if (h->target_count != 1 || h->data_start < sizeof(dm_ioctl) ||
        h->data_start % alignof(dm_target_spec) != 0 ||
        h->data_start > b.bytes.size() - sizeof(dm_target_spec) ||
        h->data_size > b.bytes.size() || h->data_start + sizeof(dm_target_spec) >= h->data_size ||
        (h->flags & DM_BUFFER_FULL_FLAG))
        throw std::runtime_error("Unexpected device mapper table");
    const auto* t = reinterpret_cast<const dm_target_spec*>(b.bytes.data() + h->data_start);
    if (t->sector_start != 0 || t->length != sectors ||
        std::strncmp(t->target_type, "cache", sizeof(t->target_type)) != 0)
        throw std::runtime_error("Unexpected device mapper target");
    const auto* start = reinterpret_cast<const char*>(t + 1);
    const auto available = h->data_size - h->data_start - sizeof(*t);
    const auto length = strnlen(start, available);
    if (length == available) throw std::runtime_error("Unterminated target parameters");
    return {start, length};
}
}

void StorageSession::require_detached(const std::filesystem::path& origin,
                                      const std::filesystem::path& cache,
                                      const std::filesystem::path& metadata,
                                      const std::string& identity) {
    if (identity.size() != 32 ||
        identity.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("Invalid volume identity");
    std::array<struct stat, 3> files{};
    unsigned index = 0;
    for (const auto& path : {origin, cache, metadata}) {
        Fd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        auto& st = files[index++];
        if (fstat(fd.get(), &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1)
            throw std::runtime_error("Invalid backing identity");
    }
    Fd control(::open("/dev/mapper/control", O_RDWR | O_NOFOLLOW | O_CLOEXEC));
    struct stat ctl {};
    if (fstat(control.get(), &ctl) || !S_ISCHR(ctl.st_mode) ||
        major(ctl.st_rdev) != 10 || minor(ctl.st_rdev) != 236)
        throw std::runtime_error("Invalid device mapper control");
    DmBuffer query("STRATUM-" + identity);
    if (ioctl(control.get(), DM_DEV_STATUS, query.header()) == 0)
        throw std::runtime_error("Expansion requires detached backing devices: volume mapping exists");
    if (errno != ENXIO && errno != ENODEV) fail("Inspect resize mapping");

    for (const auto& entry : std::filesystem::directory_iterator("/sys/block")) {
        const auto name = entry.path().filename().string();
        if (!name.starts_with("loop") ||
            !std::filesystem::exists(entry.path() / "loop/backing_file")) continue;
        Fd active(::open(("/dev/" + name).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
        struct stat st {};
        if (fstat(active.get(), &st) || !S_ISBLK(st.st_mode) ||
            major(st.st_rdev) != 7 ||
            name != "loop" + std::to_string(minor(st.st_rdev)))
            throw std::runtime_error("Invalid active loop node");
        struct loop_info64 info {};
        if (ioctl(active.get(), LOOP_GET_STATUS64, &info)) {
            if (errno == ENXIO) continue;
            fail("Inspect active loop");
        }
        for (const auto& file : files)
            if (info.lo_inode == file.st_ino && info.lo_device == file.st_dev)
                throw std::runtime_error("Expansion requires detached backing devices: volume backing attached");
    }
}

std::string StorageSession::status(const std::filesystem::path& origin,
                                   const std::filesystem::path& cache,
                                   const std::filesystem::path& metadata,
                                   const std::string& identity, bool remove, bool telemetry) {
    if (identity.size() != 32 ||
        identity.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::runtime_error("Invalid volume identity");
    const auto a = file_identity(origin), b = file_identity(cache), c = file_identity(metadata);
    if (a.size <= b.size || c.size != metadata_size)
        throw std::runtime_error("Invalid volume sizes");
    Fd control(::open("/dev/mapper/control", O_RDWR | O_NOFOLLOW | O_CLOEXEC));
    struct stat ctl {};
    if (fstat(control.get(), &ctl) || !S_ISCHR(ctl.st_mode) ||
        major(ctl.st_rdev) != 10 || minor(ctl.st_rdev) != 236)
        throw std::runtime_error("Invalid device mapper control");
    const std::string uuid = "STRATUM-" + identity;
    DmBuffer table(uuid);
    table.header()->flags = DM_STATUS_TABLE_FLAG;
    if (ioctl(control.get(), DM_TABLE_STATUS, table.header())) {
        if (errno == ENXIO || errno == ENODEV) return "Closed";
        fail("Inspect cache table");
    }
    if (!(table.header()->flags & DM_ACTIVE_PRESENT_FLAG) ||
        (table.header()->flags & (DM_SUSPEND_FLAG | DM_READONLY_FLAG)))
        throw std::runtime_error("Mapping is not active and writable");
    std::istringstream params(target_params(table, a.size / 512));
    std::string m, f, o, mode, discard, policy;
    unsigned block_sectors{}, features{}, policy_args{};
    if (!(params >> m >> f >> o >> block_sectors >> features >> mode >> discard >> policy >> policy_args) ||
        block_sectors != 512 || features != 2 || mode != "writethrough" ||
        discard != "no_discard_passdown" || policy != "smq")
        throw std::runtime_error("Unexpected cache mapping parameters");
    verify_loop(o, a);
    verify_loop(f, b);
    verify_loop(m, c);
    if (remove) {
        DmBuffer request(uuid);
        if (ioctl(control.get(), DM_DEV_REMOVE, request.header())) fail("Close volume (unmount it first)");
        return "Closed";
    }
    const auto node = "/dev/dm-" + std::to_string(minor(static_cast<dev_t>(table.header()->dev)));
    struct stat st {};
    if (lstat(node.c_str(), &st) || !S_ISBLK(st.st_mode) ||
        st.st_rdev != static_cast<dev_t>(table.header()->dev))
        throw std::runtime_error("Mapping node identity mismatch");
    std::string result = "Open: " + node;
    if (telemetry) {
        DmBuffer stats(uuid);
        stats.header()->flags = DM_NOFLUSH_FLAG;
        if (ioctl(control.get(), DM_TABLE_STATUS, stats.header())) fail("Read cache statistics");
        std::istringstream data(target_params(stats, a.size / 512));
        std::uint64_t meta_block{}, data_block{}, hits{}, misses{}, writes{}, write_misses{},
                      demotions{}, promotions{}, dirty{};
        std::string meta_usage, usage;
        if (!(data >> meta_block >> meta_usage >> data_block >> usage >> hits >> misses >>
              writes >> write_misses >> demotions >> promotions >> dirty)) {
            result += "\nCache health: unavailable (kernel reported an unexpected status)";
            return result;
        }
        std::string previous, last, token;
        while (data >> token) {
            previous = last;
            last = token;
        }
        const auto health = previous == "rw" && last == "-" ? "rw (no needs_check flag)" : "check kernel status";
        std::ostringstream out;
        out << "\nCache blocks: " << usage
            << "\nRead hits: " << hits << "\nRead misses: " << misses
            << "\nRead hit rate: ";
        const long double total = static_cast<long double>(hits) + misses;
        if (total) out << static_cast<double>(100 * static_cast<long double>(hits) / total) << '%';
        else out << "n/a";
        out << "\nWrite hits: " << writes << "\nWrite misses: " << write_misses
            << "\nPromotions: " << promotions << "\nDemotions: " << demotions
            << "\nDirty blocks: " << dirty << "\nCache health: " << health;
        result += out.str();
    }
    return result;
}

StorageSession::~StorageSession() = default;
std::filesystem::path StorageSession::device() const {
    if (!impl_) throw std::runtime_error("Session is closed");
    return impl_->mapping.device();
}
void StorageSession::close() {
    if (!impl_) return;
    impl_->mapping.close();
    impl_.reset();
}
}
