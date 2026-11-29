#pragma once

#include <optional>
#include <string>

#include "model/CollectorStatus.h"

struct status_parse_result {
    std::optional<collector_status> status;
    std::string error;  // why the text was refused; empty on success
};

/**
 * @brief writes the status as the JSON document of assignment 3.4
 *
 * fps is rounded to one decimal, the offset and the sensor values to two (user decision 2026-11-29)
 * @param receivedAt when not empty it is added as "received_at": the server adds it to what it hands out
 */
std::string toStatusJson(const collector_status& status, const std::string& receivedAt = std::string());

/**
 * @brief reads a status document that came from outside
 *
 * every field is checked before it is accepted (P3): type, range, and the number of channels
 */
status_parse_result parseStatusJson(const std::string& text);

const char* toText(collector_state state);
