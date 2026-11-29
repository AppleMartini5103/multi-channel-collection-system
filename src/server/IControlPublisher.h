#pragma once

#include <string>

/**
 * @brief hands a control command on to the collector (assignment 3.6: POST /control -> MQTT)
 *
 * publish() is called from the request threads of the server, several at a time:
 * an implementation has to be thread-safe
 */
class IControlPublisher {
public:
    virtual ~IControlPublisher() = default;

    /**
     * @param payload the command as JSON, already checked
     * @return false when the command could not be handed on
     */
    virtual bool publish(const std::string& payload) = 0;
};
