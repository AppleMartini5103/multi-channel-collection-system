#include "app/CollectorController.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "encoder/FfmpegEncoder.h"
#include "encoder/X264Encoder.h"
#include "model/CaptureLimits.h"
#include "model/CollectorStatus.h"
#include "source/CsvSensorSource.h"
#include "source/FileVideoSource.h"
#include "source/JitterBufferVideoSource.h"
#include "source/NetworkStreamVideoSource.h"
#include "source/ReadAheadVideoSource.h"
#include "source/SimulatedSensorSource.h"
#include "source/WebcamVideoSource.h"
#include "util/log/Logger.h"

namespace {

// assignment overview: 2 MP (1920x1080) video input
constexpr int REQUESTED_CAMERA_WIDTH = 1920;
constexpr int REQUESTED_CAMERA_HEIGHT = 1080;

// pictures of one channel alive besides the queued ones: the one being read, the one the capture
// thread holds and the one in the encoder (design 4.18, implementation assumption)
constexpr size_t PICTURES_IN_FLIGHT = 3;

// a camera and a stream deliver at their own pace: a few pictures are held back so that a late one
// does not leave its tick without a frame
std::unique_ptr<IVideoSource> withJitterBuffer(std::unique_ptr<IVideoSource> live, const app_config& config) {
    if (config.jitterBufferFrames == 0) {
        return live;
    }
    return std::make_unique<JitterBufferVideoSource>(std::move(live), config.jitterBufferFrames);
}

// the source of one configured channel. nothing, with the reason in error, when the settings do not give one
std::unique_ptr<IVideoSource> makeSource(const app_config& config, size_t index, std::string& error) {
    if (index >= config.channels.size()) {
        error = "channel is not configured";
        return nullptr;
    }
    const channel_config& channel = config.channels[index];
    if (channel.type == channel_source_type::webcam) {
        const std::optional<int> deviceIndex = parseWebcamIndex(channel.path);
        if (!deviceIndex.has_value()) {
            error = "webcam path is not a device index";
            return nullptr;
        }
        // the size of the assignment is asked for; the camera decides what it delivers
        camera_request request;
        request.deviceIndex = *deviceIndex;
        request.width = REQUESTED_CAMERA_WIDTH;
        request.height = REQUESTED_CAMERA_HEIGHT;
        request.fps = config.fps;
        // the library that reads the camera is a setting of the channel (capture.channels[].backend)
        std::unique_ptr<ICameraDevice> device =
            channel.backend == camera_backend::ccap ? makeCcapCameraDevice() : makeOpenCvCameraDevice();
        return withJitterBuffer(std::make_unique<WebcamVideoSource>(request, std::move(device)), config);
    }
    if (channel.type == channel_source_type::network) {
        network_stream_config streamConfig;
        streamConfig.url = channel.path;
        streamConfig.decoderThreads = config.decoderThreads;
        streamConfig.idleBufferLimit = config.queueFrameSets + config.jitterBufferFrames + PICTURES_IN_FLIGHT;
        return withJitterBuffer(std::make_unique<NetworkStreamVideoSource>(streamConfig), config);
    }
    file_video_config fileConfig;
    fileConfig.path = channel.path;
    fileConfig.loop = channel.loop;
    fileConfig.decoderThreads = config.decoderThreads;
    fileConfig.idleBufferLimit = config.queueFrameSets + config.readAheadFrames + PICTURES_IN_FLIGHT;
    std::unique_ptr<IVideoSource> file = std::make_unique<FileVideoSource>(fileConfig);
    if (config.readAheadFrames > 0) {
        // a file can be read ahead of its ticks; a camera and a stream deliver at their own pace
        file = std::make_unique<ReadAheadVideoSource>(std::move(file), config.readAheadFrames);
    }
    return file;
}

std::vector<std::unique_ptr<IVideoSource>> makeSources(const app_config& config, size_t channelCount,
                                                       std::string& error) {
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (size_t index = 0; index < channelCount; ++index) {
        std::unique_ptr<IVideoSource> source = makeSource(config, index, error);
        if (source == nullptr) {
            return {};
        }
        sources.push_back(std::move(source));
    }
    return sources;
}

pipeline_config makePipelineConfig(const app_config& config) {
    pipeline_config pipeline;
    pipeline.collectorId = config.collectorId;
    pipeline.fps = config.fps;
    pipeline.encoderPreset = config.encoderPreset;
    pipeline.encoderZeroLatency = config.encoderZeroLatency;
    pipeline.encoderThreads = config.encoderThreads;
    // design 4.22: a run has room for every configured channel, whatever number it starts with
    pipeline.channelCapacity = config.channels.size();
    // the frame queue is counted in frames; the configuration counts whole sets
    pipeline.frameQueueCapacity = config.queueFrameSets * config.channels.size();
    pipeline.packetQueueCapacity = config.queuePackets;
    pipeline.queueBackend =
        config.queueBackend == queue_backend::lock_free ? stage_queue_backend::lock_free : stage_queue_backend::mutex;
    pipeline.outputRoot = config.outputDir;
    pipeline.segmentSeconds = config.segmentSeconds;
    pipeline.cutMode = config.cutMode;
    pipeline.drainLimit = config.drainLimit;
    pipeline.releaseWaitLimit = config.releaseWaitLimit;
    pipeline.tickWait = config.tickWait == tick_wait::sleep ? tick_wait_mode::sleep : tick_wait_mode::spin;
    pipeline.rejectedSet =
        config.rejectedSet == rejected_set::store ? rejected_set_policy::store : rejected_set_policy::drop;
    return pipeline;
}

std::unique_ptr<ISensorSource> makeSensorSource(const app_config& config) {
    if (config.sensorType == sensor_source_type::csv) {
        csv_sensor_config csvConfig;
        csvConfig.path = config.sensorPath;
        csvConfig.loop = config.sensorLoop;
        return std::make_unique<CsvSensorSource>(csvConfig);
    }
    simulated_sensor_config simulated;
    simulated.seed = config.sensorSeed;
    simulated.temperature = config.sensorTemperature;
    simulated.humidity = config.sensorHumidity;
    simulated.acceleration = config.sensorAcceleration;
    return std::make_unique<SimulatedSensorSource>(simulated);
}

// the time a file name ends with, YYYYMMDD_HHMMSS before the extension. names sort by it
std::string fileTimeOf(const std::string& name) {
    constexpr size_t FILE_TIME_LENGTH = 15;
    const size_t dot = name.rfind('.');
    if (dot == std::string::npos || dot < FILE_TIME_LENGTH) {
        return std::string();
    }
    return name.substr(dot - FILE_TIME_LENGTH, FILE_TIME_LENGTH);
}

// video and sensor files in the order they were begun, the latest MAX_REPORTED_FILES of them
std::vector<std::string> mergeFiles(std::vector<std::string> video, const std::vector<std::string>& sensor) {
    video.insert(video.end(), sensor.begin(), sensor.end());
    std::stable_sort(video.begin(), video.end(), [](const std::string& left, const std::string& right) {
        return fileTimeOf(left) < fileTimeOf(right);
    });
    if (video.size() > MAX_REPORTED_FILES) {
        video.erase(video.begin(), video.end() - static_cast<std::ptrdiff_t>(MAX_REPORTED_FILES));
    }
    return video;
}

}  // namespace

