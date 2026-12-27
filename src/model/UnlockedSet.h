#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "model/VideoFrame.h"

// a set that failed the sync verdict and was stored all the same (design 4.21)
struct unlocked_set_record {
    uint64_t tick = 0;
    sync_verdict verdict = sync_verdict::incomplete_set;
    std::chrono::nanoseconds maxOffset{0};
    std::vector<size_t> storedChannels;  // the channels whose picture was encoded, lowest first
};
