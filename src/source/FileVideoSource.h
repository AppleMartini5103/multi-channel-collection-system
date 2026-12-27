#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "source/FfmpegReader.h"
#include "source/IVideoSource.h"

struct file_video_config {
    std::string path;
    bool loop = false;  // start again from the first picture at the end of the file
    int decoderThreads = 1;
    // most picture buffers kept for reuse (design 4.18). zero: a new buffer for every picture
    size_t idleBufferLimit = 0;
};

/**
 * @brief reads a video file (MP4, AVI and whatever else the FFmpeg build demuxes), assignment 3.1
 */
class FileVideoSource final : public IVideoSource {
public:
    explicit FileVideoSource(const file_video_config& config);

    const char* get_name() const override;
    bool open() override;
    std::optional<video_source_info> get_info() const override;
    video_read_result read() override;
    void close() override;

    uint64_t get_loop_total() const;
    buffer_pool_stats get_buffer_stats() const;

private:
    file_video_config _config;
    FfmpegReader _reader;
    uint64_t _loopTotal;
    bool _deliveredSinceRewind;
};
