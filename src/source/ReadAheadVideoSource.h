#pragma once

#include <cstddef>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "source/IVideoSource.h"

/**
 * @brief reads another source ahead of its consumer, on a thread of its own
 *
 * a capture thread used to decode the picture of the next tick between two ticks. a decode
 * that took longer than the period, or a thread that was kept off its core in that stretch,
 * cost the channel its tick. here the decoding runs on its own thread and fills a bounded
 * queue, so that read() only takes a picture that is already there.
 *
 * meant for sources that can be read as fast as wanted, that is files. a live source delivers
 * at its own pace and gains nothing from a queue but delay.
 *
 * the queue is bounded (capacity pictures). when it is full the reading thread waits: nothing
 * is dropped, the file is simply read later. when it is empty read() waits like a slow source.
 *
 * like every IVideoSource: open(), read(), get_info() and close() belong to one thread, the
 * capture thread of the channel. the inner source is opened and closed on that thread too, and
 * read on the thread started by open()
 */
class ReadAheadVideoSource final : public IVideoSource {
public:
    /**
     * @param capacity number of pictures held ahead. at least 1
     */
    ReadAheadVideoSource(std::unique_ptr<IVideoSource> inner, size_t capacity);
    ~ReadAheadVideoSource() override;

    ReadAheadVideoSource(const ReadAheadVideoSource&) = delete;
    ReadAheadVideoSource& operator=(const ReadAheadVideoSource&) = delete;

    const char* get_name() const override;
    bool is_live() const override;
    bool open() override;
    std::optional<video_source_info> get_info() const override;

    /**
     * @return the results of the inner source in its order. after the end of the stream or a
     *         failure the same result is returned to every further call
     */
    video_read_result read() override;
    void close() override;

    /**
     * @return largest number of pictures that were held at once since open()
     */
    size_t get_high_water() const;

private:
    void run();

    std::unique_ptr<IVideoSource> _inner;
    size_t _capacity;
    std::optional<video_source_info> _info;  // copied at open(): the inner source is busy on its thread afterwards
    std::thread _thread;

    mutable std::mutex _mutex;
    std::condition_variable _filled;          // a result was queued, or the source was closed
    std::condition_variable _taken;           // a result was taken, or the source was closed
    std::deque<video_read_result> _queue;     // guarded by _mutex. never longer than _capacity
    std::optional<video_read_result> _final;  // guarded by _mutex. the end or the failure, once it was read
    size_t _highWater;                        // guarded by _mutex
    std::atomic<bool> _stopRequested;
};
