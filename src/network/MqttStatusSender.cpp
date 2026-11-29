#include "network/MqttStatusSender.h"

#include <utility>

MqttStatusSender::MqttStatusSender(std::shared_ptr<MqttClient> client, std::string topic,
                                   std::chrono::milliseconds timeout)
    : _client(std::move(client))
    , _topic(std::move(topic))
    , _timeout(timeout) {
}

const char* MqttStatusSender::get_name() const {
    return "mqtt_status_sender";
}

send_result MqttStatusSender::send(const std::string& body) {
    send_result result;
    if (_client == nullptr) {
        result.error = "no mqtt client";
        return result;
    }
    if (!_client->isConnected()) {
        result.error = "broker not connected";
        return result;
    }
    if (!_client->publish(_topic, body, _timeout)) {
        result.error = "publish not acknowledged";
        return result;
    }
    result.ok = true;
    return result;
}
