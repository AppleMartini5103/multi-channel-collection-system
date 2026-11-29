#include <csignal>
#include <cstdint>
#include <cstdlib>

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "component/StatusBuilder.h"
#include "network/StatusReporter.h"
#include "config/AppConfig.h"
#include "encoder/X264Encoder.h"
#include "network/HttpStatusSender.h"
#include "network/ServerUrl.h"
#include "pipeline/CapturePipeline.h"
#include "protocol/StatusJson.h"
#include "source/FileVideoSource.h"
#include "util/log/Logger.h"

namespace {

constexpr std::chrono::milliseconds WATCH_PERIOD(100);
constexpr std::chrono::seconds STATUS_LOG_PERIOD(20);  // user decision 2026-11-28

// set by the signal handler, read by the watcher thread
std::atomic<bool> g_stopSignalled{false};

void onStopSignal(int) {
    g_stopSignalled.store(true);
}

struct command_line {
    std::string configPath;
    int64_t durationSeconds = 0;  // 0 runs until a stop signal or the end of a source
    bool showHelp = false;
    bool valid = true;
};

command_line parseCommandLine(int argc, char** argv) {
    command_line parsed;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            parsed.showHelp = true;
        } else if (argument == "--config" && index + 1 < argc) {
            parsed.configPath = argv[++index];
        } else if (argument == "--duration" && index + 1 < argc) {
            char* end = nullptr;
            const long long value = std::strtoll(argv[++index], &end, 10);
            if (end == nullptr || *end != '\0' || value < 0) {
                parsed.valid = false;
            }
            parsed.durationSeconds = value;
        } else {
            parsed.valid = false;
        }
    }
    if (!parsed.showHelp && parsed.configPath.empty()) {
        parsed.valid = false;
    }
    return parsed;
}

void printUsage() {
    std::cout << "usage: collector --config <file.json> [--duration <seconds>]\n"
                 "  --config    configuration file, see config/collector.example.json\n"
                 "  --duration  stop after this many seconds. without it the collector runs until\n"
                 "              Ctrl+C or until a video source ends\n";
}

