#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

namespace stratum {
struct ResizeIntent {
    std::string id;
    std::uint64_t old_origin, old_cache, new_origin, new_cache;
    bool operator==(const ResizeIntent&) const = default;
};

void validate_resize_intent(const ResizeIntent& intent);

// The directory inode remains stable when volume.conf is replaced.
// All lifecycle commands acquire this lock before the legacy manifest lock.
class VolumeLock {
    int dir_;
public:
    explicit VolumeLock(const std::filesystem::path& directory);
    ~VolumeLock();
    VolumeLock(const VolumeLock&) = delete;
    VolumeLock& operator=(const VolumeLock&) = delete;
    bool pending() const;
    bool retain_in_child() const;
    void begin(const ResizeIntent& intent) const;
    ResizeIntent read() const;
    // Caller must prove the operation completed before retiring the intent.
    void retire(const ResizeIntent& expected) const;
};
}
