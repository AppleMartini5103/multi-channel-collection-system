#include "pipeline/CapturePipeline.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "model/CaptureLimits.h"
#include "pipeline/FrameSetAssembler.h"
#include "pipeline/SyncVerifier.h"
#include "storage/IndexFile.h"
#include "util/log/Logger.h"
#include "util/time/TickWaiter.h"
#include "util/time/TimeText.h"

namespace {

// tick 0 lies this far after the last source has opened, so every capture thread reaches its
// first wait before the first tick
constexpr std::chrono::milliseconds START_LEAD(200);

// sets that may wait for a missing channel before the oldest is given up (P5)
constexpr size_t MAX_WAITING_SETS = 4;

constexpr std::chrono::seconds FPS_WINDOW(1);
constexpr std::chrono::seconds DRAIN_REPORT_PERIOD(1);
// how long the encode stage sleeps at most before it looks again whether the wait for room in the
// packet queue is still worth it. chosen by the implementation, not measured
constexpr std::chrono::milliseconds ROOM_WAIT_SLICE(100);

int64_t toNanoseconds(std::chrono::steady_clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}

// logs how far the saving of the queued items has got, at most once per period
class DrainReporter {
public:
    explicit DrainReporter(const char* stage)
        : _stage(stage)
        , _total(0)
        , _started(false) {
    }

    void report(size_t remaining) {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (!_started) {
            _started = true;
            _total = remaining + 1;  // the item in hand counts
            _lastReport = now;
            LOG_INFO(app, life, "drain started stage={} queued={}", _stage, _total);
            return;
        }
        if (now - _lastReport < DRAIN_REPORT_PERIOD) {
            return;
        }
        _lastReport = now;
        const size_t done = _total > remaining ? _total - remaining : 0;
        LOG_INFO(app, life, "drain progress stage={} percent={} remaining={}", _stage, done * 100 / _total, remaining);
    }

private:
    const char* _stage;
    size_t _total;
    bool _started;
    std::chrono::steady_clock::time_point _lastReport;
};

}  // namespace

CapturePipeline::CapturePipeline(const pipeline_config& config, std::vector<std::unique_ptr<IVideoSource>> sources,
                                 encoder_factory_t encoderFactory)
    : _config(config)
    , _sources(std::move(sources))
    , _encoderFactory(std::move(encoderFactory))
    , _channelCount(_sources.size())
    , _frameQueue(
          makeStageQueue<video_frame>(config.queueBackend, config.frameQueueCapacity, overflow_policy::drop_oldest))
    , _packetQueue(
          makeStageQueue<queued_packet>(config.queueBackend, config.packetQueueCapacity, overflow_policy::drop_oldest))
    , _stopRequested(false)
    , _stopTimeNs(0)
    , _activeCaptures(0)
    , _storeEnded(false)
    , _queuedFrames(std::make_unique<std::atomic<int64_t>[]>(_sources.size()))
    , _keyframeRequests(std::make_unique<std::atomic<bool>[]>(_sources.size()))
    , _started(false) {
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        _queuedFrames[channel].store(0);
        _keyframeRequests[channel].store(false);
    }
}

