#pragma once

#include <chrono>
#include <memory>
#include <string>

#include "network/IStatusSender.h"
#include "network/MqttClient.h"

/**
 * @brief publishes the status to an MQTT topic (assignment 3.5: video/status)
 *
 * the client is shared: the same connection receives the control commands.
 * send() blocks up to the acknowledgement timeout
 */
class MqttStatusSender : public IStatusSender {
public:
    MqttStatusSender(std::shared_ptr<MqttClient> client, std::string topic, std::chrono::milliseconds timeout);

    const char* get_name() const override;
    send_result send(const std::string& body) override;

private:
    std::shared_ptr<MqttClient> _client;
    std::string _topic;
    std::chrono::milliseconds _timeout;
};
