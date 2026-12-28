#include <csignal>
#include <cstdio>
#include <cstdint>
#include <cstdlib>

#include <atomic>
#include <chrono>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/CollectorController.h"
#include "app/ControlDispatcher.h"
#include "app/ControlFlow.h"
#include "component/StatusBuilder.h"
#include "config/AppConfig.h"
#include "network/CurlStatusSender.h"
#include "network/HttpStatusSender.h"
#include "network/MqttClient.h"
#include "network/MqttStatusSender.h"
#include "util/ServerUrl.h"
#include "network/StatusReporter.h"
#include "pipeline/StageQueue.h"
#include "protocol/ControlCommand.h"
#include "protocol/StatusJson.h"
#include "util/log/Logger.h"

namespace {

constexpr std::chrono::milliseconds WATCH_PERIOD(100);
// next to where the program is started. rotated by size inside the logger (user decision 2026-11-30)
constexpr const char* COLLECTOR_LOG_FILE = "logs/collector.log";
constexpr std::chrono::seconds STATUS_LOG_PERIOD(20);  // user decision 2026-11-28
// how long a publish waits for the acknowledgement of the broker. same as the HTTP response
// limit (user decision 2026-11-28); applying it to MQTT is an assumption of the implementation
constexpr std::chrono::milliseconds MQTT_PUBLISH_TIMEOUT(3000);
// commands waiting for the main thread: 10 (user decision 2026-11-29). commands come
// from a person or a server, a few a minute at most. the oldest is dropped when it is full
constexpr size_t COMMAND_QUEUE_CAPACITY = 10;

// set by the signal handler, read by the main thread. a function-local static instead of a
// global: main() touches it once before the handlers are installed, so it exists by then
std::atomic<bool>& stopSignal() {
    static std::atomic<bool> signalled{false};
    return signalled;
}

void onStopSignal(int) {
    stopSignal().store(true);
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
                 "  --duration  end the program after this many seconds. without it the collector runs\n"
                 "              until Ctrl+C or until a video source ends\n";
}

void logStatus(const pipeline_status& status) {
    for (const channel_status& channel : status.channels) {
        LOG_INFO(app, stat,
                 "channel id={} fps={:.2f} captured={} queue_length={} skipped_ticks={} worst_read_us={} "
                 "worst_lateness_us={} storing={} write_failures={} picture_age_us={} worst_picture_age_us={}",
                 channel.id, channel.fps, channel.capturedTotal, channel.queueLength, channel.skippedTickTotal,
                 std::chrono::duration_cast<std::chrono::microseconds>(channel.worstRead).count(),
                 std::chrono::duration_cast<std::chrono::microseconds>(channel.worstLateness).count(), channel.storing,
                 channel.writeFailureTotal,
                 std::chrono::duration_cast<std::chrono::microseconds>(channel.lastPictureAge).count(),
                 std::chrono::duration_cast<std::chrono::microseconds>(channel.worstPictureAge).count());
    }
    LOG_INFO(app, stat, "sync verified={} locked={} rejected={} last_offset_us={} worst_offset_us={} last_locked={}",
             status.sync.verifiedTotal, status.sync.lockedTotal, status.sync.rejectedTotal,
             std::chrono::duration_cast<std::chrono::microseconds>(status.sync.lastOffset).count(),
             std::chrono::duration_cast<std::chrono::microseconds>(status.sync.worstOffset).count(),
             status.sync.lastLocked);
    LOG_INFO(app, stat,
             "queues frame_size={} frame_high={} frame_dropped={} packet_size={} packet_high={} packet_dropped={} "
             "backend={}",
             status.frameQueue.size, status.frameQueue.highWater, status.frameQueue.droppedTotal,
             status.packetQueue.size, status.packetQueue.highWater, status.packetQueue.droppedTotal,
             toText(status.queueBackend));
    LOG_INFO(app, stat, "trigger delayed_ticks={} unwaited_ticks={}", status.delayedTickTotal,
             status.unwaitedTickTotal);
    LOG_INFO(app, stat, "output encoded_sets={} stored_packets={} write_failures={} discarded_at_stop={} directory={}",
             status.encodedSetTotal, status.storedPacketTotal, status.writeFailureTotal, status.discardedAtStopTotal,
             status.sessionDirectory.string());
}

// the connection to the broker, when one is configured. commands it receives are checked on
// the thread of the MQTT library and handed to the main thread through the bounded queue
std::shared_ptr<MqttClient> makeMqttClient(const app_config& config, StageQueue<control_command>& commands) {
    const std::optional<server_address> broker = parseBrokerUrl(config.mqttBrokerUrl);
    if (!broker.has_value()) {
        LOG_INFO(app, cfg, "mqtt disabled reason=no_broker_url");
        return nullptr;
    }
    mqtt_client_config clientConfig;
    clientConfig.broker = *broker;
    clientConfig.clientId = config.mqttClientId;
    clientConfig.caFile = config.tlsCaFile.string();
    std::shared_ptr<MqttClient> client = std::make_shared<MqttClient>(clientConfig);
    client->subscribe(config.mqttControlTopic, [&commands](const std::string& payload) {
        const control_parse_result parsed = parseControlCommand(payload);
        if (!parsed.command.has_value()) {
            LOG_WARN(mqtt, cmd, "command refused reason={} bytes={}", parsed.error, payload.size());
            return;
        }
        const stage_push_outcome<control_command> outcome = commands.push(*parsed.command);
        if (outcome.result != push_result::accepted) {
            LOG_WARN(mqtt, cmd, "command queue full policy=drop_oldest capacity={}", COMMAND_QUEUE_CAPACITY);
        }
    });
    if (!client->start()) {
        LOG_WARN(app, life, "mqtt disabled reason=client_not_started");
        return nullptr;
    }
    return client;
}

std::unique_ptr<StatusReporter> makeReporter(const app_config& config, CollectorController& controller,
                                             StatusBuilder& builder, const std::shared_ptr<MqttClient>& mqtt) {
    std::vector<std::unique_ptr<IStatusSender>> senders;
    const std::optional<server_address> server = parseServerUrl(config.statusServerUrl);
    if (server.has_value()) {
        http_status_sender_config senderConfig;
        senderConfig.server = *server;
        senderConfig.connectTimeout = config.statusConnectTimeout;
        senderConfig.readTimeout = config.statusReadTimeout;
        senderConfig.caFile = config.tlsCaFile.string();
        // two implementations of one interface; the settings name the one to use
        if (config.statusHttpClient == http_client_kind::curl) {
            senders.push_back(std::make_unique<CurlStatusSender>(senderConfig));
        } else {
            senders.push_back(std::make_unique<HttpStatusSender>(senderConfig));
        }
        LOG_INFO(status, cfg, "http client sender={}", senders.back()->get_name());
    }
    if (mqtt != nullptr) {
        senders.push_back(std::make_unique<MqttStatusSender>(mqtt, config.mqttStatusTopic, MQTT_PUBLISH_TIMEOUT));
    }
    if (senders.empty()) {
        LOG_INFO(app, cfg, "status report disabled reason=no_server_url_and_no_broker_url");
        return nullptr;
    }
    status_reporter_config reporterConfig;
    reporterConfig.period = config.statusPeriod;
    reporterConfig.retryDelay = config.statusRetryDelay;

    // runs on the reporter thread, the only reader of the period worst offset
    status_provider_t provider = [&controller, &builder]() {
        return toStatusJson(builder.build(controller.makeStatusInput()));
    };
    std::unique_ptr<StatusReporter> reporter =
        std::make_unique<StatusReporter>(reporterConfig, std::move(provider), std::move(senders));
    if (!reporter->initialize() || !reporter->start()) {
        LOG_WARN(app, life, "status report disabled reason=reporter_not_started");
        return nullptr;
    }
    return reporter;
}

// a command of the broker as an action of the control path. the dispatcher carries it out on the
// main thread; a stop blocks until the queued data is saved
control_action toAction(const control_command& command) {
    control_action action;
    switch (command.type) {
        case control_command_type::start:
            action.type = control_action_type::start;
            break;
        case control_command_type::stop:
            action.type = control_action_type::stop;
            break;
        case control_command_type::set_channels:
            action.type = control_action_type::set_channels;
            action.channelCount = command.channelCount;
            break;
    }
    return action;
}

control_action makeAction(control_action_type type) {
    control_action action;
    action.type = type;
    return action;
}

// the program itself. main() only keeps an exception from leaving the process without a word
int run(int argc, char** argv) {
    stopSignal().store(false);
    const command_line arguments = parseCommandLine(argc, argv);
    if (arguments.showHelp) {
        printUsage();
        return EXIT_SUCCESS;
    }
    if (!arguments.valid) {
        printUsage();
        return EXIT_FAILURE;
    }

    Logger::initialize(log_level::info, COLLECTOR_LOG_FILE);
    const config_load_result loaded = loadAppConfig(arguments.configPath);
    if (!loaded.config.has_value()) {
        LOG_ERROR(config, cfg, "configuration refused reason={}", loaded.error);
        Logger::shutdown();
        return EXIT_FAILURE;
    }
    const app_config& config = *loaded.config;
    LOG_INFO(config, cfg,
             "loaded collector_id={} channels={} fps={} preset={} zerolatency={} segment_s={} cut_mode={} "
             "queue_frame_sets={} queue_packets={} queue_backend={} tick_wait={} rejected_set={} "
             "disk_usage_stop_percent={}",
             config.collectorId, config.channels.size(), config.fps, config.encoderPreset, config.encoderZeroLatency,
             config.segmentSeconds, toText(config.cutMode), config.queueFrameSets, config.queuePackets,
             config.queueBackend == queue_backend::lock_free ? "lock_free" : "mutex",
             config.tickWait == tick_wait::sleep ? "sleep" : "spin",
             config.rejectedSet == rejected_set::store ? "store" : "drop", config.diskUsageStopPercent);

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);

