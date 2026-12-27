#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "model/DecodedPicture.h"

struct encoder_config {
    int width = 0;
    int height = 0;
    int fps = 0;
    std::string preset;        // x264 preset name, for example "veryfast". empty keeps the encoder default
    bool zeroLatency = false;  // x264 tune zerolatency: no lookahead and no B-frames, so no output delay
    int threads = 0;           // 0 lets the encoder decide
};

// one access unit of the H.264 elementary stream in Annex B form, ready to append to a .h264 file
struct encoded_packet {
    uint64_t tick = 0;      // capture tick of the picture this packet holds
    bool keyframe = false;  // true for an IDR picture: a file may start here
    std::shared_ptr<const std::vector<uint8_t>> data;
};

/**
 * @brief turns pictures into an H.264 stream (assignment 3.4)
 *
 * one instance serves one channel and is used from that channel's encode thread only.
 * encode() may return no packet (the encoder is still looking ahead) or several
 */
class IEncoder {
public:
    virtual ~IEncoder() = default;

    virtual const char* get_name() const = 0;

    /**
     * @return false when the encoder cannot be used with this configuration. the reason is logged
     */
    virtual bool open(const encoder_config& config) = 0;

    /**
     * @param forceKeyframe make this picture an IDR picture, used at a segment boundary
     * @param output packets ready after this call are appended
     * @return false on an encoder failure. the reason is logged
     */
    virtual bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                        std::vector<encoded_packet>& output) = 0;

    /**
     * @brief gives back the pictures the encoder still holds. call once before close()
     */
    virtual bool flush(std::vector<encoded_packet>& output) = 0;

    virtual void close() = 0;
};
