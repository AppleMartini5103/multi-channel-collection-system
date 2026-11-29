#include "network/MqttClient.h"

#include <cstddef>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#include <MQTTAsync.h>

#include "util/log/Logger.h"

namespace {

// longest message handed to the handler. a control command is under 64 bytes; a bound chosen
// by the implementation so that a wrong publisher cannot make the collector copy megabytes
constexpr int MAX_RECEIVED_BYTES = 1024;
constexpr int DISCONNECT_TIMEOUT_MS = 1000;
constexpr int MESSAGE_HANDLED = 1;

std::string describe(const char* text) {
    return text != nullptr ? std::string(text) : std::string("none");
}

}  // namespace

struct MqttClient::impl {
    mqtt_client_config config;
    std::string uri;
    std::string topic;
    mqtt_message_handler_t handler;
    MQTTAsync handle = nullptr;
    std::thread supervisor;

    mutable std::mutex mutex;
    std::condition_variable wake;
    bool stopRequested = false;     // guarded by mutex
    bool connected = false;         // guarded by mutex
    bool connecting = false;        // guarded by mutex
    mqtt_client_counters counters;  // guarded by mutex

    void runSupervisor();
    bool requestConnect();

    // callbacks of the MQTT library, called on its threads
    static void on_connection_lost(void* context, char* cause);
    static int on_message(void* context, char* topicName, int topicLength, MQTTAsync_message* message);
    static void on_connect_success(void* context, MQTTAsync_successData* response);
    static void on_connect_failure(void* context, MQTTAsync_failureData* response);
};

void MqttClient::impl::on_connection_lost(void* context, char* cause) {
    impl* self = static_cast<impl*>(context);
    {
        const std::lock_guard<std::mutex> lock(self->mutex);
        self->connected = false;
        self->counters.lostTotal += 1;
    }
    LOG_WARN(mqtt, net, "connection lost broker={} cause={}", self->uri, describe(cause));
    self->wake.notify_all();
}

int MqttClient::impl::on_message(void* context, char* topicName, int /*topicLength*/, MQTTAsync_message* message) {
    impl* self = static_cast<impl*>(context);
    // the length comes from outside: check it before anything is copied (P3)
    const int length = message->payloadlen;
    const bool acceptable = length >= 0 && length <= MAX_RECEIVED_BYTES && message->payload != nullptr;
    std::string payload;
    if (acceptable) {
        payload.assign(static_cast<const char*>(message->payload), static_cast<size_t>(length));
    }
    MQTTAsync_freeMessage(&message);
    MQTTAsync_free(topicName);

    {
        const std::lock_guard<std::mutex> lock(self->mutex);
        if (acceptable) {
            self->counters.receivedTotal += 1;
        } else {
            self->counters.refusedTotal += 1;
        }
    }
    if (!acceptable) {
        LOG_WARN(mqtt, rx, "message refused reason=length bytes={} limit={}", length, MAX_RECEIVED_BYTES);
    } else if (self->handler) {
        self->handler(payload);
    }
    return MESSAGE_HANDLED;
}

void MqttClient::impl::on_connect_success(void* context, MQTTAsync_successData* /*response*/) {
    impl* self = static_cast<impl*>(context);
    {
        const std::lock_guard<std::mutex> lock(self->mutex);
        self->connected = true;
        self->connecting = false;
        self->counters.connectTotal += 1;
    }
    LOG_INFO(mqtt, net, "connected broker={} client_id={}", self->uri, self->config.clientId);
    // a clean session forgets the subscription: make it again on every connection
    if (!self->topic.empty()) {
        MQTTAsync_responseOptions options = MQTTAsync_responseOptions_initializer;
        const int result = MQTTAsync_subscribe(self->handle, self->topic.c_str(), self->config.qos, &options);
        if (result != MQTTASYNC_SUCCESS) {
            LOG_ERROR(mqtt, net, "subscribe failed topic={} code={}", self->topic, result);
        } else {
            LOG_INFO(mqtt, net, "subscribed topic={} qos={}", self->topic, self->config.qos);
        }
    }
    self->wake.notify_all();
}

void MqttClient::impl::on_connect_failure(void* context, MQTTAsync_failureData* response) {
    impl* self = static_cast<impl*>(context);
    {
        const std::lock_guard<std::mutex> lock(self->mutex);
        self->connecting = false;
        self->counters.connectFailureTotal += 1;
    }
    LOG_DEBUG(mqtt, net, "connect failed broker={} code={}", self->uri, response != nullptr ? response->code : 0);
    self->wake.notify_all();
}

bool MqttClient::impl::requestConnect() {
    MQTTAsync_connectOptions options = MQTTAsync_connectOptions_initializer;
    options.keepAliveInterval = static_cast<int>(config.keepAlive.count());
    options.cleansession = 1;
    options.connectTimeout = static_cast<int>(config.connectTimeout.count());
    // reconnecting is done by the supervisor, so that the first connect and a lost one behave alike
    options.automaticReconnect = 0;
    options.onSuccess = &impl::on_connect_success;
    options.onFailure = &impl::on_connect_failure;
    options.context = this;
    MQTTAsync_SSLOptions tls = MQTTAsync_SSLOptions_initializer;
    if (config.broker.tls) {
        // the broker has to show a certificate of the CA, issued for the host of the address
        tls.trustStore = config.caFile.c_str();
        tls.enableServerCertAuth = 1;
        tls.verify = 1;
        options.ssl = &tls;
    }
    return MQTTAsync_connect(handle, &options) == MQTTASYNC_SUCCESS;
}

