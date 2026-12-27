#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "model/DecodedPicture.h"
#include "model/VideoFrame.h"

// what a source delivers once it is open
struct video_source_info {
    int width = 0;
    int height = 0;
    double nominalFps = 0.0;  // rate the source reports; 0 when it reports none
};

enum class video_read_status {
    ok,
    end_of_stream,
    failed,
    // no picture now, but the source is working on it: call read() again. a network stream
    // answers this while its connection is down. the channel has no frame for the tick
    retry
};

struct video_read_result {
    video_read_status status = video_read_status::failed;
    decoded_picture picture;  // valid only when status is ok
    // when the source received the picture, on the clock of the frame stamps (design 4.1).
    // the start of the clock means the source did not stamp
    capture_clock_t::time_point arrival{};
};

/**
 * @brief where the pictures of one channel come from (assignment 3.1)
 *
 * the capture stage only sees this interface, so a file, a webcam and a network stream are
 * interchangeable. open() and read() block on file, device or network I/O: call every method
 * from the capture thread of the channel that owns the source, never from the loop thread
 */
class IVideoSource {
public:
    virtual ~IVideoSource() = default;

    virtual const char* get_name() const = 0;

    /**
     * @return true for a source that delivers at its own pace and cannot be read later, a camera or
     *         a stream. such a source is read on while a run waits for its start, so that it stays
     *         at the present. a file is not live: what is not read now is still there afterwards
     */
    virtual bool isLive() const {
        return false;
    }

    /**
     * @return false when the source cannot be used. the reason is logged
     */
    virtual bool open() = 0;

    /**
     * @return the picture size and reported rate, or nullopt before a successful open()
     */
    virtual std::optional<video_source_info> get_info() const = 0;

    /**
     * @return the next picture, the end of the stream, a failure, or the request to call again.
     *         the
     * reason of a failure is logged
     */
    virtual video_read_result read() = 0;

    virtual void close() = 0;
};
