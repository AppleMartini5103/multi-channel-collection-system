#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include "network/MqttClient.h"
#include "server/IControlPublisher.h"

/**
 * @brief publishes a control command to an MQTT topic (assignment 3.6: POST /control -> MQTT)
 *
 * publish() blocks up to the acknowledgement timeout and is safe from several threads:
 * the client is
 */
class MqttControlPublisher : public IControlPublisher {
public:
    MqttControlPublisher(std::shared_ptr<MqttClient> client, std::string topic, std::chrono::milliseconds timeout)
        : _client(std::move(client))
        , _topic(std::move(topic))
        , _timeout(timeout) {
    }

    bool publish(const std::string& payload) override {
        return _client != nullptr && _client->publish(_topic, payload, _timeout);
    }

private:
    std::shared_ptr<MqttClient> _client;
    std::string _topic;
    std::chrono::milliseconds _timeout;
};
