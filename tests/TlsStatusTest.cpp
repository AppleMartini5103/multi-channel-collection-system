#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>
#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include "network/CurlStatusSender.h"
#include "network/HttpStatusSender.h"
#include "server/StatusServer.h"

// integration: the real sender and the real server over TLS on the loopback interface.
// the certificates are made here, in a temporary folder: no key is kept in the repository

namespace {

constexpr const char* LOOPBACK = "127.0.0.1";
constexpr int KEY_BITS = 2048;
constexpr long VALID_SECONDS = 3600;
constexpr std::chrono::milliseconds TEST_TIMEOUT(3000);
constexpr const char* VALID_STATUS =
    R"({"collector_id":"collector01","timestamp":"2026-11-29 02:10:05.123","state":"running","target_fps":30,)"
    R"("channel_status":[{"id":0,"fps":30.0,"queue_length":0},{"id":1,"fps":30.0,"queue_length":0},)"
    R"({"id":2,"fps":30.0,"queue_length":0}],"sync_status":{"max_offset_ms":0.4,"locked":true},)"
    R"("sensor_status":null,"stored_files":[],"rejected_sets":0,"dropped_frames":0,"dropped_packets":0})";

struct key_deleter {
    void operator()(EVP_PKEY* key) const {
        EVP_PKEY_free(key);
    }
};
struct cert_deleter {
    void operator()(X509* cert) const {
        X509_free(cert);
    }
};
struct bio_deleter {
    void operator()(BIO* bio) const {
        BIO_free_all(bio);
    }
};
using key_ptr = std::unique_ptr<EVP_PKEY, key_deleter>;
using cert_ptr = std::unique_ptr<X509, cert_deleter>;
using bio_ptr = std::unique_ptr<BIO, bio_deleter>;

struct identity {
    key_ptr key;
    cert_ptr cert;
};

bool addExtension(X509* cert, X509* issuer, int nid, const char* value) {
    X509V3_CTX context;
    X509V3_set_ctx_nodb(&context);
    X509V3_set_ctx(&context, issuer, cert, nullptr, nullptr, 0);
    X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &context, nid, value);
    if (extension == nullptr) {
        return false;
    }
    const bool added = X509_add_ext(cert, extension, -1) == 1;
    X509_EXTENSION_free(extension);
    return added;
}

// a certificate for commonName. signed by issuer when one is given, by itself otherwise (a CA)
identity makeIdentity(const char* commonName, const identity* issuer, const char* subjectAltNames, long serial) {
    identity made;
    made.key.reset(EVP_RSA_gen(KEY_BITS));
    made.cert.reset(X509_new());
    REQUIRE(made.key != nullptr);
    REQUIRE(made.cert != nullptr);
    X509* cert = made.cert.get();

    X509_set_version(cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(cert), serial);
    X509_gmtime_adj(X509_getm_notBefore(cert), -60);
    X509_gmtime_adj(X509_getm_notAfter(cert), VALID_SECONDS);
    X509_set_pubkey(cert, made.key.get());
    X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>(commonName), -1, -1, 0);

    const bool selfSigned = issuer == nullptr;
    X509* issuerCert = selfSigned ? cert : issuer->cert.get();
    X509_set_issuer_name(cert, X509_get_subject_name(issuerCert));
    if (selfSigned) {
        REQUIRE(addExtension(cert, issuerCert, NID_basic_constraints, "critical,CA:TRUE"));
        REQUIRE(addExtension(cert, issuerCert, NID_key_usage, "critical,keyCertSign,cRLSign"));
    } else {
        REQUIRE(addExtension(cert, issuerCert, NID_basic_constraints, "CA:FALSE"));
        REQUIRE(addExtension(cert, issuerCert, NID_subject_alt_name, subjectAltNames));
    }
    EVP_PKEY* signingKey = selfSigned ? made.key.get() : issuer->key.get();
    REQUIRE(X509_sign(cert, signingKey, EVP_sha256()) > 0);
    return made;
}

void writeCertificate(const std::filesystem::path& path, const identity& who) {
    const bio_ptr file(BIO_new_file(path.string().c_str(), "wb"));
    REQUIRE(file != nullptr);
    REQUIRE(PEM_write_bio_X509(file.get(), who.cert.get()) == 1);
}

void writeKey(const std::filesystem::path& path, const identity& who) {
    const bio_ptr file(BIO_new_file(path.string().c_str(), "wb"));
    REQUIRE(file != nullptr);
    REQUIRE(PEM_write_bio_PrivateKey(file.get(), who.key.get(), nullptr, nullptr, 0, nullptr, nullptr) == 1);
}

