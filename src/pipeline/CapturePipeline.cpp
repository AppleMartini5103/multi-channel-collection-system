#include "pipeline/CapturePipeline.h"

#include <exception>
#include <optional>
#include <utility>

#include "model/CaptureLimits.h"
#include "util/log/Logger.h"

namespace {

// the threads besides the capture threads, and their places in the lists
constexpr size_t STAGE_THREADS = 2;
constexpr size_t ENCODE_THREAD = 0;
constexpr size_t STORE_THREAD = 1;

}  // namespace

CapturePipeline::CapturePipeline(const pipeline_config& config, std::vector<std::unique_ptr<IVideoSource>> sources,
                                 encoder_factory_t encoderFactory)
    : _channelCount(sources.size())
    , _hasEncoderFactory(static_cast<bool>(encoderFactory))
    , _context(config, sources.size())
    , _captures(_context.get_channel_capacity())
    , _encodeStage(_context, std::move(encoderFactory))
    , _storeStage(_context)
    , _activeCaptures(0)
    , _joining(false)
    , _joinFailed(false)
    , _started(false) {
    for (size_t channel = 0; channel < sources.size(); ++channel) {
        _captures[channel].source = std::move(sources[channel]);
    }
}

CapturePipeline::~CapturePipeline() {
    requestStop();
    for (capture_slot& slot : _captures) {
        if (slot.thread.joinable()) {
            slot.thread.join();
        }
    }
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
}

bool CapturePipeline::start() {
    const pipeline_config& config = _context.get_config();
    if (_started) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=already_started");
        return false;
    }
    if (!isValidChannelCount(_channelCount) || !isValidCaptureFps(config.fps)) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=out_of_range channels={} fps={}", _channelCount, config.fps);
        return false;
    }
    if (config.frameQueueCapacity < _channelCount || config.packetQueueCapacity == 0 || config.segmentSeconds == 0 ||
        config.outputRoot.empty() || !_hasEncoderFactory) {
        LOG_ERROR(app, cfg, "pipeline start refused reason=bad_config frame_queue={} packet_queue={} segment_s={}",
                  config.frameQueueCapacity, config.packetQueueCapacity, config.segmentSeconds);
        return false;
    }
    for (size_t channel = 0; channel < _channelCount; ++channel) {
        if (_captures[channel].source == nullptr) {
            LOG_ERROR(app, cfg, "pipeline start refused reason=missing_source");
            return false;
        }
    }

    _context.prepare();
    _promises.resize(STAGE_THREADS);
    _futures.reserve(STAGE_THREADS);
    for (std::promise<void>& promise : _promises) {
        _futures.push_back(promise.get_future());
    }
    // counted before the first thread runs: a thread that ends at once must not find the count at zero
    _activeCaptures.store(_channelCount);
    _started = true;

    for (size_t channel = 0; channel < _channelCount; ++channel) {
        startCapture(channel, false);
    }
    _threads.reserve(STAGE_THREADS);
    _threads.emplace_back([this]() {
        runStage(_promises[ENCODE_THREAD], "encode", [this]() {
            _encodeStage.run();
        });
        // whatever ended the encode stage, the store stage must see the end of its input
        _context.get_packet_queue().close();
    });
    _threads.emplace_back([this]() {
        runStage(_promises[STORE_THREAD], "store", [this]() {
            _storeStage.run();
        });
        // whatever ended the store stage, the encode stage must not wait for it any longer
        _context.markStoreEnded();
    });
    LOG_INFO(app, life, "pipeline started channels={} fps={} segment_s={} cut_mode={}", _channelCount, config.fps,
             config.segmentSeconds, toText(config.cutMode));
    return true;
}

void CapturePipeline::requestStop() {
    _context.requestStop();
}

