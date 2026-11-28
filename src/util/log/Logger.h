#pragma once

#include <exception>
#include <string>

#include <spdlog/fmt/fmt.h>

enum class log_level {
    debug,
    info,
    warn,
    error
};

enum class log_tag {
    app,
    config,
    bus,
    loop,
    capture,
    sync,
    encode,
    store,
    sensor,
    http,
    mqtt,
    server,
    test
};

enum class log_category {
    life,
    cfg,
    net,
    tx,
    rx,
    cmd,
    stat,
    hw,
    prot,
    sys,
    test
};

/**
 * @brief single log sink shared by every layer
 *
 * line format: [level][time.ms][thread] [tag][CATEGORY] content
 * thread-safe. a call before initialize() falls back to a console logger at info level
 */
class Logger {
public:
    Logger() = delete;

    /**
     * @brief create the console logger
     * @param minimumLevel records below this level are discarded
     */
    static void initialize(log_level minimumLevel);

    static void shutdown();

    static bool isEnabled(log_level level);

    static void write(log_level level, log_tag tag, log_category category, const std::string& message);
};

template <typename... Args>
void logWrite(log_level level, log_tag tag, log_category category, const char* format, const Args&... args) {
    if (!Logger::isEnabled(level)) {
        return;
    }
    try {
        Logger::write(level, tag, category, fmt::format(fmt::runtime(format), args...));
    } catch (const std::exception&) {
        // a bad format string must not take the caller down. keep the raw text so the event is not lost
        Logger::write(level, tag, category, format);
    }
}

#define LOG_DEBUG(tag, category, ...) logWrite(log_level::debug, log_tag::tag, log_category::category, __VA_ARGS__)
#define LOG_INFO(tag, category, ...) logWrite(log_level::info, log_tag::tag, log_category::category, __VA_ARGS__)
#define LOG_WARN(tag, category, ...) logWrite(log_level::warn, log_tag::tag, log_category::category, __VA_ARGS__)
#define LOG_ERROR(tag, category, ...) logWrite(log_level::error, log_tag::tag, log_category::category, __VA_ARGS__)
