#include "protocol/ControlCommand.h"

#include <cstdint>

#include <nlohmann/json.hpp>

#include "model/CaptureLimits.h"

namespace {

using json_t = nlohmann::ordered_json;

control_parse_result refuse(const std::string& reason) {
    control_parse_result result;
    result.error = reason;
    return result;
}

}  // namespace

control_parse_result parseControlCommand(const std::string& text) {
    control_command command;
    try {
        const json_t document = json_t::parse(text);
        if (!document.is_object()) {
            return refuse("the top level must be an object");
        }
        if (!document.contains("command") || !document.at("command").is_string()) {
            return refuse("command must be a string");
        }
        const std::string name = document.at("command").get<std::string>();
        if (name == "start") {
            command.type = control_command_type::start;
        } else if (name == "stop") {
            command.type = control_command_type::stop;
        } else if (name == "set_channels") {
            command.type = control_command_type::set_channels;
            if (!document.contains("count") || !document.at("count").is_number_unsigned()) {
                return refuse("count must be an unsigned integer");
            }
            const uint64_t count = document.at("count").get<uint64_t>();
            if (count < MIN_CHANNEL_COUNT || count > MAX_CHANNEL_COUNT) {
                return refuse("count must be 3 or 4");
            }
            command.channelCount = static_cast<size_t>(count);
        } else {
            return refuse("command must be start, stop or set_channels");
        }
    } catch (const nlohmann::json::exception& error) {
        return refuse(std::string("invalid command: ") + error.what());
    }

    control_parse_result result;
    result.command = command;
    return result;
}

std::string toControlJson(const control_command& command) {
    json_t document;
    switch (command.type) {
        case control_command_type::start:
            document["command"] = "start";
            break;
        case control_command_type::stop:
            document["command"] = "stop";
            break;
        case control_command_type::set_channels:
            document["command"] = "set_channels";
            document["count"] = command.channelCount;
            break;
    }
    return document.dump();
}
