#pragma once
#include "resize_journal.hpp"

// Qualification only: fixed disposable guest paths and no active block
// mappings. Not linked into the shipping CLI.
void qualify_backing_growth(const stratum::VolumeLock& lock,
                            const stratum::ResizeIntent& expected,
                            bool stop_after_origin);