CapturePipeline::~CapturePipeline() {
    requestStop();
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

bool CapturePipeline::start() {
    if (_started) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=already_started");
        return false;
    }
    if (!isValidChannelCount(_channelCount) || !isValidCaptureFps(_config.fps)) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=out_of_range channels={} fps={}", _channelCount,
                  _config.fps);
        return false;
    }
    if (_config.frameQueueCapacity < _channelCount || _config.packetQueueCapacity == 0 || _config.segmentSeconds == 0 ||
        _config.outputRoot.empty() || !_encoderFactory) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=bad_config frame_queue={} packet_queue={} segment_s={}",
                  _config.frameQueueCapacity, _config.packetQueueCapacity, _config.segmentSeconds);
        return false;
    }
    for (const std::unique_ptr<IVideoSource>& source : _sources) {
        if (source == nullptr) {
            LOG_ERROR(app, cfg, "pipeline start refused reason=missing_source");
            return false;
        }
    }

    _gate.infos.resize(_channelCount);
    {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        _status.channels.resize(_channelCount);
        for (size_t channel = 0; channel < _channelCount; ++channel) {
            _status.channels[channel].id = channel;
        }
    }

    const size_t threadCount = _channelCount + 2;
    _promises.resize(threadCount);
    _futures.reserve(threadCount);
    for (std::promise<void>& promise : _promises) {
        _futures.push_back(promise.get_future());
    }
    _activeCaptures.store(_channelCount);
    _started = true;

    _threads.reserve(threadCount);
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        _threads.emplace_back([this, channel]() {
            runStage(_promises[channel], "capture", [this, channel]() {
                runCapture(channel);
            });
            onCaptureEnded();
        });
    }
    _threads.emplace_back([this]() {
        runStage(_promises[_channelCount], "encode", [this]() {
            runEncode();
        });
        // whatever ended the encode stage, the store stage must see the end of its input
        _packetQueue->close();
    });
    _threads.emplace_back([this]() {
        runStage(_promises[_channelCount + 1], "store", [this]() {
            runStore();
        });
        // whatever ended the store stage, the encode stage must not wait for it any longer
        _storeEnded.store(true);
    });
    LOG_INFO(app, life, "pipeline started channels={} fps={} segment_s={} cut_mode={}", _channelCount, _config.fps,
             _config.segmentSeconds, toText(_config.cutMode));
    return true;
}

void CapturePipeline::requestStop() {
    bool expected = false;
    if (!_stopRequested.compare_exchange_strong(expected, true)) {
        return;
    }
    _stopTimeNs.store(toNanoseconds(std::chrono::steady_clock::now()));
    {
        // taken so that a thread between its check and its wait cannot miss the wake-up
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        if (_gate.trigger != nullptr) {
            _gate.trigger->requestStop();
        }
    }
    _gate.changed.notify_all();
    LOG_INFO(app, life, "pipeline stop requested");
}

pipeline_result CapturePipeline::wait() {
    pipeline_result result;
    if (!_started) {
        result.error = "not started";
        return result;
    }
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    result.ok = true;
    for (std::future<void>& future : _futures) {
        if (!future.valid()) {
            continue;
        }
        try {
            future.get();
        } catch (const std::exception& error) {
            if (result.ok) {
                result.ok = false;
                result.error = error.what();
            }
        } catch (...) {
            if (result.ok) {
                result.ok = false;
                result.error = "unknown exception";
            }
        }
    }
    LOG_INFO(app, life, "pipeline ended ok={} error={}", result.ok, result.error.empty() ? "none" : result.error);
    return result;
}

pipeline_status CapturePipeline::get_status() const {
    pipeline_status snapshot;
    {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        snapshot = _status;
    }
    for (size_t channel = 0; channel < snapshot.channels.size(); ++channel) {
        const int64_t queued = _queuedFrames[channel].load();
        snapshot.channels[channel].queueLength = queued > 0 ? static_cast<uint64_t>(queued) : 0;
    }
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        if (_gate.trigger != nullptr) {
            snapshot.delayedTickTotal = _gate.trigger->get_delayed_total();
            snapshot.unwaitedTickTotal = _gate.trigger->get_unwaited_total();
        }
    }
    snapshot.frameQueue = _frameQueue->get_stats();
    snapshot.packetQueue = _packetQueue->get_stats();
    snapshot.queueBackend = _config.queueBackend;
    return snapshot;
}

std::chrono::nanoseconds CapturePipeline::takePeriodWorstOffset() {
    const std::lock_guard<std::mutex> lock(_statusMutex);
    const std::chrono::nanoseconds worst = _periodWorstOffset;
    _periodWorstOffset = std::chrono::nanoseconds(0);
    return worst;
}

