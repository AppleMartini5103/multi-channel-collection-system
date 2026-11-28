#include "util/log/Logger.h"

#include <memory>
#include <mutex>

#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

namespace {

constexpr const char* LOGGER_NAME = "collector";
// [level][time.ms][thread] then the tagged content
constexpr const char* LOG_PATTERN = "[%L][%H:%M:%S.%e][%t] %v";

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
        case log_tag::http:
            return "http";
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

std::shared_ptr<spdlog::logger> makeLogger(log_level minimumLevel) {
    auto sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    auto logger = std::make_shared<spdlog::logger>(LOGGER_NAME, sink);
    logger->set_pattern(LOG_PATTERN);
    logger->set_level(toSpdlogLevel(minimumLevel));
    logger->flush_on(spdlog::level::warn);
    return logger;
}

std::shared_ptr<spdlog::logger> acquireLogger() {
    logger_slot& slot = get_slot();
    const std::lock_guard<std::mutex> lock(slot.mutex);
    if (!slot.logger) {
        slot.logger = makeLogger(log_level::info);
    }
    return slot.logger;
}

}  // namespace

void Logger::initialize(log_level minimumLevel) {
    logger_slot& slot = get_slot();
    const std::lock_guard<std::mutex> lock(slot.mutex);
    slot.logger = makeLogger(minimumLevel);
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