std::vector<std::unique_ptr<IVideoSource>> makeSources(const app_config& config, std::string& error) {
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (const channel_config& channel : config.channels) {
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

pipeline_config makePipelineConfig(const app_config& config) {
    pipeline_config pipeline;
    pipeline.collectorId = config.collectorId;
    pipeline.fps = config.fps;
    pipeline.encoderPreset = config.encoderPreset;
    pipeline.encoderZeroLatency = config.encoderZeroLatency;
    pipeline.encoderThreads = config.encoderThreads;
    // the frame queue is counted in frames; the configuration counts whole sets
    pipeline.frameQueueCapacity = config.queueFrameSets * config.channels.size();
    pipeline.packetQueueCapacity = config.queuePackets;
    pipeline.outputRoot = config.outputDir;
    pipeline.segmentSeconds = config.segmentSeconds;
    pipeline.cutMode = config.cutMode;
    pipeline.drainLimit = config.drainLimit;
    return pipeline;
}

void logStatus(const pipeline_status& status) {
    for (const channel_status& channel : status.channels) {
        LOG_INFO(app, stat, "channel id={} fps={:.2f} captured={} queue_length={}", channel.id, channel.fps,
                 channel.capturedTotal, channel.queueLength);
    }
    LOG_INFO(app, stat, "sync verified={} locked={} rejected={} last_offset_us={} worst_offset_us={} last_locked={}",
             status.sync.verifiedTotal, status.sync.lockedTotal, status.sync.rejectedTotal,
             std::chrono::duration_cast<std::chrono::microseconds>(status.sync.lastOffset).count(),
             std::chrono::duration_cast<std::chrono::microseconds>(status.sync.worstOffset).count(),
             status.sync.lastLocked);
    LOG_INFO(app, stat,
             "queues frame_size={} frame_high={} frame_dropped={} packet_size={} packet_high={} packet_dropped={}",
             status.frameQueue.size, status.frameQueue.highWater, status.frameQueue.droppedTotal,
             status.packetQueue.size, status.packetQueue.highWater, status.packetQueue.droppedTotal);
    LOG_INFO(app, stat, "output encoded_sets={} stored_packets={} write_failures={} discarded_at_stop={} directory={}",
             status.encodedSetTotal, status.storedPacketTotal, status.writeFailureTotal, status.discardedAtStopTotal,
             status.sessionDirectory.string());
}

std::unique_ptr<StatusReporter> makeReporter(const app_config& config, CapturePipeline& pipeline,
                                             StatusBuilder& builder) {
    const std::optional<server_address> server = parseServerUrl(config.statusServerUrl);
    if (!server.has_value()) {
        LOG_INFO(app, cfg, "status report disabled reason=no_server_url");
        return nullptr;
    }
    http_status_sender_config senderConfig;
    senderConfig.server = *server;
    senderConfig.connectTimeout = config.statusConnectTimeout;
    senderConfig.readTimeout = config.statusReadTimeout;
    status_reporter_config reporterConfig;
    reporterConfig.period = config.statusPeriod;
    reporterConfig.retryDelay = config.statusRetryDelay;

    // runs on the reporter thread, the only reader of the period worst offset
    status_provider_t provider = [&pipeline, &builder]() {
        status_input input;
        input.pipeline = pipeline.get_status();
        input.periodWorstOffset = pipeline.takePeriodWorstOffset();
        input.state = collector_state::running;
        input.now = capture_clock_t::now();
        input.wallNow = std::chrono::system_clock::now();
        return toStatusJson(builder.build(input));
    };
    std::unique_ptr<StatusReporter> reporter = std::make_unique<StatusReporter>(
        reporterConfig, std::move(provider), std::make_unique<HttpStatusSender>(senderConfig));
    if (!reporter->initialize() || !reporter->start()) {
        LOG_WARN(app, life, "status report disabled reason=reporter_not_started");
        return nullptr;
    }
    return reporter;
}

}  // namespace

int main(int argc, char** argv) {
    const command_line arguments = parseCommandLine(argc, argv);
    if (arguments.showHelp) {
        printUsage();
        return EXIT_SUCCESS;
    }
    if (!arguments.valid) {
        printUsage();
        return EXIT_FAILURE;
    }

    Logger::initialize(log_level::info);
    const config_load_result loaded = loadAppConfig(arguments.configPath);
    if (!loaded.config.has_value()) {
        LOG_ERROR(config, cfg, "configuration refused reason={}", loaded.error);
        Logger::shutdown();
        return EXIT_FAILURE;
    }
    const app_config& config = *loaded.config;
    LOG_INFO(config, cfg,
             "loaded collector_id={} channels={} fps={} preset={} zerolatency={} segment_s={} cut_mode={} "
             "queue_frame_sets={} queue_packets={}",
             config.collectorId, config.channels.size(), config.fps, config.encoderPreset, config.encoderZeroLatency,
             config.segmentSeconds, toText(config.cutMode), config.queueFrameSets, config.queuePackets);

    std::string sourceError;
    std::vector<std::unique_ptr<IVideoSource>> sources = makeSources(config, sourceError);
    if (sources.empty()) {
        LOG_ERROR(app, cfg, "sources refused reason={}", sourceError);
        Logger::shutdown();
        return EXIT_FAILURE;
    }

    CapturePipeline pipeline(makePipelineConfig(config), std::move(sources), []() {
        return std::unique_ptr<IEncoder>(std::make_unique<X264Encoder>());
    });

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);
    if (!pipeline.start()) {
        Logger::shutdown();
        return EXIT_FAILURE;
    }

    // one status per period, built and sent on the thread of the reporter
    StatusBuilder statusBuilder(config.collectorId, config.fps, capture_clock_t::now());
    const std::unique_ptr<StatusReporter> reporter = makeReporter(config, pipeline, statusBuilder);

    // wait() blocks this thread until the stages have ended. the watcher turns a stop signal or
    // the end of the requested duration into a stop request, and logs the status meanwhile
    std::atomic<bool> finished{false};
    std::thread watcher([&pipeline, &finished, &arguments]() {
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point lastStatus = started;
        while (!finished.load()) {
            std::this_thread::sleep_for(WATCH_PERIOD);
            const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
            const bool durationOver =
                arguments.durationSeconds > 0 && now - started >= std::chrono::seconds(arguments.durationSeconds);
            if (g_stopSignalled.load() || durationOver) {
                pipeline.requestStop();
            }
            if (now - lastStatus >= STATUS_LOG_PERIOD) {
                lastStatus = now;
                logStatus(pipeline.get_status());
            }
        }
    });

    const pipeline_result result = pipeline.wait();
    finished.store(true);
    watcher.join();
    if (reporter != nullptr) {
        reporter->stop();
    }

    logStatus(pipeline.get_status());
    Logger::shutdown();
    return result.ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
