#pragma once

#include <cstddef>

#include <optional>
#include <string>

struct server_address {
    std::string host;
    int port = 80;
};

/**
 * @brief reads "http://host[:port]" with an optional trailing slash. the port is 80 when absent
 *
 * the text comes from a configuration file, so nothing else is accepted (P3): no other scheme,
 * no path, no user part, a port between 1 and 65535, a host of letters, digits, '.' and '-'
 * @return nothing when the text is not such an address
 */
std::optional<server_address> parseServerUrl(const std::string& url);

/**
 * @brief reads "tcp://host[:port]" the same way. the port is 1883 when absent
 */
std::optional<server_address> parseBrokerUrl(const std::string& url);

// longest MQTT topic accepted from a configuration. a bound chosen by the implementation
constexpr size_t MAX_MQTT_TOPIC_LENGTH = 128;

/**
 * @return true for a topic to publish to or subscribe to literally: 1 to 128 visible ASCII
 *         characters, no wildcard ('#', '+') and no space
 */
bool isValidMqttTopic(const std::string& topic);
