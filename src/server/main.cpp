#include <csignal>
#include <cstdlib>

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "network/MqttClient.h"
#include "network/ServerUrl.h"
#include "server/MqttControlPublisher.h"
#include "server/StatusServer.h"
#include "util/log/Logger.h"

namespace {

constexpr std::chrono::milliseconds WATCH_PERIOD(100);
// next to where the program is started. rotated by size inside the logger (user decision 2026-11-30).
// in the container the folder cannot be created and the log goes to the console alone
constexpr const char* SERVER_LOG_FILE = "logs/status_server.log";
constexpr long MAX_PORT = 65535;
constexpr const char* SERVER_CLIENT_ID = "status_server";
constexpr const char* DEFAULT_CONTROL_TOPIC = "video/control";  // assignment 3.5
// how long POST /control waits for the acknowledgement of the broker. same as the response limit
// of the collector (user decision 2026-11-28); applying it here is an assumption of the implementation
constexpr std::chrono::milliseconds PUBLISH_TIMEOUT(3000);

// set by the signal handler, read by the main thread
std::atomic<bool> g_stopSignalled{false};

void onStopSignal(int) {
    g_stopSignalled.store(true);
}

struct command_line {
    status_server_config server;
    std::optional<server_address> broker;  // absent: POST /control answers 503
    std::string controlTopic = DEFAULT_CONTROL_TOPIC;
    bool showHelp = false;
    bool valid = true;
};

command_line parseCommandLine(int argc, char** argv) {
    command_line parsed;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            parsed.showHelp = true;
        } else if (argument == "--port" && index + 1 < argc) {
            char* end = nullptr;
            const long value = std::strtol(argv[++index], &end, 10);
            if (end == nullptr || *end != '\0' || value < 1 || value > MAX_PORT) {
                parsed.valid = false;
            } else {
                parsed.server.port = static_cast<int>(value);
            }
        } else if (argument == "--mqtt-broker" && index + 1 < argc) {
            parsed.broker = parseBrokerUrl(argv[++index]);
            if (!parsed.broker.has_value()) {
                parsed.valid = false;
            }
        } else if (argument == "--control-topic" && index + 1 < argc) {
            parsed.controlTopic = argv[++index];
            if (!isValidMqttTopic(parsed.controlTopic)) {
                parsed.valid = false;
            }
        } else {
            parsed.valid = false;
        }
    }
    return parsed;
}

void printUsage() {
    std::cout << "usage: status_server [--port <port>]\n"
                 "  --port  port to listen on, 1 to 65535. 8080 without it\n";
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

    Logger::initialize(log_level::info, SERVER_LOG_FILE);
    std::shared_ptr<MqttClient> mqtt;
    std::shared_ptr<IControlPublisher> publisher;
    if (arguments.broker.has_value()) {
        mqtt_client_config clientConfig;
        clientConfig.broker = *arguments.broker;
        clientConfig.clientId = SERVER_CLIENT_ID;
        mqtt = std::make_shared<MqttClient>(clientConfig);
        if (mqtt->start()) {
            publisher = std::make_shared<MqttControlPublisher>(mqtt, arguments.controlTopic, PUBLISH_TIMEOUT);
        }
    } else {
        LOG_WARN(server, cfg, "mqtt disabled reason=no_broker_argument effect=control_answers_503");
    }
    StatusServer server(arguments.server, publisher);

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);
    if (!server.start()) {
        Logger::shutdown();
        return EXIT_FAILURE;
    }
    while (!g_stopSignalled.load()) {
        std::this_thread::sleep_for(WATCH_PERIOD);
    }
    server.stop();
    if (mqtt != nullptr) {
        mqtt->stop();
    }
    Logger::shutdown();
    return EXIT_SUCCESS;
}
