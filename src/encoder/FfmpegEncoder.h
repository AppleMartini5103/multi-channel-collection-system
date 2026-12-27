#pragma once

#include <cstdint>
#include <vector>

#include "encoder/IEncoder.h"

// the names are those of FFmpeg
struct AVCodecContext;  // NOLINT(readability-identifier-naming) a type of FFmpeg
struct AVFrame;         // NOLINT(readability-identifier-naming) a type of FFmpeg
struct AVPacket;        // NOLINT(readability-identifier-naming) a type of FFmpeg

/**
 * @brief H.264 encoding with libx264 called through libavcodec (user decision 2026-12-06)
 *
 * the same encoder library as X264Encoder behind the encoder interface of FFmpeg. chosen by
 * encoder.backend. the packets have the same form: Annex B, SPS and PPS in front of every IDR picture
 */
class FfmpegEncoder final : public IEncoder {
public:
    FfmpegEncoder();
    ~FfmpegEncoder() override;

    FfmpegEncoder(const FfmpegEncoder&) = delete;
    FfmpegEncoder& operator=(const FfmpegEncoder&) = delete;

    const char* get_name() const override;
    bool open(const encoder_config& config) override;
    bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override;
    bool flush(std::vector<encoded_packet>& output) override;
    void close() override;

private:
    /**
     * @brief takes every packet the encoder has ready
     * @param endCode the code that ends the taking without being a failure
     */
    bool receivePackets(int endCode, std::vector<encoded_packet>& output);

    AVCodecContext* _context;
    AVFrame* _frame;
    AVPacket* _packet;
    encoder_config _config;
};
