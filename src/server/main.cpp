#include <csignal>
#include <cstdlib>

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>

#include "server/StatusServer.h"
#include "util/log/Logger.h"

namespace {

constexpr std::chrono::milliseconds WATCH_PERIOD(100);
constexpr long MAX_PORT = 65535;

// set by the signal handler, read by the main thread
std::atomic<bool> g_stopSignalled{false};

void onStopSignal(int) {
    g_stopSignalled.store(true);
}

struct command_line {
    status_server_config server;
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

    Logger::initialize(log_level::info);
    // no publisher yet: POST /control answers 503 until the MQTT publisher is assembled here
    StatusServer server(arguments.server, nullptr);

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
    Logger::shutdown();
    return EXIT_SUCCESS;
}
