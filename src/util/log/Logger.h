#pragma once

#include <exception>
#include <filesystem>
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
    status,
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
 * line format on the console: [level][time.ms][thread] [tag][CATEGORY] content
 * the file carries the date too:
 * [level][date time.ms][thread] [tag][CATEGORY] content
 * thread-safe. a call before initialize() falls back to a
 * console logger at info level
 */
class Logger {
public:
    Logger() = delete;

    /**
     * @brief create the logger: the console, and a file when one is named
     *
     * the file is rotated by
     * size: 5 MiB per file, 3 files (user decision 2026-11-30), so the
     * log never takes more than 15 MiB of the
     * disk. when the file cannot be opened the logger
     * goes on with the console alone and says so
     * @param
     * minimumLevel records below this level are discarded
     * @param logFile file to write to as well. empty:
     * console only
     */
    static void initialize(log_level minimumLevel, const std::filesystem::path& logFile = std::filesystem::path());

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

/**
 * @brief says on stderr that releasing a resource failed in a destructor
 *
 * a destructor must not let an exception out, and the logger itself may throw while it formats.
 * this writes a fixed text with the C library and cannot fail the caller
 */
void reportDestructorFailure(const char* owner) noexcept;
