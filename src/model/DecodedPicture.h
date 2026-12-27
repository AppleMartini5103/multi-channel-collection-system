#pragma once

#include <cstdint>
#include <memory>
#include <vector>

// one decoded picture in planar YUV 4:2:0 (I420): the Y plane, then U, then V, without padding.
// the size is width * height * 3 / 2
struct decoded_picture {
    int width = 0;
    int height = 0;
    std::shared_ptr<const std::vector<uint8_t>> pixels;
};
