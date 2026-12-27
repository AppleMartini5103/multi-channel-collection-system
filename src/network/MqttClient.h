#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "network/ServerUrl.h"

// times and quality of service: user decision 2026-11-29
// user decision 2026-11-29: keepalive 20 s, the wait before a reconnect doubles from 2 s up to 30 s
constexpr int64_t MQTT_KEEP_ALIVE_S = 20;
constexpr int64_t MQTT_MAX_RECONNECT_DELAY_S = 30;

struct mqtt_client_config {
    server_address broker;
    std::string clientId;
    // CA certificate the broker is verified against. used when the address is ssl
    std::string caFile;
    std::chrono::seconds connectTimeout{3};
    std::chrono::seconds keepAlive{MQTT_KEEP_ALIVE_S};
    std::chrono::seconds minReconnectDelay{2};                           // wait after the first failed connect
    std::chrono::seconds maxReconnectDelay{MQTT_MAX_RECONNECT_DELAY_S};  // the wait doubles up to this
    int qos = 1;
};

struct mqtt_client_counters {
    uint64_t connectTotal = 0;         // connections established
    uint64_t connectFailureTotal = 0;  // connect attempts that failed
    uint64_t lostTotal = 0;            // established connections that were lost
    uint64_t publishedTotal = 0;       // messages the broker acknowledged
    uint64_t publishFailureTotal = 0;  // messages that were not acknowledged in time or not sent at all
    uint64_t receivedTotal = 0;        // messages handed to the handler
    uint64_t refusedTotal = 0;         // messages not handed on: longer than the limit
};

// called on a thread of the MQTT library, one message at a time. must not block
using mqtt_message_handler_t = std::function<void(const std::string& payload)>;

/**
 * @brief one connection to an MQTT broker that keeps itself alive (assignment 3.5)
 *
 * a supervisor thread connects, and connects again after a failure or a lost connection:
 * the wait starts at minReconnectDelay and doubles up to maxReconnectDelay. the subscription
 * is made again on every connection. nothing is buffered while the broker is away: publish()
 * fails and the caller decides (P4, P5).
 *
 * start() and stop() belong to one controlling thread. publish(), isConnected() and
 * get_counters() are safe from any thread
 */
class MqttClient {
public:
    explicit MqttClient(const mqtt_client_config& config);
    ~MqttClient();

    MqttClient(const MqttClient&) = delete;
    MqttClient& operator=(const MqttClient&) = delete;

    /**
     * @brief names the one topic to receive from. call before start()
     */
    void subscribe(const std::string& topic, mqtt_message_handler_t handler);

    /**
     * @return false when the client could not be created. connecting goes on in the background
     */
    bool start();

    void stop();

    bool isConnected() const;

    /**
     * @brief sends one message and waits until the broker acknowledged it
     *
     * blocks up to timeout: call from a thread that is allowed to block (P2)
     * @return false when there is no connection or no acknowledgement came in time
     */
    bool publish(const std::string& topic, const std::string& payload, std::chrono::milliseconds timeout);

    mqtt_client_counters get_counters() const;

private:
    struct impl;
    std::unique_ptr<impl> _impl;
};
