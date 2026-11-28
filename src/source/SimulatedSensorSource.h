#pragma once

#include <cstdint>
#include <optional>
#include <random>

#include "source/ISensorSource.h"

struct value_range {
    double minimum = 0.0;
    double maximum = 0.0;
};

// ranges come from the configuration. nothing is assumed here
struct simulated_sensor_config {
    uint32_t seed = 0;
    value_range temperature;
    value_range humidity;
    value_range acceleration;
};

/**
 * @brief random sensor readings from std::mt19937 (assignment 3.1)
 *
 * the same seed gives the same sequence, so tests are repeatable
 */
class SimulatedSensorSource : public ISensorSource {
public:
    explicit SimulatedSensorSource(const simulated_sensor_config& config);

    const char* get_name() const override;
    bool open() override;
    std::optional<sensor_sample> read() override;
    void close() override;

private:
    static bool isValidRange(const value_range& range);
    double draw(const value_range& range);

    simulated_sensor_config _config;
    std::mt19937 _engine;
    bool _opened;
};