template <typename Body>
void CapturePipeline::runStage(std::promise<void>& done, const char* name, Body body) {
    try {
        body();
        done.set_value();
    } catch (const std::exception& error) {
        LOG_ERROR(app, sys, "stage failed stage={} reason={}", name, error.what());
        done.set_exception(std::current_exception());
        requestStop();
    } catch (...) {
        LOG_ERROR(app, sys, "stage failed stage={} reason=unknown_exception", name);
        done.set_exception(std::current_exception());
        requestStop();
    }
}

// blocks until the common clock exists. false when the pipeline is stopping or a source failed
bool CapturePipeline::waitForGate() {
    std::unique_lock<std::mutex> lock(_gate.mutex);
    _gate.changed.wait(lock, [this]() {
        return _gate.open || _gate.failed || _stopRequested.load();
    });
    return _gate.open && !_stopRequested.load();
}

void CapturePipeline::onCaptureEnded() {
    if (_activeCaptures.fetch_sub(1) == 1) {
        // the last capture thread is gone: the encode stage may finish what is queued and end
        _frameQueue->close();
    }
}

bool CapturePipeline::isDrainOver() const {
    if (!_stopRequested.load() || _config.drainLimit.count() <= 0) {
        return false;
    }
    const int64_t elapsed = toNanoseconds(std::chrono::steady_clock::now()) - _stopTimeNs.load();
    return elapsed > std::chrono::duration_cast<std::chrono::nanoseconds>(_config.drainLimit).count();
}

void CapturePipeline::failGate() {
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        _gate.failed = true;
    }
    _gate.changed.notify_all();
}

bool CapturePipeline::isGateSettled() {
    const std::lock_guard<std::mutex> lock(_gate.mutex);
    return _gate.open || _gate.failed || _stopRequested.load();
}

