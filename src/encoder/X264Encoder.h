#pragma once

#include <cstdint>
#include <vector>

#include "encoder/IEncoder.h"

struct x264_t;

/**
 * @brief H.264 encoding with libx264 called directly
 */
class X264Encoder final : public IEncoder {
public:
    X264Encoder();
    ~X264Encoder() override;

    X264Encoder(const X264Encoder&) = delete;
    X264Encoder& operator=(const X264Encoder&) = delete;

    const char* get_name() const override;
    bool open(const encoder_config& config) override;
    bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override;
    bool flush(std::vector<encoded_packet>& output) override;
    void close() override;

private:
    x264_t* _handle;
    encoder_config _config;
};
