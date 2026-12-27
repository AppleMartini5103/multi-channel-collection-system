#include "pipeline/CaptureStage.h"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "util/log/Logger.h"
#include "util/time/TickWaiter.h"

namespace {

constexpr std::chrono::seconds FPS_WINDOW(1);

}  // namespace

CaptureStage::CaptureStage(StageContext& context, size_t channel, IVideoSource& source)
    : _context(context)
    , _channel(channel)
    , _source(source) {
}

void CaptureStage::run() {
    IVideoSource& source = _source;
    const size_t channel = _channel;
    if (!source.open()) {
        _context.failGate();
        throw std::runtime_error("video source open failed channel=" + std::to_string(channel));
    }
    const std::optional<video_source_info> info = source.get_info();
    if (!info.has_value()) {
        _context.failGate();
        source.close();
        throw std::runtime_error("video source gave no picture size channel=" + std::to_string(channel));
    }

    // the first picture is fetched before this channel counts as ready. a camera takes hundreds of
    // milliseconds over it, and ticks that start earlier would pass without a frame of this channel
    capture_clock_t::time_point readStart = capture_clock_t::now();
    video_read_result next;
    try {
        next = source.read();
        while (next.status == video_read_status::retry && !_context.isStopRequested()) {
            next = source.read();
        }
    } catch (...) {
        // the other channels wait for a start that will not come: let them go before the exception leaves
        _context.failGate();
        throw;
    }
    if (_context.isStopRequested()) {
        source.close();
        return;
    }
    if (next.status != video_read_status::ok) {
        _context.failGate();
        source.close();
        throw std::runtime_error("video source gave no first picture channel=" + std::to_string(channel));
    }
    const std::chrono::nanoseconds firstReadTime = capture_clock_t::now() - readStart;
    _context.markChannelReady(channel, *info);

    // until the last channel is ready a live source is read on and the older picture is dropped:
    // a stream left unread falls behind the present and stalls later, and its first frame would be
    // as old as the wait was long. a file is left alone, nothing of it may be skipped
    uint64_t droppedBeforeStart = 0;
    if (source.isLive()) {
        while (!_context.isGateSettled()) {
            video_read_result newer = source.read();
            if (newer.status == video_read_status::ok) {
                next = std::move(newer);
                droppedBeforeStart += 1;
            } else if (newer.status != video_read_status::retry) {
                // lost while waiting: the picture in hand is used, the capture loop meets the failure next
                break;
            }
        }
    }
    if (!_context.waitForGate()) {
        source.close();
        return;
    }
    const FrameClock clock = _context.get_clock();
    TickTrigger& trigger = _context.get_trigger();
    LOG_INFO(capture, life, "first picture channel={} first_read_ms={} dropped_before_start={}", channel,
             std::chrono::duration_cast<std::chrono::milliseconds>(firstReadTime).count(), droppedBeforeStart);

    const TimerResolutionGuard timerResolution;
    if (!raiseCurrentThreadPriority()) {
        LOG_WARN(capture, sys, "thread priority not raised channel={}", channel);
    }
    uint64_t nextAllowedTick = 0;
    uint64_t windowCount = 0;
    capture_clock_t::time_point windowStart = capture_clock_t::now();

    // the picture is decoded before its tick, so that at the tick only the stamp is left to do.
    // the time of the first read is not counted as a read of the run: no tick was waiting for it
    readStart = capture_clock_t::now();
    std::chrono::nanoseconds readTime{0};
    capture_clock_t::time_point previousStamp = readStart;
    while (!_context.isStopRequested()) {
        if (next.status == video_read_status::retry) {
            // the source has no picture now and asks to be called again: its ticks pass without a frame
            readStart = capture_clock_t::now();
            next = source.read();
            readTime = capture_clock_t::now() - readStart;
            continue;
        }
        if (next.status != video_read_status::ok) {
            LOG_INFO(capture, life, "source ended channel={} reason={}", channel,
                     next.status == video_read_status::end_of_stream ? "end_of_stream" : "read_failed");
            // one channel without pictures leaves every set incomplete: the run ends here
            _context.requestStop();
            break;
        }
        // every channel is released by the one trigger thread, so they wake together
        const capture_clock_t::time_point waitStart = capture_clock_t::now();
        const std::optional<uint64_t> released = trigger.waitForTick(nextAllowedTick);
        if (!released.has_value() || _context.isStopRequested()) {
            break;
        }
        const uint64_t tick = *released;
        // the first frame has no tick it could have missed
        const uint64_t skipped = nextAllowedTick != 0 && tick > nextAllowedTick ? tick - nextAllowedTick : 0;

        video_frame frame;
        frame.channel = channel;
        frame.tick = tick;
        frame.timestamp = capture_clock_t::now();
        const std::chrono::nanoseconds lateness = frame.timestamp - clock.get_tick_time(tick);
        if (skipped > 0) {
            // a missed tick is a dropped frame: record which stretch since the last frame took the time.
            // ready_after_tick_us below zero means the thread was already waiting and was not woken in time
            const auto toMicros = [](std::chrono::nanoseconds span) {
                return std::chrono::duration_cast<std::chrono::microseconds>(span).count();
            };
            LOG_WARN(capture, stat,
                     "tick missed channel={} tick={} skipped={} previous_late_us={} before_read_us={} read_us={} "
                     "ready_after_tick_us={}",
                     channel, nextAllowedTick, skipped,
                     toMicros(previousStamp - clock.get_tick_time(nextAllowedTick - 1)),
                     toMicros(readStart - previousStamp), toMicros(readTime),
                     toMicros(waitStart - clock.get_tick_time(nextAllowedTick)));
        }
        previousStamp = frame.timestamp;
        // design 4.1: how long the picture waited for its tick. a source that does not stamp leaves the start of the
        // clock
        const bool stamped = next.arrival != capture_clock_t::time_point{};
        const std::chrono::nanoseconds pictureAge =
            stamped ? std::max(std::chrono::nanoseconds(0),
                               std::chrono::duration_cast<std::chrono::nanoseconds>(frame.timestamp - next.arrival))
                    : std::chrono::nanoseconds(0);
        frame.width = next.picture.width;
        frame.height = next.picture.height;
        frame.pixels = std::move(next.picture.pixels);
        nextAllowedTick = tick + 1;

        _context.addQueuedFrame(channel);
        stage_push_outcome<video_frame> outcome = _context.get_frame_queue().push(std::move(frame));
        if (outcome.result == push_result::rejected) {
            _context.removeQueuedFrame(channel);
        } else if (outcome.evicted.has_value()) {
            // the queue counts the drop; the set of the evicted frame will be rejected as incomplete
            _context.removeQueuedFrame(outcome.evicted->channel);
        }

        windowCount += 1;
        const capture_clock_t::time_point now = capture_clock_t::now();
        const bool windowOver = now - windowStart >= FPS_WINDOW;
        _context.updateStatus([&](pipeline_status& status) {
            channel_status& own = status.channels[channel];
            own.capturedTotal += 1;
            own.skippedTickTotal += skipped;
            own.worstRead = std::max(own.worstRead, readTime);
            own.worstLateness = std::max(own.worstLateness, lateness);
            if (stamped) {
                own.stampedPictureTotal += 1;
                own.lastPictureAge = pictureAge;
                own.worstPictureAge = std::max(own.worstPictureAge, pictureAge);
            }
            if (windowOver) {
                own.fps = static_cast<double>(windowCount) / std::chrono::duration<double>(now - windowStart).count();
            }
        });
        if (windowOver) {
            windowCount = 0;
            windowStart = now;
        }

        readStart = capture_clock_t::now();
        next = source.read();
        readTime = capture_clock_t::now() - readStart;
    }
    source.close();
}