    // the collector starts collecting at once; start and stop commands act from then on
    // (user decision 2026-11-29)
    CollectorController controller(config);
    // every change of the control path goes through the dispatcher: the start of the program, the
    // commands of the broker, the end of the pipeline and the end of the program (user decision 2026-12-06)
    ControlDispatcher dispatcher(controller, controller.get_channel_count(), config.channels.size());
    dispatcher.dispatch(makeAction(control_action_type::start));
    if (!dispatcher.get_state().running) {
        Logger::shutdown();
        return EXIT_FAILURE;
    }

    StageQueue<control_command> commands(COMMAND_QUEUE_CAPACITY, overflow_policy::drop_oldest);
    const std::shared_ptr<MqttClient> mqtt = makeMqttClient(config, commands);
    // one status per period, built and sent on the thread of the reporter
    StatusBuilder statusBuilder(config.collectorId, config.fps, capture_clock_t::now());
    const std::unique_ptr<StatusReporter> reporter = makeReporter(config, controller, statusBuilder, mqtt);

    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point lastStatus = started;
    pipeline_result result;
    result.ok = true;
    for (;;) {
        std::this_thread::sleep_for(WATCH_PERIOD);
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const bool durationOver =
            arguments.durationSeconds > 0 && now - started >= std::chrono::seconds(arguments.durationSeconds);
        if (stopSignal().load() || durationOver) {
            dispatcher.dispatch(makeAction(control_action_type::shutdown));
            result = dispatcher.get_last_result();
            break;
        }
        // a source ended or a stage failed: nothing asked for it, so the program ends with the result
        if (controller.hasEnded()) {
            dispatcher.dispatch(makeAction(control_action_type::pipeline_ended));
            result = dispatcher.get_last_result();
            break;
        }
        // the source of a channel that was let in did not open: the control state gets the count back
        if (controller.takeChannelChangeFailure()) {
            control_action failed = makeAction(control_action_type::channel_change_failed);
            failed.channelCount = controller.get_channel_count();
            dispatcher.dispatch(failed);
        }
        for (std::optional<control_command> command = commands.tryPop(); command.has_value();
             command = commands.tryPop()) {
            dispatcher.dispatch(toAction(*command));
        }
        if (now - lastStatus >= STATUS_LOG_PERIOD) {
            lastStatus = now;
            logStatus(controller.get_pipeline_status());
        }
    }

    if (reporter != nullptr) {
        reporter->stop();
    }
    if (mqtt != nullptr) {
        mqtt->stop();
    }
    logStatus(controller.get_pipeline_status());
    Logger::shutdown();
    return result.ok ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& error) {
        std::fputs("[E] unhandled exception: ", stderr);
        std::fputs(error.what(), stderr);
        std::fputs("\n", stderr);
    } catch (...) {
        std::fputs("[E] unhandled exception of unknown type\n", stderr);
    }
    return EXIT_FAILURE;
}
