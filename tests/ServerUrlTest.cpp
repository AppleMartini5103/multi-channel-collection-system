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
    REQUIRE_FALSE(parseServerUrl("https://127.0.0.1:8080").has_value());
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
