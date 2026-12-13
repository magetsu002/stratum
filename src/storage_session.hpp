#pragma once
#include <filesystem>
#include <memory>
#include <string>

namespace stratum {

// Internal prototype. Keep the session alive until the filesystem is unmounted.
// Not exposed through the host CLI.
class StorageSession {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    StorageSession(const std::filesystem::path& origin,
                   const std::filesystem::path& cache,
                   const std::filesystem::path& metadata,
                   const std::string& identity = "");
    // Transfer ownership to the kernel; autoclear loops remain held by dm-cache.
    void persist();
    static std::string status(const std::filesystem::path& origin,
                              const std::filesystem::path& cache,
                              const std::filesystem::path& metadata,
                              const std::string& identity, bool remove = false, bool telemetry = false);
    // Inspect only the three backing identities and the volume UUID.
    // Unrelated active devices are not a reason to reject expansion.
    static void require_detached(const std::filesystem::path& origin,
                                 const std::filesystem::path& cache,
                                 const std::filesystem::path& metadata,
                                 const std::string& identity);
    ~StorageSession();
    StorageSession(const StorageSession&) = delete;
    StorageSession& operator=(const StorageSession&) = delete;
    std::filesystem::path device() const;
    void close();
};

}
