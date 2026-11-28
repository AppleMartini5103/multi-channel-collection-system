#include <cstdint>

#include <optional>

#include <catch2/catch_test_macros.hpp>

#include "source/SimulatedSensorSource.h"

namespace {

simulated_sensor_config makeSimulatedConfig(uint32_t seed) {
    simulated_sensor_config config;
    config.seed = seed;
    config.temperature = {10.0, 20.0};
    config.humidity = {30.0, 40.0};
    config.acceleration = {-1.0, 1.0};
    return config;
}

}  // namespace

TEST_CASE("SimulatedSensorSource gives nothing before open") {
    SimulatedSensorSource source(makeSimulatedConfig(1));
    REQUIRE_FALSE(source.read().has_value());
}

TEST_CASE("SimulatedSensorSource stays inside the configured ranges") {
    SimulatedSensorSource source(makeSimulatedConfig(42));
    REQUIRE(source.open());
    for (int index = 0; index < 1000; ++index) {
        const std::optional<sensor_sample> sample = source.read();
        REQUIRE(sample.has_value());
        REQUIRE(sample->temperature >= 10.0);
        REQUIRE(sample->temperature <= 20.0);
        REQUIRE(sample->humidity >= 30.0);
        REQUIRE(sample->humidity <= 40.0);
        REQUIRE(sample->acceleration >= -1.0);
        REQUIRE(sample->acceleration <= 1.0);
    }
}

TEST_CASE("SimulatedSensorSource repeats the sequence for the same seed") {
    SimulatedSensorSource first(makeSimulatedConfig(7));
    SimulatedSensorSource second(makeSimulatedConfig(7));
    REQUIRE(first.open());
    REQUIRE(second.open());
    for (int index = 0; index < 10; ++index) {
        const std::optional<sensor_sample> left = first.read();
        const std::optional<sensor_sample> right = second.read();
        REQUIRE(left.has_value());
        REQUIRE(right.has_value());
        REQUIRE(left->temperature == right->temperature);
        REQUIRE(left->humidity == right->humidity);
        REQUIRE(left->acceleration == right->acceleration);
    }
}

TEST_CASE("SimulatedSensorSource refuses a range whose minimum is above its maximum") {
    simulated_sensor_config config = makeSimulatedConfig(1);
    config.humidity = {50.0, 40.0};
    SimulatedSensorSource source(config);
    REQUIRE_FALSE(source.open());
    REQUIRE_FALSE(source.read().has_value());
}
