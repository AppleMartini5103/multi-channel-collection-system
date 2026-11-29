#include <catch2/catch_test_macros.hpp>

#include "protocol/ControlCommand.h"

TEST_CASE("ControlCommand reads start, stop and set_channels") {
    const control_parse_result start = parseControlCommand(R"({"command":"start"})");
    REQUIRE(start.command.has_value());
    REQUIRE(start.command->type == control_command_type::start);

    const control_parse_result stop = parseControlCommand(R"({"command":"stop"})");
    REQUIRE(stop.command.has_value());
    REQUIRE(stop.command->type == control_command_type::stop);

    const control_parse_result channels = parseControlCommand(R"({"command":"set_channels","count":3})");
    REQUIRE(channels.command.has_value());
    REQUIRE(channels.command->type == control_command_type::set_channels);
    REQUIRE(channels.command->channelCount == 3);
}

TEST_CASE("ControlCommand refuses an unknown command and says why") {
    const control_parse_result result = parseControlCommand(R"({"command":"reboot"})");
    REQUIRE_FALSE(result.command.has_value());
    REQUIRE_FALSE(result.error.empty());
    REQUIRE_FALSE(parseControlCommand("").command.has_value());
    REQUIRE_FALSE(parseControlCommand("start").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"(["start"])").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":1})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"cmd":"start"})").command.has_value());
}

TEST_CASE("ControlCommand refuses a channel count outside 3 to 4") {
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels"})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels","count":2})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels","count":5})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels","count":-3})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels","count":"3"})").command.has_value());
    REQUIRE_FALSE(parseControlCommand(R"({"command":"set_channels","count":3.5})").command.has_value());
    REQUIRE(parseControlCommand(R"({"command":"set_channels","count":4})").command.has_value());
}

TEST_CASE("ControlCommand writes the form it reads") {
    REQUIRE(toControlJson(control_command{control_command_type::start, 0}) == R"({"command":"start"})");
    REQUIRE(toControlJson(control_command{control_command_type::stop, 0}) == R"({"command":"stop"})");
    REQUIRE(toControlJson(control_command{control_command_type::set_channels, 3}) ==
            R"({"command":"set_channels","count":3})");
}
