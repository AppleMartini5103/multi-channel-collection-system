#include "source/SimulatedSensorSource.h"

#include "util/log/Logger.h"

SimulatedSensorSource::SimulatedSensorSource(const simulated_sensor_config& config)
    : _config(config)
    , _engine(config.seed)
    , _opened(false) {
}

const char* SimulatedSensorSource::get_name() const {
    return "simulated_sensor";
}

bool SimulatedSensorSource::open() {
    if (!isValidRange(_config.temperature) || !isValidRange(_config.humidity) || !isValidRange(_config.acceleration)) {
        LOG_ERROR(sensor, cfg, "open failed reason=invalid_range source={}", get_name());
        return false;
    }
    _engine.seed(_config.seed);
    _opened = true;
    LOG_INFO(sensor, life, "opened source={} seed={}", get_name(), _config.seed);
    return true;
}

std::optional<sensor_sample> SimulatedSensorSource::read() {
    if (!_opened) {
        return std::nullopt;
    }
    sensor_sample sample;
    sample.temperature = draw(_config.temperature);
    sample.humidity = draw(_config.humidity);
    sample.acceleration = draw(_config.acceleration);
    return sample;
}

void SimulatedSensorSource::close() {
    _opened = false;
}

bool SimulatedSensorSource::isValidRange(const value_range& range) {
    return range.minimum <= range.maximum;
}

double SimulatedSensorSource::draw(const value_range& range) {
    if (range.minimum == range.maximum) {
        return range.minimum;
    }
    std::uniform_real_distribution<double> distribution(range.minimum, range.maximum);
    return distribution(_engine);
}
