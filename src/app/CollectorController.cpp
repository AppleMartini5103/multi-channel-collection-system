#include "app/CollectorController.h"

#include <utility>
#include <vector>

#include "encoder/X264Encoder.h"
#include "model/CaptureLimits.h"
#include "source/FileVideoSource.h"
#include "util/log/Logger.h"

namespace {

std::vector<std::unique_ptr<IVideoSource>> makeSources(const app_config& config, size_t channelCount,
                                                       std::string& error) {
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (size_t index = 0; index < channelCount; ++index) {
        const channel_config& channel = config.channels[index];
        if (channel.type != channel_source_type::file) {
            error = "only the file video source is implemented in this build";
            return {};
        }
        file_video_config fileConfig;
        fileConfig.path = channel.path;
        fileConfig.loop = channel.loop;
        fileConfig.decoderThreads = config.decoderThreads;
        sources.push_back(std::make_unique<FileVideoSource>(fileConfig));
    }
    return sources;
}

pipeline_config makePipelineConfig(const app_config& config, size_t channelCount) {
    pipeline_config pipeline;
    pipeline.collectorId = config.collectorId;
    pipeline.fps = config.fps;
    pipeline.encoderPreset = config.encoderPreset;
    pipeline.encoderZeroLatency = config.encoderZeroLatency;
    pipeline.encoderThreads = config.encoderThreads;
    // the frame queue is counted in frames; the configuration counts whole sets
    pipeline.frameQueueCapacity = config.queueFrameSets * channelCount;
    pipeline.packetQueueCapacity = config.queuePackets;
    pipeline.outputRoot = config.outputDir;
    pipeline.segmentSeconds = config.segmentSeconds;
    pipeline.cutMode = config.cutMode;
    pipeline.drainLimit = config.drainLimit;
    return pipeline;
}

}  // namespace

CollectorController::CollectorController(const app_config& config)
    : _config(config)
    , _channelCount(config.channels.size())
    , _ended(false) {
}

CollectorController::~CollectorController() {
    stop();
}

bool CollectorController::start() {
    size_t channelCount = 0;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_pipeline != nullptr) {
            LOG_WARN(app, cmd, "start ignored reason=already_running");
            return false;
        }
        channelCount = _channelCount;
    }

    std::string sourceError;
    std::vector<std::unique_ptr<IVideoSource>> sources = makeSources(_config, channelCount, sourceError);
    if (sources.empty()) {
        LOG_ERROR(app, cfg, "sources refused reason={}", sourceError);
        return false;
    }
    std::unique_ptr<CapturePipeline> pipeline =
        std::make_unique<CapturePipeline>(makePipelineConfig(_config, channelCount), std::move(sources), []() {
            return std::unique_ptr<IEncoder>(std::make_unique<X264Encoder>());
        });
    if (!pipeline->start()) {
        return false;
    }

    CapturePipeline* running = pipeline.get();
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _pipeline = std::move(pipeline);
    }
    _ended.store(false);
    _waiter = std::thread([this, running]() {
        _result = running->wait();
        _ended.store(true);
    });
    LOG_INFO(app, life, "collection started channels={}", channelCount);
    return true;
}

pipeline_result CollectorController::stop() {
    CapturePipeline* running = nullptr;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        running = _pipeline.get();
    }
    if (running == nullptr) {
        pipeline_result nothing;
        nothing.ok = true;
        return nothing;
    }

    running->requestStop();
    if (_waiter.joinable()) {
        _waiter.join();
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _lastStatus = _pipeline->get_status();
        _pipeline.reset();
    }
    _ended.store(false);
    LOG_INFO(app, life, "collection stopped ok={} reason={}", _result.ok, _result.ok ? "none" : _result.error);
    return _result;
}

bool CollectorController::set_channelCount(size_t count) {
    if (!isValidChannelCount(count) || count > _config.channels.size()) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    _channelCount = count;
    return true;
}

size_t CollectorController::get_channelCount() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _channelCount;
}

bool CollectorController::isRunning() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _pipeline != nullptr;
}

bool CollectorController::hasEnded() const {
    return _ended.load();
}

status_input CollectorController::makeStatusInput() {
    status_input input;
    const std::lock_guard<std::mutex> lock(_mutex);
    if (_pipeline != nullptr && !_ended.load()) {
        input.pipeline = _pipeline->get_status();
        input.periodWorstOffset = _pipeline->takePeriodWorstOffset();
        input.state = collector_state::running;
    } else {
        // stopped: the totals of the last run stand still, so the period values come out as zero
        input.pipeline = _pipeline != nullptr ? _pipeline->get_status() : _lastStatus;
        input.state = collector_state::stopped;
    }
    // a status always names the channels the collector is set to, also before the first frame
    if (input.pipeline.channels.size() != _channelCount) {
        input.pipeline.channels.assign(_channelCount, channel_status());
        for (size_t index = 0; index < _channelCount; ++index) {
            input.pipeline.channels[index].id = index;
        }
    }
    input.now = capture_clock_t::now();
    input.wallNow = std::chrono::system_clock::now();
    return input;
}

pipeline_status CollectorController::get_pipeline_status() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _pipeline != nullptr ? _pipeline->get_status() : _lastStatus;
}
