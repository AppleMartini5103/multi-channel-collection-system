#pragma once

#include <chrono>
#include <cstddef>

// channel count range (assignment overview: "at least 3, at most 4 channels")
constexpr size_t MIN_CHANNEL_COUNT = 3;
constexpr size_t MAX_CHANNEL_COUNT = 4;

// capture rate range per channel (assignment overview: "20 fps minimum, 30 fps maximum")
constexpr int MIN_CAPTURE_FPS = 20;
constexpr int MAX_CAPTURE_FPS = 30;

// largest timestamp difference between channels of one frame set (assignment 3.2: "<= 2 ms")
constexpr std::chrono::microseconds SYNC_TOLERANCE(2000);

constexpr bool isValidChannelCount(size_t count) {
    return count >= MIN_CHANNEL_COUNT && count <= MAX_CHANNEL_COUNT;
}

constexpr bool isValidCaptureFps(int fps) {
    return fps >= MIN_CAPTURE_FPS && fps <= MAX_CAPTURE_FPS;
}