CollectorController::CollectorController(const app_config& config)
    : _config(config)
    , _channelCount(config.channels.size())
    , _ended(false) {
}

CollectorController::~CollectorController() {
    try {
        // named with its class: a destructor does not reach an override of a derived class
        CollectorController::stop();
    } catch (...) {
        reportDestructorFailure("CollectorController");
    }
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
    // design 4.23: one guard for the video files and the sensor files of this start. a new start
    // makes a new one, which reads the disk again
    _diskGuard = std::make_shared<DiskGuard>(_config.diskUsageStopPercent, [root = _config.outputDir]() {
        return readDiskUsagePercent(root);
    });
    pipeline_config pipelineConfig = makePipelineConfig(_config);
    pipelineConfig.diskGuard = _diskGuard;
    std::unique_ptr<CapturePipeline> pipeline = std::make_unique<CapturePipeline>(
        pipelineConfig, std::move(sources), [backend = _config.encoderBackend]() -> std::unique_ptr<IEncoder> {
            // the way the encoder library is called is a setting (encoder.backend)
            if (backend == encoder_backend::ffmpeg) {
                return std::make_unique<FfmpegEncoder>();
            }
            return std::make_unique<X264Encoder>();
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
    startSensors(running);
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
    // the sensor thread asks the pipeline for the session folder: end it before the pipeline goes
    if (_sensors != nullptr) {
        _sensors->stop();
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (_sensors != nullptr) {
            _lastSample = _sensors->get_latest();
            _lastSensorFiles = _sensors->get_closed_files();
            _sensors.reset();
        }
        _lastStatus = _pipeline->get_status();
        _pipeline.reset();
    }
    _ended.store(false);
    LOG_INFO(app, life, "collection stopped ok={} reason={}", _result.ok, _result.ok ? "none" : _result.error);
    return _result;
}

bool CollectorController::set_channel_count(size_t count) {
    if (!isValidChannelCount(count) || count > _config.channels.size()) {
        return false;
    }
    CapturePipeline* running = nullptr;
    size_t current = 0;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        running = _pipeline.get();
        current = _channelCount;
    }
    if (count == current) {
        return true;
    }
    if (running != nullptr && !_ended.load()) {
        // design 4.22: the pipeline goes on. only the last channel comes or goes
        if (count + 1 == current) {
            if (!running->removeChannel()) {
                return false;
            }
        } else if (count == current + 1) {
            std::string sourceError;
            std::unique_ptr<IVideoSource> source = makeSource(_config, current, sourceError);
            if (source == nullptr) {
                LOG_ERROR(app, cfg, "channel count not applied reason={} channel={}", sourceError, current);
                return false;
            }
            // true means taken: whether the source opens is known later (takeChannelChangeFailure)
            if (!running->addChannel(std::move(source))) {
                return false;
            }
        } else {
            LOG_ERROR(app, cmd, "channel count not applied reason=more_than_one_channel count={} channels={}", count,
                      current);
            return false;
        }
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    _channelCount = count;
    return true;
}

bool CollectorController::takeChannelChangeFailure() {
    const std::lock_guard<std::mutex> lock(_mutex);
    if (_pipeline == nullptr || !_pipeline->takeChannelChangeFailure()) {
        return false;
    }
    // the channel that was let in did not come: the collector has what its pipeline has
    _channelCount = _pipeline->get_channel_count();
    LOG_ERROR(app, cmd, "channel count not applied reason=source_failed channels={}", _channelCount);
    return true;
}

size_t CollectorController::get_channel_count() const {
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
    // and while a channel that was let in is still opening its source (design 4.22). what the
    // pipeline reports of the others is kept
    const size_t reported = std::min(input.pipeline.channels.size(), _channelCount);
    input.pipeline.channels.resize(_channelCount);
    for (size_t index = reported; index < _channelCount; ++index) {
        input.pipeline.channels[index] = channel_status();
        input.pipeline.channels[index].id = index;
    }
    input.sensor = _sensors != nullptr ? _sensors->get_latest() : _lastSample;
    input.pipeline.closedFiles = mergeFiles(std::move(input.pipeline.closedFiles),
                                            _sensors != nullptr ? _sensors->get_closed_files() : _lastSensorFiles);
    input.now = capture_clock_t::now();
    input.wallNow = std::chrono::system_clock::now();
    return input;
}

pipeline_status CollectorController::get_pipeline_status() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _pipeline != nullptr ? _pipeline->get_status() : _lastStatus;
}

void CollectorController::startSensors(CapturePipeline* running) {
    sensor_collector_config sensorConfig;
    sensorConfig.period = _config.sensorPeriod;
    sensorConfig.segmentSeconds = _config.segmentSeconds;
    sensorConfig.diskGuard = _diskGuard;
    // the session folder exists once the store stage has created it: asked on the sensor thread
    sensor_session_provider_t provider = [running]() -> std::optional<sensor_session> {
        const pipeline_status status = running->get_status();
        if (status.sessionDirectory.empty()) {
            return std::nullopt;
        }
        return sensor_session{status.sessionDirectory, status.sessionStart};
    };
    std::unique_ptr<SensorCollector> sensors =
        std::make_unique<SensorCollector>(sensorConfig, makeSensorSource(_config), std::move(provider));
    if (!sensors->start()) {
        // the video is collected without the sensors; the status reports no reading (P4)
        LOG_WARN(app, life, "sensors not collected reason=sensor_collector_not_started");
        return;
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    _sensors = std::move(sensors);
}
