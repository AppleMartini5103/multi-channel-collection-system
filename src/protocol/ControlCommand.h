#pragma once

#include <cstddef>
#include <optional>
#include <string>

enum class control_command_type {
    start,
    stop,
    set_channels
};

// a command for the collector (assignment 3.5, 3.6; set_channels: user decision 2026-11-28)
struct control_command {
    control_command_type type = control_command_type::stop;
    size_t channelCount = 0;  // set_channels only
};

struct control_parse_result {
    std::optional<control_command> command;
    std::string error;  // why the text was refused; empty on success
};

/**
 * @brief reads a command that came from outside
 *
 * accepts {"command":"start"}, {"command":"stop"} and {"command":"set_channels","count":N} with
 * N inside the allowed channel count. anything else is refused with a reason (P3, P4)
 */
control_parse_result parseControlCommand(const std::string& text);

std::string toControlJson(const control_command& command);
