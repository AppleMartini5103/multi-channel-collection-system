#include <csignal>
#include <cstdio>
#include <cstdlib>

#include <atomic>
#include <chrono>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "network/MqttClient.h"
#include "network/ServerUrl.h"
#include "server/MqttControlPublisher.h"
#include "server/SqliteStatusHistory.h"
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
// rows the history keeps before the oldest go (P5). chosen by the implementation: at one status
// every 20 s it is 23 days. the size of the file at this bound is in docs/experiments, section 14
constexpr size_t MAX_HISTORY_ROWS = 100000;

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
    status_server_config server;
    std::optional<server_address> broker;  // absent: POST /control answers 503
    std::string controlTopic = DEFAULT_CONTROL_TOPIC;
    std::string brokerCaFile;  // CA the broker is verified against, for an ssl:// broker
    std::string historyFile;   // database of the status history. empty: no history (user decision 2026-12-06)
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
        } else if (argument == "--tls-cert" && index + 1 < argc) {
            parsed.server.tlsCertFile = argv[++index];
        } else if (argument == "--tls-key" && index + 1 < argc) {
            parsed.server.tlsKeyFile = argv[++index];
        } else if (argument == "--tls-ca" && index + 1 < argc) {
            parsed.brokerCaFile = argv[++index];
        } else if (argument == "--db" && index + 1 < argc) {
            parsed.historyFile = argv[++index];
            if (parsed.historyFile.empty()) {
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
    // a certificate without its key, or the other way round, is a mistake, not a choice
    if (parsed.server.tlsCertFile.empty() != parsed.server.tlsKeyFile.empty()) {
        parsed.valid = false;
    }
    if (parsed.broker.has_value() && parsed.broker->tls && parsed.brokerCaFile.empty()) {
        parsed.valid = false;
    }
    return parsed;
}

void printUsage() {
    std::cout << "usage: status_server [--port <port>] [--mqtt-broker <url>] [--control-topic <topic>]\n"
                 "                     [--tls-cert <file> --tls-key <file>] [--tls-ca <file>]\n"
                 "                     [--db <file>]\n"
                 "  --port           port to listen on, 1 to 65535. 8080 without it\n"
                 "  --mqtt-broker    broker that POST /control publishes to, tcp://host[:port] or\n"
                 "                   ssl://host[:port]. without it POST /control answers 503\n"
                 "  --control-topic  topic of the commands. video/control without it\n"
                 "  --tls-cert       certificate in PEM form. with --tls-key the server speaks HTTPS\n"
                 "  --tls-key        private key of the certificate, PEM\n"
                 "  --tls-ca         CA the broker is verified against, required for an ssl:// broker\n"
                 "  --db             SQLite file that keeps every status for GET /status/history. without\n"
                 "                   it only the latest status is kept, in memory\n";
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

    Logger::initialize(log_level::info, SERVER_LOG_FILE);
    std::shared_ptr<MqttClient> mqtt;
    std::shared_ptr<IControlPublisher> publisher;
    if (arguments.broker.has_value()) {
        mqtt_client_config clientConfig;
        clientConfig.broker = *arguments.broker;
        clientConfig.clientId = SERVER_CLIENT_ID;
        clientConfig.caFile = arguments.brokerCaFile;
        mqtt = std::make_shared<MqttClient>(clientConfig);
        if (mqtt->start()) {
            publisher = std::make_shared<MqttControlPublisher>(mqtt, arguments.controlTopic, PUBLISH_TIMEOUT);
        }
    } else {
        LOG_WARN(server, cfg, "mqtt disabled reason=no_broker_argument effect=control_answers_503");
    }
    std::shared_ptr<IStatusHistory> history;
    if (!arguments.historyFile.empty()) {
        history = SqliteStatusHistory::open(arguments.historyFile, MAX_HISTORY_ROWS);
        if (history == nullptr) {
            // asked for and not there: starting without it would lose statuses without a word
            if (mqtt != nullptr) {
                mqtt->stop();
            }
            Logger::shutdown();
            return EXIT_FAILURE;
        }
    }
    StatusServer server(arguments.server, publisher, history);

    std::signal(SIGINT, onStopSignal);
    std::signal(SIGTERM, onStopSignal);
    if (!server.start()) {
        Logger::shutdown();
        return EXIT_FAILURE;
    }
    while (!stopSignal().load()) {
        std::this_thread::sleep_for(WATCH_PERIOD);
    }
    server.stop();
    if (mqtt != nullptr) {
        mqtt->stop();
    }
    Logger::shutdown();
    return EXIT_SUCCESS;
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
