#include "component/StatusBuilder.h"

#include <utility>

#include "util/time/TimeText.h"

StatusBuilder::StatusBuilder(std::string collectorId, int targetFps, capture_clock_t::time_point started)
    : _collectorId(std::move(collectorId))
    , _targetFps(targetFps)
    , _previousTime(started)
    , _previousVerified(0)
    , _previousRejected(0) {
}

collector_status StatusBuilder::build(const status_input& input) {
    collector_status status;
    status.collectorId = _collectorId;
    status.timestamp = formatMilliTime(input.wallNow);
    status.state = input.state;
    status.targetFps = _targetFps;

    const double elapsedSeconds = std::chrono::duration<double>(input.now - _previousTime).count();
    _previousCaptured.resize(input.pipeline.channels.size(), 0);
    for (size_t index = 0; index < input.pipeline.channels.size(); ++index) {
        const channel_status& channel = input.pipeline.channels[index];
        channel_report report;
        report.id = channel.id;
        report.queueLength = channel.queueLength;
        report.storing = channel.storing;
        report.writeFailures = channel.writeFailureTotal;
        // a total that went back means the pipeline was started again: count from zero
        const uint64_t before = channel.capturedTotal >= _previousCaptured[index] ? _previousCaptured[index] : 0;
        if (elapsedSeconds > 0.0) {
            report.fps = static_cast<double>(channel.capturedTotal - before) / elapsedSeconds;
        }
        _previousCaptured[index] = channel.capturedTotal;
        status.channels.push_back(report);
    }

    const sync_stats& sync = input.pipeline.sync;
    const uint64_t verifiedBefore = sync.verifiedTotal >= _previousVerified ? _previousVerified : 0;
    const uint64_t rejectedBefore = sync.rejectedTotal >= _previousRejected ? _previousRejected : 0;
    const uint64_t verified = sync.verifiedTotal - verifiedBefore;
    const uint64_t rejected = sync.rejectedTotal - rejectedBefore;
    // nothing verified means nothing can be called synchronized: 0.00 and false (user decision 2026-11-29)
    status.locked = verified > 0 && rejected == 0;
    status.maxOffsetMs =
        verified > 0 ? std::chrono::duration<double, std::milli>(input.periodWorstOffset).count() : 0.0;
    _previousVerified = sync.verifiedTotal;
    _previousRejected = sync.rejectedTotal;
    _previousTime = input.now;

    status.sensor = input.sensor;
    status.storedFiles = input.pipeline.closedFiles;
    status.rejectedSets = sync.rejectedTotal;
    status.droppedFrames = input.pipeline.frameQueue.droppedTotal;
    status.droppedPackets = input.pipeline.packetQueue.droppedTotal;
    return status;
}
