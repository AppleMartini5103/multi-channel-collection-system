#include <string>

#include <catch2/catch_test_macros.hpp>

#include "network/ServerUrl.h"

TEST_CASE("ServerUrl reads a host with and without a port") {
    const std::optional<server_address> withPort = parseServerUrl("http://127.0.0.1:8080");
    REQUIRE(withPort.has_value());
    REQUIRE(withPort->host == "127.0.0.1");
    REQUIRE(withPort->port == 8080);

    const std::optional<server_address> withoutPort = parseServerUrl("http://status-server.local/");
    REQUIRE(withoutPort.has_value());
    REQUIRE(withoutPort->host == "status-server.local");
    REQUIRE(withoutPort->port == 80);
}

TEST_CASE("ServerUrl refuses anything that is not http://host[:port]") {
    REQUIRE_FALSE(parseServerUrl("").has_value());
    REQUIRE_FALSE(parseServerUrl("127.0.0.1:8080").has_value());
    REQUIRE_FALSE(parseServerUrl("ftp://127.0.0.1:8080").has_value());
    REQUIRE_FALSE(parseServerUrl("http://").has_value());
    REQUIRE_FALSE(parseServerUrl("http://:8080").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host/status").has_value());
    REQUIRE_FALSE(parseServerUrl("http://user@host").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host name").has_value());
    REQUIRE_FALSE(parseServerUrl("http://" + std::string(254, 'a')).has_value());
}

TEST_CASE("ServerUrl refuses a port outside 1 to 65535") {
    REQUIRE_FALSE(parseServerUrl("http://host:").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host:0").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host:65536").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host:999999").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host:80a").has_value());
    REQUIRE_FALSE(parseServerUrl("http://host:-1").has_value());
    REQUIRE(parseServerUrl("http://host:65535").has_value());
}

TEST_CASE("ServerUrl reads a broker address with the MQTT default port") {
    const std::optional<server_address> withPort = parseBrokerUrl("tcp://127.0.0.1:2883");
    REQUIRE(withPort.has_value());
    REQUIRE(withPort->port == 2883);
    const std::optional<server_address> withoutPort = parseBrokerUrl("tcp://broker.local");
    REQUIRE(withoutPort.has_value());
    REQUIRE(withoutPort->host == "broker.local");
    REQUIRE(withoutPort->port == 1883);
    REQUIRE_FALSE(parseBrokerUrl("http://127.0.0.1:1883").has_value());
    REQUIRE_FALSE(parseBrokerUrl("mqtt://127.0.0.1:1883").has_value());
    REQUIRE_FALSE(parseBrokerUrl("tcp://").has_value());
}

TEST_CASE("ServerUrl accepts only literal MQTT topics") {
    REQUIRE(isValidMqttTopic("video/status"));
    REQUIRE(isValidMqttTopic(std::string(128, 'a')));
    REQUIRE_FALSE(isValidMqttTopic(""));
    REQUIRE_FALSE(isValidMqttTopic(std::string(129, 'a')));
    REQUIRE_FALSE(isValidMqttTopic("video/#"));
    REQUIRE_FALSE(isValidMqttTopic("video/+/status"));
    REQUIRE_FALSE(isValidMqttTopic("video status"));
    REQUIRE_FALSE(isValidMqttTopic("video\nstatus"));
}

TEST_CASE("ServerUrl marks the encrypted forms and gives them their own default ports") {
    const std::optional<server_address> plain = parseServerUrl("http://server.local");
    REQUIRE(plain.has_value());
    REQUIRE_FALSE(plain->tls);

    const std::optional<server_address> https = parseServerUrl("https://server.local");
    REQUIRE(https.has_value());
    REQUIRE(https->tls);
    REQUIRE(https->host == "server.local");
    REQUIRE(https->port == 443);
    REQUIRE(parseServerUrl("https://127.0.0.1:8443/")->port == 8443);

    const std::optional<server_address> ssl = parseBrokerUrl("ssl://broker.local");
    REQUIRE(ssl.has_value());
    REQUIRE(ssl->tls);
    REQUIRE(ssl->port == 8883);
    REQUIRE_FALSE(parseBrokerUrl("tcp://broker.local")->tls);
    // each kind of address keeps to its own schemes
    REQUIRE_FALSE(parseBrokerUrl("https://broker.local").has_value());
    REQUIRE_FALSE(parseServerUrl("ssl://server.local").has_value());
}