void MqttClient::impl::runSupervisor() {
    std::unique_lock<std::mutex> lock(mutex);
    std::chrono::seconds delay = config.minReconnectDelay;
    while (!stopRequested) {
        if (connected) {
            delay = config.minReconnectDelay;
            wake.wait(lock, [this]() {
                return stopRequested || !connected;
            });
            continue;
        }
        if (!connecting) {
            connecting = true;
            lock.unlock();
            const bool requested = requestConnect();
            lock.lock();
            if (!requested) {
                connecting = false;
                counters.connectFailureTotal += 1;
            }
        }
        // the outcome arrives through a callback, bounded by the connect timeout
        wake.wait(lock, [this]() {
            return stopRequested || !connecting;
        });
        if (stopRequested || connected) {
            continue;
        }
        const uint64_t failures = counters.connectFailureTotal;
        lock.unlock();
        LOG_WARN(mqtt, net, "broker not reachable broker={} retry_in_s={} connect_failure_total={}", uri, delay.count(),
                 failures);
        lock.lock();
        wake.wait_for(lock, delay, [this]() {
            return stopRequested;
        });
        delay = std::min(delay * 2, config.maxReconnectDelay);
    }
}

MqttClient::MqttClient(const mqtt_client_config& config)
    : _impl(std::make_unique<impl>()) {
    _impl->config = config;
    _impl->uri = std::string(config.broker.tls ? "ssl://" : "tcp://") + config.broker.host + ":" +
                 std::to_string(config.broker.port);
}

MqttClient::~MqttClient() {
    stop();
}

void MqttClient::subscribe(const std::string& topic, mqtt_message_handler_t handler) {
    _impl->topic = topic;
    _impl->handler = std::move(handler);
}

bool MqttClient::start() {
    if (_impl->handle != nullptr) {
        return false;
    }
    const mqtt_client_config& config = _impl->config;
    if (config.clientId.empty() || config.minReconnectDelay.count() <= 0 ||
        config.maxReconnectDelay < config.minReconnectDelay || config.connectTimeout.count() <= 0 ||
        (config.broker.tls && config.caFile.empty())) {
        LOG_ERROR(mqtt, cfg, "mqtt client refused reason=bad_configuration");
        return false;
    }
    const int created = MQTTAsync_create(&_impl->handle, _impl->uri.c_str(), config.clientId.c_str(),
                                         MQTTCLIENT_PERSISTENCE_NONE, nullptr);
    if (created != MQTTASYNC_SUCCESS) {
        LOG_ERROR(mqtt, cfg, "mqtt client could not be created broker={} code={}", _impl->uri, created);
        _impl->handle = nullptr;
        return false;
    }
    MQTTAsync_setCallbacks(_impl->handle, _impl.get(), &impl::on_connection_lost, &impl::on_message, nullptr);
    {
        const std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->stopRequested = false;
    }
    _impl->supervisor = std::thread([this]() {
        _impl->runSupervisor();
    });
    LOG_INFO(mqtt, life, "mqtt client started broker={} client_id={}", _impl->uri, config.clientId);
    return true;
}

void MqttClient::stop() {
    if (_impl->handle == nullptr) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->stopRequested = true;
    }
    _impl->wake.notify_all();
    if (_impl->supervisor.joinable()) {
        _impl->supervisor.join();
    }
    MQTTAsync_disconnectOptions options = MQTTAsync_disconnectOptions_initializer;
    options.timeout = DISCONNECT_TIMEOUT_MS;
    MQTTAsync_disconnect(_impl->handle, &options);
    // destroy waits for the callbacks in progress, after it none of them touches this object
    MQTTAsync_destroy(&_impl->handle);
    _impl->handle = nullptr;
    {
        const std::lock_guard<std::mutex> lock(_impl->mutex);
        _impl->connected = false;
        _impl->connecting = false;
    }
    const mqtt_client_counters counters = get_counters();
    LOG_INFO(mqtt, life, "mqtt client stopped connect_total={} lost_total={} published_total={} received_total={}",
             counters.connectTotal, counters.lostTotal, counters.publishedTotal, counters.receivedTotal);
}

bool MqttClient::isConnected() const {
    const std::lock_guard<std::mutex> lock(_impl->mutex);
    return _impl->connected;
}

bool MqttClient::publish(const std::string& topic, const std::string& payload, std::chrono::milliseconds timeout) {
    bool delivered = false;
    if (_impl->handle != nullptr && isConnected()) {
        MQTTAsync_message message = MQTTAsync_message_initializer;
        // the library only reads the payload; its field is not const
        message.payload = const_cast<char*>(payload.data());  // NOLINT(cppcoreguidelines-pro-type-const-cast) C API
        message.payloadlen = static_cast<int>(payload.size());
        message.qos = _impl->config.qos;
        message.retained = 0;
        MQTTAsync_responseOptions options = MQTTAsync_responseOptions_initializer;
        if (MQTTAsync_sendMessage(_impl->handle, topic.c_str(), &message, &options) == MQTTASYNC_SUCCESS) {
            const unsigned long waitMs = static_cast<unsigned long>(std::max<int64_t>(timeout.count(), 0));
            delivered = MQTTAsync_waitForCompletion(_impl->handle, options.token, waitMs) == MQTTASYNC_SUCCESS;
        }
    }
    const std::lock_guard<std::mutex> lock(_impl->mutex);
    if (delivered) {
        _impl->counters.publishedTotal += 1;
    } else {
        _impl->counters.publishFailureTotal += 1;
    }
    return delivered;
}

mqtt_client_counters MqttClient::get_counters() const {
    const std::lock_guard<std::mutex> lock(_impl->mutex);
    return _impl->counters;
}
