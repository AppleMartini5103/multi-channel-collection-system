#pragma once

#include <cstddef>

#include <optional>
#include <string>

// the port of an http:// address that names none
constexpr int DEFAULT_HTTP_PORT = 80;

struct server_address {
    std::string host;
    int port = DEFAULT_HTTP_PORT;
    bool tls = false;  // https:// or ssl://: the connection is encrypted and the peer is verified
};

/**
 * @brief reads "http://host[:port]" or "https://host[:port]" with an optional trailing slash.
 *        the port is 80
 * or 443 when absent
 * the text comes from a configuration file, so nothing else is accepted (P3): no other scheme, no
 * path, no user part, a port between 1 and 65535, a host of letters, digits, '.' and '-'
 * @return nothing when the text is not such an address
 */
std::optional<server_address> parseServerUrl(const std::string& url);

/**
 * @brief reads "tcp://host[:port]" or "ssl://host[:port]" the same way. the port is 1883 or 8883
 *        when absent
 */
std::optional<server_address> parseBrokerUrl(const std::string& url);

// longest MQTT topic accepted from a configuration. a bound chosen by the implementation
constexpr size_t MAX_MQTT_TOPIC_LENGTH = 128;

/**
 * @return true for a topic to publish to or subscribe to literally: 1 to 128 visible ASCII
 *         characters, no wildcard ('#', '+') and no space
 */
bool isValidMqttTopic(const std::string& topic);

// longest stream address accepted from a configuration. a bound chosen by the implementation
constexpr size_t MAX_STREAM_URL_LENGTH = 1024;

/**
 * @return true for the address of a network video stream: rtsp:// or http:// followed by
 *         something, no
 * blank and no control character, at most 1024 characters. https is not
 *         accepted: the FFmpeg build of this
 * project carries no TLS
 */
bool isValidStreamUrl(const std::string& url);
