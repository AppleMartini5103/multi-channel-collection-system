#pragma once

#include <optional>

#include "model/SensorSample.h"

/**
 * @brief where sensor readings come from (assignment 3.1)
 *
 * the collector only sees this interface, so a real device can replace a simulator
 * without touching the consumer. read() may block: call it from a dedicated thread
 */
class ISensorSource {
public:
    virtual ~ISensorSource() = default;

    virtual const char* get_name() const = 0;

    /**
     * @return false when the source cannot be used. the reason is logged
     */
    virtual bool open() = 0;

    /**
     * @return the next reading, or nullopt when the source has nothing more to give
     */
    virtual std::optional<sensor_sample> read() = 0;

    virtual void close() = 0;
};
