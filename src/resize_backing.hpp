#pragma once
#include "resize_journal.hpp"

// Guest-only qualification; requires exclusive disposable storage and no active block mappings.
void qualify_backing_growth(const stratum::VolumeLock& lock,
                            const stratum::ResizeIntent& expected,
                            bool stop_after_origin,
                            const std::filesystem::path& directory,
                            const std::filesystem::path& cache_directory);