// a CA, a server certificate for the loopback address, one for another host, and a second CA
// that signed nothing here
class TestCertificates {
public:
    TestCertificates()
        : _directory(std::filesystem::temp_directory_path() / "collector_tls_test") {
        std::error_code ignored;
        std::filesystem::remove_all(_directory, ignored);
        std::filesystem::create_directories(_directory, ignored);

        const identity ca = makeIdentity("collector test CA", nullptr, nullptr, 1);
        const identity server = makeIdentity("server", &ca, "IP:127.0.0.1,DNS:localhost", 2);
        const identity elsewhere = makeIdentity("elsewhere", &ca, "DNS:elsewhere.example", 3);
        const identity otherCa = makeIdentity("another CA", nullptr, nullptr, 4);
        writeCertificate(caFile(), ca);
        writeCertificate(serverCertFile(), server);
        writeKey(serverKeyFile(), server);
        writeCertificate(elsewhereCertFile(), elsewhere);
        writeKey(elsewhereKeyFile(), elsewhere);
        writeCertificate(otherCaFile(), otherCa);
    }

    ~TestCertificates() {
        std::error_code ignored;
        std::filesystem::remove_all(_directory, ignored);
    }

    TestCertificates(const TestCertificates&) = delete;
    TestCertificates& operator=(const TestCertificates&) = delete;

    std::filesystem::path caFile() const {
        return _directory / "ca.crt";
    }
    std::filesystem::path otherCaFile() const {
        return _directory / "other_ca.crt";
    }
    std::filesystem::path serverCertFile() const {
        return _directory / "server.crt";
    }
    std::filesystem::path serverKeyFile() const {
        return _directory / "server.key";
    }
    std::filesystem::path elsewhereCertFile() const {
        return _directory / "elsewhere.crt";
    }
    std::filesystem::path elsewhereKeyFile() const {
        return _directory / "elsewhere.key";
    }

private:
    std::filesystem::path _directory;
};

status_server_config makeServerConfig(const std::filesystem::path& cert, const std::filesystem::path& key) {
    status_server_config config;
    config.bindAddress = LOOPBACK;
    config.port = 0;
    config.tlsCertFile = cert.string();
    config.tlsKeyFile = key.string();
    return config;
}

HttpStatusSender makeSender(int port, bool tls, const std::filesystem::path& caFile) {
    http_status_sender_config config;
    config.server.host = LOOPBACK;
    config.server.port = port;
    config.server.tls = tls;
    config.connectTimeout = TEST_TIMEOUT;
    config.readTimeout = TEST_TIMEOUT;
    config.caFile = caFile.string();
    return HttpStatusSender(config);
}

CurlStatusSender makeCurlSender(int port, bool tls, const std::filesystem::path& caFile) {
    http_status_sender_config config;
    config.server.host = LOOPBACK;
    config.server.port = port;
    config.server.tls = tls;
    config.connectTimeout = TEST_TIMEOUT;
    config.readTimeout = TEST_TIMEOUT;
    config.caFile = caFile.string();
    return CurlStatusSender(config);
}

}  // namespace

TEST_CASE("CurlStatusSender delivers a status over HTTPS to a server it can verify", "[curl]") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(server.start());

    CurlStatusSender sender = makeCurlSender(server.get_port(), true, certificates.caFile());
    const send_result result = sender.send(VALID_STATUS);
    INFO("error=" << result.error);
    REQUIRE(result.ok);

    httplib::Client client(std::string("https://") + LOOPBACK + ":" + std::to_string(server.get_port()));
    client.set_ca_cert_path(certificates.caFile().string());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 200);
}

TEST_CASE("CurlStatusSender does not send to a server it cannot verify", "[curl]") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(server.start());

    // a certificate from another CA, no CA file at all, and a CA file that is not there
    for (const std::filesystem::path& caFile :
         {certificates.otherCaFile(), std::filesystem::path(), std::filesystem::path("no_such_dir/ca.crt")}) {
        CurlStatusSender sender = makeCurlSender(server.get_port(), true, caFile);
        const send_result result = sender.send(VALID_STATUS);
        REQUIRE_FALSE(result.ok);
        REQUIRE_FALSE(result.error.empty());
    }

    // nothing arrived
    httplib::Client client(std::string("https://") + LOOPBACK + ":" + std::to_string(server.get_port()));
    client.set_ca_cert_path(certificates.caFile().string());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 404);
}

