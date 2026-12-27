#pragma once

#include <cstdint>

#include <chrono>
#include <optional>
#include <string>

#include "util/ServerUrl.h"
#include "source/FfmpegReader.h"
#include "source/IVideoSource.h"

// times: user decision 2026-11-11
constexpr int64_t STREAM_OPEN_TIMEOUT_MS = 5000;
constexpr int64_t STREAM_READ_TIMEOUT_MS = 3000;
constexpr int64_t STREAM_RECONNECT_DELAY_MS = 2000;

struct network_stream_config {
    std::string url;  // rtsp:// or http:// (HLS). checked with isValidStreamUrl()
    int decoderThreads = 1;
    std::chrono::milliseconds openTimeout{STREAM_OPEN_TIMEOUT_MS};  // connecting and reading the stream header
    std::chrono::milliseconds readTimeout{
        STREAM_READ_TIMEOUT_MS};  // one blocking read; also the longest time without a frame
    std::chrono::milliseconds reconnectDelay{
        STREAM_RECONNECT_DELAY_MS};  // wait after a lost connection before connecting again
    // most picture buffers kept for reuse (design 4.18). zero: a new buffer for every picture
    size_t idleBufferLimit = 0;
};

/**
 * @brief pictures from an RTSP or HLS stream (assignment 3.1)
 *
 * a network stream is expected to fail now and then. when a read fails or no frame arrives
 * within the read timeout, the source closes the connection and read() answers "retry": the
 * channel has no picture for this tick, the run goes on. the next read() after the reconnect
 * delay connects again. the first open() is different: a stream that cannot be opened at the
 * start is a configuration error and fails the run.
 *
 * the size of the pictures is fixed by the first connection, because the encoder is opened
 * for it. a stream that comes back with another size is refused and tried again later
 */
class NetworkStreamVideoSource final : public IVideoSource {
public:
    explicit NetworkStreamVideoSource(const network_stream_config& config);

    const char* get_name() const override;
    bool isLive() const override;
    bool open() override;
    std::optional<video_source_info> get_info() const override;
    video_read_result read() override;
    void close() override;

    uint64_t get_reconnect_total() const;
    uint64_t get_lost_total() const;

private:
    void dropConnection(const char* reason);

    network_stream_config _config;
    FfmpegReader _reader;
    std::optional<video_source_info> _info;  // of the first connection
    bool _connected;
    std::chrono::steady_clock::time_point _retryTime;  // when the next connect may be tried
    uint64_t _reconnectTotal;
    uint64_t _lostTotal;
};
