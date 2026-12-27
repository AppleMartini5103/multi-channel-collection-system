#include "pipeline/StageContext.h"

#include <algorithm>

#include "util/log/Logger.h"

namespace {

// tick 0 lies this far after the last source has opened, so every capture thread reaches its
// first wait before the first tick
constexpr std::chrono::milliseconds START_LEAD(200);

int64_t toNanoseconds(std::chrono::steady_clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
}

}  // namespace

StageContext::StageContext(const pipeline_config& config, size_t channelCount)
    : _config(config)
    , _channelCount(channelCount)
    , _channelCapacity(std::max(config.channelCapacity, channelCount))
    , _plan(channelCount)
    , _frameQueue(
          makeStageQueue<video_frame>(config.queueBackend, config.frameQueueCapacity, overflow_policy::drop_oldest))
    , _packetQueue(
          makeStageQueue<queued_packet>(config.queueBackend, config.packetQueueCapacity, overflow_policy::drop_oldest))
    , _stopRequested(false)
    , _stopTimeNs(0)
    , _storeEnded(false)
    , _queuedFrames(std::make_unique<std::atomic<int64_t>[]>(_channelCapacity))
    , _keyframeRequests(std::make_unique<std::atomic<bool>[]>(_channelCapacity)) {
    for (size_t channel = 0; channel < _channelCapacity; ++channel) {
        _queuedFrames[channel].store(0);
        _keyframeRequests[channel].store(false);
    }
}

void StageContext::prepare() {
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        _gate.infos.resize(_channelCapacity);
    }
    // an entry for every channel there is room for: a channel that comes later finds its own
    const std::lock_guard<std::mutex> lock(_statusMutex);
    _status.channels.resize(_channelCapacity);
    for (size_t channel = 0; channel < _channelCapacity; ++channel) {
        _status.channels[channel].id = channel;
    }
}

const pipeline_config& StageContext::get_config() const {
    return _config;
}

size_t StageContext::get_channel_count() const {
    return _channelCount;
}

size_t StageContext::get_channel_capacity() const {
    return _channelCapacity;
}

ChannelPlan& StageContext::get_plan() {
    return _plan;
}

const ChannelPlan& StageContext::get_plan() const {
    return _plan;
}

IStageQueue<video_frame>& StageContext::get_frame_queue() {
    return *_frameQueue;
}

IStageQueue<queued_packet>& StageContext::get_packet_queue() {
    return *_packetQueue;
}

void StageContext::requestStop() {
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

bool StageContext::isStopRequested() const {
    return _stopRequested.load();
}

bool StageContext::isDrainOver() const {
    if (!_stopRequested.load() || _config.drainLimit.count() <= 0) {
        return false;
    }
    const int64_t elapsed = toNanoseconds(std::chrono::steady_clock::now()) - _stopTimeNs.load();
    return elapsed > std::chrono::duration_cast<std::chrono::nanoseconds>(_config.drainLimit).count();
}

void StageContext::markChannelReady(size_t channel, const video_source_info& info) {
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        if (channel >= _gate.infos.size()) {
            return;
        }
        _gate.infos[channel] = info;
        _gate.readyCount += 1;
        if (_gate.readyCount == _channelCount && !_gate.failed) {
            _gate.clock.emplace(capture_clock_t::now() + START_LEAD, _config.fps);
            _gate.trigger =
                std::make_unique<TickTrigger>(*_gate.clock, _plan, _config.releaseWaitLimit, _config.tickWait);
            _gate.trigger->start();
            _gate.tickZeroWall = std::chrono::system_clock::now() + START_LEAD;
            _gate.open = true;
        }
    }
    _gate.changed.notify_all();
}

void StageContext::failGate() {
    {
        const std::lock_guard<std::mutex> lock(_gate.mutex);
        _gate.failed = true;
    }
    _gate.changed.notify_all();
}

bool StageContext::isGateSettled() const {
    const std::lock_guard<std::mutex> lock(_gate.mutex);
    return _gate.open || _gate.failed || _stopRequested.load();
}

bool StageContext::waitForGate() {
    std::unique_lock<std::mutex> lock(_gate.mutex);
    _gate.changed.wait(lock, [this]() {
        return _gate.open || _gate.failed || _stopRequested.load();
    });
    return _gate.open && !_stopRequested.load();
}

const FrameClock& StageContext::get_clock() const {
    return *_gate.clock;
}

TickTrigger& StageContext::get_trigger() const {
    return *_gate.trigger;
}

video_source_info StageContext::get_source_info(size_t channel) const {
    const std::lock_guard<std::mutex> lock(_gate.mutex);
    return channel < _gate.infos.size() ? _gate.infos[channel] : video_source_info{};
}

void StageContext::set_source_info(size_t channel, const video_source_info& info) {
    const std::lock_guard<std::mutex> lock(_gate.mutex);
    if (channel < _gate.infos.size()) {
        _gate.infos[channel] = info;
    }
}

std::chrono::system_clock::time_point StageContext::get_tick_zero_wall() const {
    const std::lock_guard<std::mutex> lock(_gate.mutex);
    return _gate.tickZeroWall;
}

void StageContext::addQueuedFrame(size_t channel) {
    if (channel < _channelCapacity) {
        _queuedFrames[channel].fetch_add(1);
    }
}

void StageContext::removeQueuedFrame(size_t channel) {
    if (channel < _channelCapacity) {
        _queuedFrames[channel].fetch_sub(1);
    }
}

void StageContext::requestKeyframe(size_t channel) {
    if (channel < _channelCapacity) {
        _keyframeRequests[channel].store(true);
    }
}

bool StageContext::takeKeyframeRequest(size_t channel) {
    return channel < _channelCapacity && _keyframeRequests[channel].exchange(false);
}

void StageContext::markStoreEnded() {
    _storeEnded.store(true);
}

bool StageContext::hasStoreEnded() const {
    return _storeEnded.load();
}

void StageContext::recordVerdict(const sync_stats& stats, std::chrono::nanoseconds offset) {
    const std::lock_guard<std::mutex> lock(_statusMutex);
    _status.sync = stats;
    _periodWorstOffset = std::max(_periodWorstOffset, offset);
}

pipeline_status StageContext::get_status() const {
    pipeline_status snapshot;
    {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        snapshot = _status;
    }
    // the channels the run has now. the entries of the others are kept and not reported
    const size_t reported = std::min(_plan.get_latest_count(), snapshot.channels.size());
    snapshot.channels.resize(reported);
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

std::chrono::nanoseconds StageContext::takePeriodWorstOffset() {
    const std::lock_guard<std::mutex> lock(_statusMutex);
    const std::chrono::nanoseconds worst = _periodWorstOffset;
    _periodWorstOffset = std::chrono::nanoseconds(0);
    return worst;
}
