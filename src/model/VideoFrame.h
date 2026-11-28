#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

using capture_clock_t = std::chrono::steady_clock;

// one captured picture of one channel. pixels are shared, never copied between stages
struct video_frame {
    size_t channel = 0;
    uint64_t tick = 0;                      // index of the common capture tick this frame belongs to
    capture_clock_t::time_point timestamp;  // stamped by this program when the frame was produced
    int width = 0;
    int height = 0;
    std::shared_ptr<const std::vector<uint8_t>> pixels;
};

// the frames every channel produced for one capture tick
struct frame_set {
    uint64_t tick = 0;
    std::vector<video_frame> frames;
};

enum class sync_verdict {
    locked,
    offset_exceeded,
    incomplete_set,
    tick_mismatch
};

struct sync_result {
    sync_verdict verdict = sync_verdict::incomplete_set;
    std::chrono::nanoseconds maxOffset{0};  // latest timestamp minus earliest timestamp of the set
};

struct sync_stats {
    uint64_t verifiedTotal = 0;
    uint64_t lockedTotal = 0;
    uint64_t rejectedTotal = 0;
    std::chrono::nanoseconds lastOffset{0};
    std::chrono::nanoseconds worstOffset{0};
    bool lastLocked = false;
};
