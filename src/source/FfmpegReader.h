#pragma once

#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>

#include "source/IVideoSource.h"
#include "util/BufferPool.h"

// the implicit move constructor may throw: the std::map of this standard library allocates when moved
// NOLINTNEXTLINE(bugprone-exception-escape) a property of std::map here, the type is only moved at start
struct ffmpeg_reader_config {
    std::string url;                             // file path or stream address
    std::map<std::string, std::string> options;  // passed to the demuxer, for example rtsp_transport
    int decoderThreads = 1;
    // zero means no limit. a blocking open or read is given up after this long
    std::chrono::milliseconds openTimeout{0};
    std::chrono::milliseconds readTimeout{0};
    // most picture buffers kept for reuse (design 4.18). zero: a new buffer for every picture
    size_t idleBufferLimit = 0;
};

/**
 * @brief demuxes and decodes the first video stream of a file or a network stream with FFmpeg
 *
 * shared by the file and the network video sources. every method blocks and is called from one
 * capture thread. FFmpeg types stay inside the .cpp file
 */
class FfmpegReader {
public:
    explicit FfmpegReader(const ffmpeg_reader_config& config);
    ~FfmpegReader();

    FfmpegReader(const FfmpegReader&) = delete;
    FfmpegReader& operator=(const FfmpegReader&) = delete;

    bool open();
    std::optional<video_source_info> get_info() const;
    video_read_result read();
    buffer_pool_stats get_buffer_stats() const;

    /**
     * @return false when the stream cannot be rewound, for example a live stream
     */
    bool rewind();

    void close();

private:
    struct state;

    ffmpeg_reader_config _config;
    BufferPool _pool;
    std::unique_ptr<state> _state;
};
