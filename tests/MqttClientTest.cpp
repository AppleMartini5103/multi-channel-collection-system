#include <cstdlib>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include "network/MqttClient.h"
#include "network/MqttStatusSender.h"
#include "network/ServerUrl.h"
#include "server/MqttControlPublisher.h"

// the tests tagged [broker] need a real broker and are skipped without one:
//   docker compose --env-file docker/versions.env up -d broker
//   set MQTT_TEST_BROKER=tcp://127.0.0.1:1883

namespace {

constexpr std::chrono::milliseconds PUBLISH_TIMEOUT(3000);
constexpr std::chrono::seconds WAIT_LIMIT(10);
constexpr std::chrono::milliseconds POLL_PERIOD(20);
constexpr int CLOSED_PORT = 1;  // nothing listens here: a connect is refused at once

mqtt_client_config makeConfig(const server_address& broker, const std::string& clientId) {
    mqtt_client_config config;
    config.broker = broker;
    config.clientId = clientId;
    config.minReconnectDelay = std::chrono::seconds(1);
    config.maxReconnectDelay = std::chrono::seconds(2);
    return config;
}

std::string readEnvironment(const char* name) {
#ifdef _WIN32
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
        return std::string();
    }
    std::string text(value);
    std::free(value);  // NOLINT(cppcoreguidelines-no-malloc) _dupenv_s hands out memory to free
    return text;
#else
    const char* value = std::getenv(name);  // NOLINT(concurrency-mt-unsafe) read once, before any thread
    return value != nullptr ? std::string(value) : std::string();
#endif
}

std::optional<server_address> testBroker() {
    return parseBrokerUrl(readEnvironment("MQTT_TEST_BROKER"));
}

bool waitUntilConnected(const MqttClient& client) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (!client.isConnected()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    return true;
}

// what the subscriber received, filled on a thread of the MQTT library
struct received_log {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> payloads;  // guarded by mutex

    mqtt_message_handler_t makeHandler() {
        return [this](const std::string& payload) {
            {
                const std::lock_guard<std::mutex> lock(mutex);
                payloads.push_back(payload);
            }
            changed.notify_all();
        };
    }

    bool waitForCount(size_t count) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, WAIT_LIMIT, [this, count]() {
            return payloads.size() >= count;
        });
    }
};

}  // namespace

TEST_CASE("MqttClient refuses a configuration it cannot run") {
    server_address broker;
    broker.host = "127.0.0.1";
    broker.port = CLOSED_PORT;

    MqttClient withoutId(makeConfig(broker, ""));
    REQUIRE_FALSE(withoutId.start());

    mqtt_client_config badDelay = makeConfig(broker, "test-bad-delay");
    badDelay.minReconnectDelay = std::chrono::seconds(5);
    badDelay.maxReconnectDelay = std::chrono::seconds(1);
    MqttClient withBadDelay(badDelay);
    REQUIRE_FALSE(withBadDelay.start());
}

