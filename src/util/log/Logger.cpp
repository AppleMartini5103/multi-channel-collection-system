#include "util/log/Logger.h"

#include <cstddef>
#include <cstdio>

#include <exception>
#include <memory>
#include <mutex>
#include <system_error>
#include <vector>

#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

namespace {

constexpr const char* LOGGER_NAME = "collector";
// [level][time.ms][thread] then the tagged content
constexpr const char* LOG_PATTERN = "[%L][%H:%M:%S.%e][%t] %v";
// a file outlives the day it was written on: its lines carry the date
constexpr const char* FILE_LOG_PATTERN = "[%L][%Y-%m-%d %H:%M:%S.%e][%t] %v";
// rotation by size (user decision 2026-11-30)
constexpr size_t LOG_FILE_MAX_BYTES = static_cast<size_t>(5) * 1024 * 1024;
constexpr size_t LOG_FILE_COUNT = 3;

struct logger_slot {
    std::mutex mutex;
    std::shared_ptr<spdlog::logger> logger;
};

logger_slot& get_slot() {
    static logger_slot slot;
    return slot;
}

spdlog::level::level_enum toSpdlogLevel(log_level level) {
    switch (level) {
        case log_level::debug:
            return spdlog::level::debug;
        case log_level::info:
            return spdlog::level::info;
        case log_level::warn:
            return spdlog::level::warn;
        case log_level::error:
            return spdlog::level::err;
        default:
            return spdlog::level::info;
    }
}

const char* toTagName(log_tag tag) {
    switch (tag) {
        case log_tag::app:
            return "app";
        case log_tag::config:
            return "config";
        case log_tag::bus:
            return "bus";
        case log_tag::loop:
            return "loop";
        case log_tag::capture:
            return "capture";
        case log_tag::sync:
            return "sync";
        case log_tag::encode:
            return "encode";
        case log_tag::store:
            return "store";
        case log_tag::sensor:
            return "sensor";
        case log_tag::status:
            return "status";
        case log_tag::mqtt:
            return "mqtt";
        case log_tag::server:
            return "server";
        case log_tag::test:
            return "test";
        default:
            return "unknown";
    }
}

const char* toCategoryName(log_category category) {
    switch (category) {
        case log_category::life:
            return "LIFE";
        case log_category::cfg:
            return "CFG";
        case log_category::net:
            return "NET";
        case log_category::tx:
            return "TX";
        case log_category::rx:
            return "RX";
        case log_category::cmd:
            return "CMD";
        case log_category::stat:
            return "STAT";
        case log_category::hw:
            return "HW";
        case log_category::prot:
            return "PROT";
        case log_category::sys:
            return "SYS";
        case log_category::test:
            return "TEST";
        default:
            return "UNKN";
    }
}

std::shared_ptr<spdlog::logger> makeLogger(log_level minimumLevel, const std::filesystem::path& logFile,
                                           std::string& fileProblem) {
    auto console = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    console->set_pattern(LOG_PATTERN);
    std::vector<spdlog::sink_ptr> sinks{console};
    if (!logFile.empty()) {
        try {
            std::error_code ignored;
            if (logFile.has_parent_path()) {
                std::filesystem::create_directories(logFile.parent_path(), ignored);
            }
            auto file = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(logFile.string(), LOG_FILE_MAX_BYTES,
                                                                               LOG_FILE_COUNT);
            file->set_pattern(FILE_LOG_PATTERN);
            sinks.push_back(file);
        } catch (const std::exception& error) {
            // no file: the console still gets every record, and the caller is told why
            fileProblem = error.what();
        }
    }
    auto logger = std::make_shared<spdlog::logger>(LOGGER_NAME, sinks.begin(), sinks.end());
    logger->set_level(toSpdlogLevel(minimumLevel));
    // a few lines a minute: every record is flushed, so a crash loses nothing that was logged
    logger->flush_on(spdlog::level::debug);
    return logger;
}

std::shared_ptr<spdlog::logger> acquireLogger() {
    logger_slot& slot = get_slot();
    const std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.logger) {
        std::string ignored;
        slot.logger = makeLogger(log_level::info, std::filesystem::path(), ignored);
    }
    return slot.logger;
}

}  // namespace

void Logger::initialize(log_level minimumLevel, const std::filesystem::path& logFile) {
    std::string fileProblem;
    {
        logger_slot& slot = get_slot();
        const std::lock_guard<std::mutex> lock(slot.mutex);
        slot.logger = makeLogger(minimumLevel, logFile, fileProblem);
    }
    if (!fileProblem.empty()) {
        write(log_level::warn, log_tag::app, log_category::sys,
              "log file not used reason=" + fileProblem + " effect=console_only");
    }
}

void Logger::shutdown() {
    logger_slot& slot = get_slot();
    std::shared_ptr<spdlog::logger> logger;
    {
        const std::lock_guard<std::mutex> lock(slot.mutex);
        logger.swap(slot.logger);
    }
    if (logger) {
        logger->flush();
    }
}

bool Logger::isEnabled(log_level level) {
    return acquireLogger()->should_log(toSpdlogLevel(level));
}

void Logger::write(log_level level, log_tag tag, log_category category, const std::string& message) {
    acquireLogger()->log(toSpdlogLevel(level), "[{:<7}][{:<4}] {}", toTagName(tag), toCategoryName(category), message);
}

void reportDestructorFailure(const char* owner) noexcept {
    std::fputs("[E] release failed in the destructor of ", stderr);
    std::fputs(owner != nullptr ? owner : "unknown", stderr);
    std::fputs("\n", stderr);
}
