#pragma once
#include "resize_journal.hpp"

// Guest-only qualification; requires this volume's devices to be detached.
void preflight_backing_growth(const stratum::ResizeIntent& expected,
                              const std::filesystem::path& directory,
                              const std::filesystem::path& cache_directory);

void qualify_backing_growth(const stratum::VolumeLock& lock,
                            const stratum::ResizeIntent& expected,
                            bool stop_after_origin,
                            const std::filesystem::path& directory,
                            const std::filesystem::path& cache_directory);