TEST_CASE("MqttClient keeps trying while the broker is away and fails a publish meanwhile") {
    server_address broker;
    broker.host = "127.0.0.1";
    broker.port = CLOSED_PORT;
    const std::shared_ptr<MqttClient> client = std::make_shared<MqttClient>(makeConfig(broker, "test-no-broker"));
    REQUIRE(client->start());
    REQUIRE_FALSE(client->start());

    // first attempt at once, the second after the 1 s reconnect delay
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (client->get_counters().connectFailureTotal < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    REQUIRE(client->get_counters().connectFailureTotal >= 2);
    REQUIRE_FALSE(client->isConnected());

    REQUIRE_FALSE(client->publish("video/status", "{}", PUBLISH_TIMEOUT));
    REQUIRE(client->get_counters().publishFailureTotal == 1);

    MqttStatusSender sender(client, "video/status", PUBLISH_TIMEOUT);
    const send_result result = sender.send("{}");
    REQUIRE_FALSE(result.ok);
    REQUIRE(result.error == "broker not connected");

    MqttControlPublisher publisher(client, "video/control", PUBLISH_TIMEOUT);
    REQUIRE_FALSE(publisher.publish(R"({"command":"stop"})"));

    // stopping does not wait for the reconnect delay
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    client->stop();
    REQUIRE(std::chrono::steady_clock::now() - before < std::chrono::seconds(5));
    client->stop();
}

TEST_CASE("MqttClient delivers a published message to a subscriber", "[broker]") {
    const std::optional<server_address> broker = testBroker();
    if (!broker.has_value()) {
        SKIP("MQTT_TEST_BROKER is not set");
    }
    received_log log;
    MqttClient subscriber(makeConfig(*broker, "test-subscriber"));
    subscriber.subscribe("test/collector/control", log.makeHandler());
    REQUIRE(subscriber.start());
    REQUIRE(waitUntilConnected(subscriber));

    const std::shared_ptr<MqttClient> publisher = std::make_shared<MqttClient>(makeConfig(*broker, "test-publisher"));
    REQUIRE(publisher->start());
    REQUIRE(waitUntilConnected(*publisher));

    // through the two classes the collector and the server use
    MqttControlPublisher control(publisher, "test/collector/control", PUBLISH_TIMEOUT);
    REQUIRE(control.publish(R"({"command":"start"})"));
    MqttStatusSender status(publisher, "test/collector/control", PUBLISH_TIMEOUT);
    REQUIRE(status.send(R"({"command":"stop"})").ok);

    REQUIRE(log.waitForCount(2));
    {
        const std::lock_guard<std::mutex> lock(log.mutex);
        REQUIRE(log.payloads[0] == R"({"command":"start"})");
        REQUIRE(log.payloads[1] == R"({"command":"stop"})");
    }
    REQUIRE(publisher->get_counters().publishedTotal == 2);
    REQUIRE(subscriber.get_counters().receivedTotal == 2);
}

TEST_CASE("MqttClient does not hand on a message over the size limit", "[broker]") {
    const std::optional<server_address> broker = testBroker();
    if (!broker.has_value()) {
        SKIP("MQTT_TEST_BROKER is not set");
    }
    received_log log;
    MqttClient subscriber(makeConfig(*broker, "test-subscriber-limit"));
    subscriber.subscribe("test/collector/limit", log.makeHandler());
    REQUIRE(subscriber.start());
    REQUIRE(waitUntilConnected(subscriber));

    MqttClient publisher(makeConfig(*broker, "test-publisher-limit"));
    REQUIRE(publisher.start());
    REQUIRE(waitUntilConnected(publisher));

    REQUIRE(publisher.publish("test/collector/limit", std::string(4096, 'x'), PUBLISH_TIMEOUT));
    REQUIRE(publisher.publish("test/collector/limit", "small", PUBLISH_TIMEOUT));

    // the small one arrives; the large one was counted and dropped before it
    REQUIRE(log.waitForCount(1));
    {
        const std::lock_guard<std::mutex> lock(log.mutex);
        REQUIRE(log.payloads.size() == 1);
        REQUIRE(log.payloads[0] == "small");
    }
    REQUIRE(subscriber.get_counters().refusedTotal == 1);
}

// ---- TLS ---------------------------------------------------------------------------------
// the tests tagged [tls-broker] need a broker with a TLS listener and the CA it was issued by:
//   bash tools/make_test_certs.sh
//   docker compose --env-file docker/versions.env -f compose.yaml -f compose.tls.yaml up -d broker
//   set MQTT_TEST_TLS_BROKER=ssl://127.0.0.1:8883
//   set MQTT_TEST_CA_FILE=certs/ca.crt

namespace {

// a self-signed certificate that has nothing to do with the broker: a CA file that must not be trusted
bool writeUnrelatedCa(const std::filesystem::path& path) {
    constexpr int KEY_BITS = 2048;
    constexpr long VALID_SECONDS = 3600;
    EVP_PKEY* key = EVP_RSA_gen(KEY_BITS);
    X509* cert = X509_new();
    bool written = false;
    if (key != nullptr && cert != nullptr) {
        X509_set_version(cert, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
        X509_gmtime_adj(X509_getm_notBefore(cert), 0);
        X509_gmtime_adj(X509_getm_notAfter(cert), VALID_SECONDS);
        X509_set_pubkey(cert, key);
        X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("unrelated CA"), -1, -1, 0);
        X509_set_issuer_name(cert, X509_get_subject_name(cert));
        BIO* file = BIO_new_file(path.string().c_str(), "wb");
        if (X509_sign(cert, key, EVP_sha256()) > 0 && file != nullptr) {
            written = PEM_write_bio_X509(file, cert) == 1;
        }
        BIO_free_all(file);
    }
    X509_free(cert);
    EVP_PKEY_free(key);
    return written;
}

struct tls_broker {
    server_address address;
    std::string caFile;
};

std::optional<tls_broker> testTlsBroker() {
    const std::optional<server_address> address = parseBrokerUrl(readEnvironment("MQTT_TEST_TLS_BROKER"));
    const std::string caFile = readEnvironment("MQTT_TEST_CA_FILE");
    if (!address.has_value() || !address->tls || caFile.empty()) {
        return std::nullopt;
    }
    return tls_broker{*address, caFile};
}

}  // namespace

TEST_CASE("MqttClient refuses a TLS broker when no CA file is given") {
    server_address broker;
    broker.host = "127.0.0.1";
    broker.port = CLOSED_PORT;
    broker.tls = true;
    MqttClient client(makeConfig(broker, "test-tls-no-ca"));
    // without a CA the broker could not be verified: the client does not even try
    REQUIRE_FALSE(client.start());
}

TEST_CASE("MqttClient delivers a message through a TLS broker it can verify", "[tls-broker]") {
    const std::optional<tls_broker> broker = testTlsBroker();
    if (!broker.has_value()) {
        SKIP("MQTT_TEST_TLS_BROKER and MQTT_TEST_CA_FILE are not set");
    }
    received_log log;
    mqtt_client_config subscriberConfig = makeConfig(broker->address, "test-tls-subscriber");
    subscriberConfig.caFile = broker->caFile;
    MqttClient subscriber(subscriberConfig);
    subscriber.subscribe("test/collector/tls", log.makeHandler());
    REQUIRE(subscriber.start());
    REQUIRE(waitUntilConnected(subscriber));

    mqtt_client_config publisherConfig = makeConfig(broker->address, "test-tls-publisher");
    publisherConfig.caFile = broker->caFile;
    MqttClient publisher(publisherConfig);
    REQUIRE(publisher.start());
    REQUIRE(waitUntilConnected(publisher));

    REQUIRE(publisher.publish("test/collector/tls", R"({"command":"stop"})", PUBLISH_TIMEOUT));
    REQUIRE(log.waitForCount(1));
    const std::lock_guard<std::mutex> lock(log.mutex);
    REQUIRE(log.payloads[0] == R"({"command":"stop"})");
}

TEST_CASE("MqttClient does not connect to a TLS broker whose certificate it cannot verify", "[tls-broker]") {
    const std::optional<tls_broker> broker = testTlsBroker();
    if (!broker.has_value()) {
        SKIP("MQTT_TEST_TLS_BROKER and MQTT_TEST_CA_FILE are not set");
    }
    const std::filesystem::path unrelatedCa = std::filesystem::temp_directory_path() / "collector_unrelated_ca.crt";
    REQUIRE(writeUnrelatedCa(unrelatedCa));

    mqtt_client_config config = makeConfig(broker->address, "test-tls-wrong-ca");
    config.caFile = unrelatedCa.string();
    MqttClient client(config);
    REQUIRE(client.start());
    // the broker answers, but its certificate is not of this CA: every attempt fails
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (client.get_counters().connectFailureTotal < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    REQUIRE(client.get_counters().connectFailureTotal >= 2);
    REQUIRE_FALSE(client.isConnected());
    REQUIRE(client.get_counters().connectTotal == 0);
    REQUIRE_FALSE(client.publish("test/collector/tls", "{}", PUBLISH_TIMEOUT));
    client.stop();

    std::error_code ignored;
    std::filesystem::remove(unrelatedCa, ignored);
}
