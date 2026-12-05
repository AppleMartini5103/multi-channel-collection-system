#pragma once

#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "source/IVideoSource.h"

/**
 * @brief holds a few pictures of a live source back, so that one late picture does not cost a tick
 *
 * a camera or a stream delivers at its own pace. a picture that arrives later than the tick it
 * was meant for leaves that tick without a frame. here a thread of its own reads the source
 * and fills a bounded queue, and read() hands out the oldest picture held. as long as
 * pictures are held, a late one is not noticed.
 *
 * the price is delay: every picture is handed out about depth periods after it arrived.
 *
 * - read() answers "retry" until depth pictures are held. only then does it hand them out
 * - the queue holds at most depth + 1 pictures. while it is full the source is not read: nothing
 *   is dropped here. a stream delivers in bursts far longer than the depth, and what does not fit
 *   waits in the connection as it did without the buffer. dropping it was tried and emptied the
 *   buffer between two bursts again and again
 * - when the queue runs empty, read() answers "retry" again until depth pictures are held: the
 *   ticks in between have no frame. refills are counted
 * - the end of the inner source or its failure is answered after the pictures before it
 *
 * is_live() is that of the inner source: the caller reads on while a run waits for its start.
 *
 * like every IVideoSource: open(), read(), get_info() and close() belong to one thread, the
 * capture thread of the channel. the inner source is opened and closed on that thread too, and
 * read on the thread started by open(). its read() must return in bounded time
 */
class JitterBufferVideoSource final : public IVideoSource {
public:
    /**
     * @param depth number of pictures held before the first one is handed out. at least 1
     */
    JitterBufferVideoSource(std::unique_ptr<IVideoSource> inner, size_t depth);
    ~JitterBufferVideoSource() override;

    JitterBufferVideoSource(const JitterBufferVideoSource&) = delete;
    JitterBufferVideoSource& operator=(const JitterBufferVideoSource&) = delete;

    const char* get_name() const override;
    bool is_live() const override;
    bool open() override;
    std::optional<video_source_info> get_info() const override;

    /**
     * @return a picture held, "retry" while the buffer fills, or the last result of the inner
     *         source once every picture before it was handed out. waits a short bounded time for
     *         a picture before it answers "retry"
     */
    video_read_result read() override;
    void close() override;

    /**
     * @return times the queue ran empty since open() and had to fill again
     */
    uint64_t get_refillTotal() const;

private:
    void run();

    std::unique_ptr<IVideoSource> _inner;
    size_t _depth;
    std::optional<video_source_info> _info;  // copied at open(): the inner source is busy on its thread afterwards
    std::thread _thread;
    std::chrono::steady_clock::time_point _lastRefillLog;  // the thread of read() only

    mutable std::mutex _mutex;
    std::condition_variable _changed;         // a picture was queued or taken, the last result came, or closed
    std::deque<video_read_result> _queue;     // guarded by _mutex. never longer than _depth + 1
    std::optional<video_read_result> _final;  // guarded by _mutex. the end or the failure, once it was read
    bool _filling;                            // guarded by _mutex. nothing is handed out until _depth pictures are held
    uint64_t _refillTotal;                    // guarded by _mutex
    std::atomic<bool> _stopRequested;
};