void CapturePipeline::runCapture(size_t channel) {
    IVideoSource& source = *_sources[channel];
    if (!source.open()) {
        failGate();
        throw std::runtime_error("video source open failed channel=" + std::to_string(channel));
    }
    const std::optional<video_source_info> info = source.get_info();
    if (!info.has_value()) {
        failGate();
        source.close();
        throw std::runtime_error("video source gave no picture size channel=" + std::to_string(channel));
    }

    // the first picture is fetched before this channel counts as ready. a camera takes hundreds of
    // milliseconds over it, and ticks that start earlier would pass without a frame of this channel
    capture_clock_t::time_point readStart = capture_clock_t::now();
    video_read_result next;
    try {
        next = source.read();
        while (next.status == video_read_status::retry && !_stopRequested.load()) {
            next = source.read();
        }
    } catch (...) {
        // the other channels wait for a start that will not come: let them go before the exception leaves
        failGate();
        throw;
    }
    if (_stopRequested.load()) {
        source.close();
        return;
    }
    if (next.status != video_read_status::ok) {
        failGate();
        source.close();
        throw std::runtime_error("video source gave no first picture channel=" + std::to_string(channel));
    }
    const std::chrono::nanoseconds firstReadTime = capture_clock_t::now() - readStart;
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        _gate.infos[channel] = *info;
        _gate.readyCount += 1;
        if (_gate.readyCount == _channelCount && !_gate.failed) {
            _gate.clock.emplace(capture_clock_t::now() + START_LEAD, _config.fps);
            _gate.trigger = std::make_unique<TickTrigger>(*_gate.clock, _channelCount, _config.releaseWaitLimit);
            _gate.trigger->start();
            _gate.tickZeroWall = std::chrono::system_clock::now() + START_LEAD;
            _gate.open = true;
        }
    }
    _gate.changed.notify_all();

    // until the last channel is ready a live source is read on and the older picture is dropped:
    // a stream left unread falls behind the present and stalls later, and its first frame would be
    // as old as the wait was long. a file is left alone, nothing of it may be skipped
    uint64_t droppedBeforeStart = 0;
    if (source.isLive()) {
        while (!isGateSettled()) {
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
    if (!waitForGate()) {
        source.close();
        return;
    }
    const FrameClock clock = *_gate.clock;
    TickTrigger& trigger = *_gate.trigger;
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
    while (!_stopRequested.load()) {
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
            requestStop();
            break;
        }
        // every channel is released by the one trigger thread, so they wake together
        const capture_clock_t::time_point waitStart = capture_clock_t::now();
        const std::optional<uint64_t> released = trigger.waitForTick(nextAllowedTick);
        if (!released.has_value() || _stopRequested.load()) {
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
        frame.width = next.picture.width;
        frame.height = next.picture.height;
        frame.pixels = std::move(next.picture.pixels);
        nextAllowedTick = tick + 1;

        _queuedFrames[channel].fetch_add(1);
        stage_push_outcome<video_frame> outcome = _frameQueue->push(std::move(frame));
        if (outcome.result == push_result::rejected) {
            _queuedFrames[channel].fetch_sub(1);
        } else if (outcome.evicted.has_value()) {
            // the queue counts the drop; the set of the evicted frame will be rejected as incomplete
            _queuedFrames[outcome.evicted->channel].fetch_sub(1);
        }

        windowCount += 1;
        const capture_clock_t::time_point now = capture_clock_t::now();
        const bool windowOver = now - windowStart >= FPS_WINDOW;
        {
            const std::lock_guard<std::mutex> lock(_statusMutex);
            _status.channels[channel].capturedTotal += 1;
            channel_status& own = _status.channels[channel];
            own.skippedTickTotal += skipped;
            own.worstRead = std::max(own.worstRead, readTime);
            own.worstLateness = std::max(own.worstLateness, lateness);
            if (windowOver) {
                _status.channels[channel].fps =
                    static_cast<double>(windowCount) / std::chrono::duration<double>(now - windowStart).count();
            }
        }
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

void CapturePipeline::runEncode() {
    if (!waitForGate()) {
        // nothing will be encoded. the queue is emptied so that its counters stay consistent
        while (_frameQueue->popWait().has_value()) {
        }
        return;
    }

    std::vector<std::unique_ptr<IEncoder>> encoders;
    encoders.reserve(_channelCount);
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        encoder_config encoderConfig;
        encoderConfig.width = _gate.infos[channel].width;
        encoderConfig.height = _gate.infos[channel].height;
        encoderConfig.fps = _config.fps;
        encoderConfig.preset = _config.encoderPreset;
        encoderConfig.zeroLatency = _config.encoderZeroLatency;
        encoderConfig.threads = _config.encoderThreads;
        std::unique_ptr<IEncoder> encoder = _encoderFactory();
        if (encoder == nullptr || !encoder->open(encoderConfig)) {
            throw std::runtime_error("encoder open failed channel=" + std::to_string(channel));
        }
        encoders.push_back(std::move(encoder));
    }

    const uint64_t segmentTicks = _config.segmentSeconds * static_cast<uint64_t>(_config.fps);
    FrameSetAssembler assembler(_channelCount, MAX_WAITING_SETS);
    SyncVerifier verifier(SYNC_TOLERANCE);
    DrainReporter drain("encode");
    std::vector<frame_set> ready;
    std::vector<encoded_packet> packets;
    bool hasEncoded = false;
    bool lastLocked = true;
    uint64_t lastSegment = 0;
    uint64_t discarded = 0;

    const auto pushPackets = [this, &packets](size_t channel) {
        for (encoded_packet& packet : packets) {
            queued_packet item;
            item.channel = channel;
            item.packet = std::move(packet);
            // a full queue drops its oldest packet; the queue counts it
            _packetQueue->push(std::move(item));
        }
        packets.clear();
    };

    // the packets an encoder held back come out together when the run ends, more than the queue
    // may hold. no picture waits behind them, so the stage waits for the store stage instead of
    // dropping. the wait ends with the drain limit and when the store stage is gone; what is
    // pushed then is dropped and counted by the queue as before
    const auto pushPacketsAtEnd = [this, &packets](size_t channel) {
        for (encoded_packet& packet : packets) {
            while (!_packetQueue->waitForRoom(ROOM_WAIT_SLICE) && !isDrainOver() && !_storeEnded.load()) {
            }
            queued_packet item;
            item.channel = channel;
            item.packet = std::move(packet);
            _packetQueue->push(std::move(item));
        }
        packets.clear();
    };

    const auto processSet = [&](frame_set& set) {
        const sync_result verdict = verifier.verify(set, _channelCount);
        const bool locked = verdict.verdict == sync_verdict::locked;
        {
            const std::lock_guard<std::mutex> lock(_statusMutex);
            _status.sync = verifier.get_stats();
            _periodWorstOffset = std::max(_periodWorstOffset, verdict.maxOffset);
        }
        if (locked != lastLocked) {
            // one line per change, not per set: a dead channel would otherwise write 30 lines a second
            if (locked) {
                LOG_INFO(sync, stat, "sync locked tick={} offset_us={}", set.tick,
                         std::chrono::duration_cast<std::chrono::microseconds>(verdict.maxOffset).count());
            } else {
                LOG_WARN(sync, stat, "sync lost tick={} frames={} offset_us={}", set.tick, set.frames.size(),
                         std::chrono::duration_cast<std::chrono::microseconds>(verdict.maxOffset).count());
            }
            lastLocked = locked;
        }
        if (!locked) {
            return;  // assignment 3.3: only verified sets are encoded. the verifier counted the rejection
        }

        std::sort(set.frames.begin(), set.frames.end(), [](const video_frame& left, const video_frame& right) {
            return left.channel < right.channel;
        });
        const uint64_t segment = set.tick / segmentTicks;
        const bool forceKeyframe =
            _config.cutMode == segment_cut_mode::force_keyframe && (!hasEncoded || segment != lastSegment);
        for (const video_frame& frame : set.frames) {
            decoded_picture picture;
            picture.width = frame.width;
            picture.height = frame.height;
            picture.pixels = frame.pixels;
            // a keyframe the store stage asked for after a failed write (design 4.16)
            const bool requested = _keyframeRequests[frame.channel].exchange(false);
            if (!encoders[frame.channel]->encode(picture, set.tick, forceKeyframe || requested, packets)) {
                throw std::runtime_error("encode failed channel=" + std::to_string(frame.channel));
            }
            pushPackets(frame.channel);
        }
        hasEncoded = true;
        lastSegment = segment;
        const std::lock_guard<std::mutex> lock(_statusMutex);
        _status.encodedSetTotal += 1;
    };

    for (;;) {
        std::optional<video_frame> frame = _frameQueue->popWait();
        if (!frame.has_value()) {
            break;
        }
        _queuedFrames[frame->channel].fetch_sub(1);
        if (_stopRequested.load()) {
            if (isDrainOver()) {
                discarded += 1;
                continue;
            }
            drain.report(_frameQueue->get_stats().size);
        }
        assembler.add(std::move(*frame), ready);
        for (frame_set& set : ready) {
            processSet(set);
        }
        ready.clear();
    }

    if (!isDrainOver()) {
        assembler.flush(ready);
        for (frame_set& set : ready) {
            processSet(set);
        }
        for (size_t channel = 0; channel < _channelCount; ++channel) {
            if (!encoders[channel]->flush(packets)) {
                throw std::runtime_error("encoder flush failed channel=" + std::to_string(channel));
            }
            pushPacketsAtEnd(channel);
        }
    }
    for (const std::unique_ptr<IEncoder>& encoder : encoders) {
        encoder->close();
    }

    const frame_set_assembler_stats assembled = assembler.get_stats();
    LOG_INFO(encode, stat, "encode stage ended complete_sets={} incomplete_sets={} late_frames={} discarded={}",
             assembled.completeTotal, assembled.incompleteTotal, assembled.lateTotal, discarded);
    if (discarded > 0) {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        _status.discardedAtStopTotal += discarded;
    }
}

void CapturePipeline::runStore() {
    if (!waitForGate()) {
        while (_packetQueue->popWait().has_value()) {
        }
        return;
    }

    const std::filesystem::path directory =
        _config.outputRoot / (_config.collectorId + "_" + formatFileTime(_gate.tickZeroWall));
    std::error_code created;
    std::filesystem::create_directories(directory, created);
    if (created) {
        throw std::runtime_error("output directory could not be created: " + directory.string());
    }
    {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        _status.sessionStart = _gate.tickZeroWall;
        _status.sessionDirectory = directory;
    }

    IndexFile index;
    if (!index.open(directory / "index.csv")) {
        throw std::runtime_error("index file could not be opened in " + directory.string());
    }
    std::vector<std::unique_ptr<SegmentWriter>> writers;
    writers.reserve(_channelCount);
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        segment_writer_config writerConfig;
        writerConfig.directory = directory;
        writerConfig.channel = channel;
        writerConfig.fps = _config.fps;
        writerConfig.segmentTicks = _config.segmentSeconds * static_cast<uint64_t>(_config.fps);
        writerConfig.cutMode = _config.cutMode;
        writerConfig.tickZeroTime = _gate.tickZeroWall;
        writerConfig.makeFile = _config.segmentFileFactory;
        writers.push_back(std::make_unique<SegmentWriter>(writerConfig));
    }
    // tick of the last keyframe request per channel, nothing while the channel stores
    std::vector<std::optional<uint64_t>> requestedAt(_channelCount);
    const uint64_t requestSpacing = static_cast<uint64_t>(_config.fps);

    DrainReporter drain("store");
    std::vector<segment_record> closed;
    uint64_t discarded = 0;
    uint64_t failures = 0;
    const auto recordClosed = [&]() {
        for (const segment_record& record : closed) {
            if (!index.append(record)) {
                failures += 1;
            }
            // the status names the latest files only: the list must not grow with the run (P5)
            const std::lock_guard<std::mutex> lock(_statusMutex);
            if (_status.closedFiles.size() >= MAX_REPORTED_FILES) {
                _status.closedFiles.erase(_status.closedFiles.begin());
            }
            _status.closedFiles.push_back(directory.filename().string() + "/" + record.fileName);
        }
        closed.clear();
    };

    for (;;) {
        std::optional<queued_packet> item = _packetQueue->popWait();
        if (!item.has_value()) {
            break;
        }
        if (_stopRequested.load()) {
            if (isDrainOver()) {
                discarded += 1;
                continue;
            }
            drain.report(_packetQueue->get_stats().size);
        }
        // P3: the channel index travelled through a queue; it is checked before it is used
        if (item->channel >= writers.size()) {
            failures += 1;
            LOG_ERROR(store, prot, "packet refused reason=bad_channel channel={}", item->channel);
            continue;
        }
        const size_t channel = item->channel;
        SegmentWriter& writer = *writers[channel];
        const bool written = writer.write(item->packet, closed);
        recordClosed();
        if (!writer.needsKeyframe()) {
            requestedAt[channel].reset();
        } else if (!requestedAt[channel].has_value() || item->packet.tick >= *requestedAt[channel] + requestSpacing) {
            // once when the failure begins, then once a second while it lasts: every request costs
            // the encoder a large picture, and a disk that is still full would only waste it
            _keyframeRequests[channel].store(true);
            requestedAt[channel] = item->packet.tick;
        }
        const std::lock_guard<std::mutex> lock(_statusMutex);
        if (written) {
            _status.storedPacketTotal += 1;
        } else {
            _status.writeFailureTotal += 1;
        }
        _status.channels[channel].storing = writer.isStoring();
        _status.channels[channel].writeFailureTotal = writer.get_failure_total();
    }

    for (const std::unique_ptr<SegmentWriter>& writer : writers) {
        writer->close(closed);
    }
    recordClosed();
    index.close();

    LOG_INFO(store, stat, "store stage ended segments={} discarded={} index_failures={} directory={}",
             index.get_row_total(), discarded, failures, directory.string());
    const std::lock_guard<std::mutex> lock(_statusMutex);
    _status.discardedAtStopTotal += discarded;
    _status.writeFailureTotal += failures;
}