pipeline_result CapturePipeline::wait() {
    pipeline_result result;
    if (!_started) {
        result.error = "not started";
        return result;
    }
    for (capture_slot& slot : _captures) {
        if (slot.thread.joinable()) {
            slot.thread.join();
        }
    }
    for (std::thread& thread : _threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    result.ok = true;
    // the capture threads first, then the encode and the store thread: the first failure is reported
    std::vector<std::future<void>*> ends;
    ends.reserve(_captures.size() + _futures.size());
    for (capture_slot& slot : _captures) {
        ends.push_back(&slot.result);
    }
    for (std::future<void>& future : _futures) {
        ends.push_back(&future);
    }
    for (std::future<void>* end : ends) {
        std::future<void>& future = *end;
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

bool CapturePipeline::canChangeChannels(const char* change) {
    if (!_started) {
        LOG_WARN(app, cmd, "channel change refused reason=not_started change={}", change);
        return false;
    }
    // the ticks are counted from the start of the run on: before that there is no tick to change at.
    // blocks while the sources open, and answers when the start failed or a stop was requested
    if (!_context.waitForGate()) {
        LOG_WARN(app, cmd, "channel change refused reason=not_running change={}", change);
        return false;
    }
    if (_joining.load()) {
        LOG_WARN(app, cmd, "channel change refused reason=change_in_progress change={}", change);
        return false;
    }
    return true;
}

bool CapturePipeline::removeChannel() {
    if (!canChangeChannels("remove")) {
        return false;
    }
    const size_t count = _context.get_plan().get_latest_count();
    if (count == 0 || !isValidChannelCount(count - 1)) {
        LOG_WARN(app, cmd, "channel change refused reason=out_of_range change=remove channels={}", count);
        return false;
    }
    const std::optional<uint64_t> fromTick = _context.get_trigger().scheduleChannelCount(count - 1);
    if (!fromTick.has_value()) {
        LOG_WARN(app, cmd, "channel change refused reason=stopping change=remove");
        return false;
    }
    LOG_INFO(app, life, "channel leaves channel={} from_tick={} channels={}", count - 1, *fromTick, count - 1);
    return true;
}

bool CapturePipeline::addChannel(std::unique_ptr<IVideoSource> source) {
    if (!canChangeChannels("add")) {
        return false;
    }
    const size_t channel = _context.get_plan().get_latest_count();
    if (source == nullptr || channel >= _captures.size() || !isValidChannelCount(channel + 1)) {
        LOG_WARN(app, cmd, "channel change refused reason={} change=add channels={}",
                 source == nullptr ? "missing_source" : "no_room", channel);
        return false;
    }
    capture_slot& slot = _captures[channel];
    // a channel that had this place ends at the tick its leaving began with, or has failed to come
    if (slot.thread.joinable()) {
        slot.thread.join();
    }
    if (_context.isStopRequested()) {
        // that thread may have ended with an error: wait() reports it
        LOG_WARN(app, cmd, "channel change refused reason=not_running change=add");
        return false;
    }
    // the stage of the channel that had this place refers to its source: it goes first
    slot.stage.reset();
    slot.source = std::move(source);
    _joining.store(true);
    _activeCaptures.fetch_add(1);
    startCapture(channel, true);
    LOG_INFO(app, life, "channel comes channel={}", channel);
    return true;
}

bool CapturePipeline::takeChannelChangeFailure() {
    return _joinFailed.exchange(false);
}

size_t CapturePipeline::get_channel_count() const {
    return _context.get_plan().get_latest_count();
}

void CapturePipeline::startCapture(size_t channel, bool joining) {
    capture_slot& slot = _captures[channel];
    slot.stage = std::make_unique<CaptureStage>(_context, channel, *slot.source);
    // a new promise each time: the one of a thread that had this place is used up
    slot.done = std::promise<void>();
    slot.result = slot.done.get_future();
    slot.thread = std::thread([this, channel, joining]() {
        capture_slot& own = _captures[channel];
        runStage(own.done, "capture", [this, &own, joining]() {
            if (!joining) {
                own.stage->run();
                return;
            }
            const channel_join_result joined = own.stage->join();
            if (joined == channel_join_result::failed) {
                _joinFailed.store(true);
            }
            // from here on the next change may be asked for
            _joining.store(false);
            if (joined == channel_join_result::joined) {
                own.stage->runJoined();
            }
        });
        onCaptureEnded();
    });
}

pipeline_status CapturePipeline::get_status() const {
    return _context.get_status();
}

std::chrono::nanoseconds CapturePipeline::takePeriodWorstOffset() {
    return _context.takePeriodWorstOffset();
}

template <typename Body>
void CapturePipeline::runStage(std::promise<void>& done, const char* name, Body body) {
    try {
        body();
        done.set_value();
    } catch (const std::exception& error) {
        LOG_ERROR(app, sys, "stage failed stage={} reason={}", name, error.what());
        done.set_exception(std::current_exception());
        _context.requestStop();
    } catch (...) {
        LOG_ERROR(app, sys, "stage failed stage={} reason=unknown_exception", name);
        done.set_exception(std::current_exception());
        _context.requestStop();
    }
}

void CapturePipeline::onCaptureEnded() {
    if (_activeCaptures.fetch_sub(1) == 1) {
        // the last capture thread is gone: the encode stage may finish what is queued and end
        _context.get_frame_queue().close();
    }
}