TEST_CASE("CurlStatusSender does not send to a server whose certificate names another host", "[curl]") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.elsewhereCertFile(), certificates.elsewhereKeyFile()), nullptr);
    REQUIRE(server.start());

    CurlStatusSender sender = makeCurlSender(server.get_port(), true, certificates.caFile());
    REQUIRE_FALSE(sender.send(VALID_STATUS).ok);
}

TEST_CASE("CurlStatusSender cannot speak plain HTTP to an HTTPS server, nor HTTPS to a plain one", "[curl]") {
    const TestCertificates certificates;
    StatusServer tlsServer(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(tlsServer.start());
    CurlStatusSender plainSender = makeCurlSender(tlsServer.get_port(), false, std::filesystem::path());
    REQUIRE_FALSE(plainSender.send(VALID_STATUS).ok);

    status_server_config plainConfig;
    plainConfig.bindAddress = LOOPBACK;
    plainConfig.port = 0;
    StatusServer plainServer(plainConfig, nullptr);
    REQUIRE(plainServer.start());
    CurlStatusSender tlsSender = makeCurlSender(plainServer.get_port(), true, certificates.caFile());
    REQUIRE_FALSE(tlsSender.send(VALID_STATUS).ok);
}

TEST_CASE("HttpStatusSender delivers a status over HTTPS to a server it can verify") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(server.start());

    HttpStatusSender sender = makeSender(server.get_port(), true, certificates.caFile());
    const send_result result = sender.send(VALID_STATUS);
    INFO("error=" << result.error);
    REQUIRE(result.ok);

    // and the status is there, read back over HTTPS with the same CA
    httplib::Client client(std::string("https://") + LOOPBACK + ":" + std::to_string(server.get_port()));
    client.set_ca_cert_path(certificates.caFile().string());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 200);
    REQUIRE(response->body.find("\"collector_id\":\"collector01\"") != std::string::npos);
}

TEST_CASE("HttpStatusSender does not send to a server whose certificate comes from another CA") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(server.start());

    HttpStatusSender sender = makeSender(server.get_port(), true, certificates.otherCaFile());
    const send_result result = sender.send(VALID_STATUS);
    REQUIRE_FALSE(result.ok);
    REQUIRE_FALSE(result.error.empty());

    // nothing arrived: a client that does trust the CA finds no status
    httplib::Client client(std::string("https://") + LOOPBACK + ":" + std::to_string(server.get_port()));
    client.set_ca_cert_path(certificates.caFile().string());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 404);
}

TEST_CASE("HttpStatusSender does not send to a server whose certificate names another host") {
    const TestCertificates certificates;
    StatusServer server(makeServerConfig(certificates.elsewhereCertFile(), certificates.elsewhereKeyFile()), nullptr);
    REQUIRE(server.start());

    // the CA is right, but the certificate was issued for elsewhere.example, not for 127.0.0.1
    HttpStatusSender sender = makeSender(server.get_port(), true, certificates.caFile());
    REQUIRE_FALSE(sender.send(VALID_STATUS).ok);
}

TEST_CASE("HttpStatusSender cannot speak plain HTTP to an HTTPS server, nor HTTPS to a plain one") {
    const TestCertificates certificates;
    StatusServer tlsServer(makeServerConfig(certificates.serverCertFile(), certificates.serverKeyFile()), nullptr);
    REQUIRE(tlsServer.start());
    HttpStatusSender plainSender = makeSender(tlsServer.get_port(), false, std::filesystem::path());
    REQUIRE_FALSE(plainSender.send(VALID_STATUS).ok);

    status_server_config plainConfig;
    plainConfig.bindAddress = LOOPBACK;
    plainConfig.port = 0;
    StatusServer plainServer(plainConfig, nullptr);
    REQUIRE(plainServer.start());
    HttpStatusSender tlsSender = makeSender(plainServer.get_port(), true, certificates.caFile());
    REQUIRE_FALSE(tlsSender.send(VALID_STATUS).ok);
}

TEST_CASE("StatusServer does not start with a certificate or a key it cannot load") {
    const TestCertificates certificates;
    StatusServer withoutFiles(makeServerConfig("no_such_dir/server.crt", "no_such_dir/server.key"), nullptr);
    REQUIRE_FALSE(withoutFiles.start());
    REQUIRE(withoutFiles.get_port() == 0);

    // a key that does not belong to the certificate
    StatusServer withWrongKey(makeServerConfig(certificates.serverCertFile(), certificates.elsewhereKeyFile()),
                              nullptr);
    REQUIRE_FALSE(withWrongKey.start());
}
