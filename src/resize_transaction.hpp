#pragma once
#include "resize_journal.hpp"

// Guest-only qualification of filesystem growth and publication.
void qualify_resize_finish(const stratum::VolumeLock& lock,
                           const stratum::ResizeIntent& intent,
                           bool leave_pending,
                           const std::filesystem::path& directory,
                           const std::filesystem::path& cache_directory,
                           bool legacy_guard = false);
