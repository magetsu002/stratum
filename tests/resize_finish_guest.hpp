#pragma once
#include "resize_journal.hpp"

// Guest-only fixed-path qualification of filesystem growth and publication.
void qualify_resize_finish(const stratum::VolumeLock& lock,
                           const stratum::ResizeIntent& intent,
                           bool leave_pending);
