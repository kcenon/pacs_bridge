/**
 * @file mllp_tls_rotation_test.cpp
 * @brief Zero-downtime TLS certificate rotation tests for MLLP server (Wave 1-C)
 *
 * Verifies:
 *   1. Hot-swap Cert A (serial 101) -> Cert B (serial 202) without dropping active MLLPS session
 *   2. Invalid cert/key/missing file/mismatched pair rejected with active context rollback
 *   3. Plaintext MLLP server rejects reload_tls() with mllp_error::invalid_configuration
 */

#include "pacs/bridge/mllp/mllp_client.h"
#include "pacs/bridge/mllp/mllp_server.h"
#include "pacs/bridge/mllp/mllp_types.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef PACS_BRIDGE_HAS_OPENSSL
#if defined(_WIN32)
    #include <openssl/applink.c>
#endif
    #include <openssl/evp.h>
    #include <openssl/pem.h>
    #include <openssl/ssl.h>
    #include <openssl/x509.h>
    #include <openssl/x509v3.h>
#endif

#if defined(_WIN32)
    #include <winsock2.h>
    #include <ws2tcpip.h>
#else
    #include <arpa/inet.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
#endif

namespace pacs::bridge::mllp::test {

#define TEST_ASSERT(condition, message)                                        \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "FAILED: " << message << " at " << __FILE__ << ":"    \
                      << __LINE__ << std::endl;                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

#define RUN_TEST(test_func)                                                    \
    do {                                                                       \
        std::cout << "Running " << #test_func << "..." << std::endl;           \
        if (test_func()) {                                                     \
            std::cout << "  PASSED" << std::endl;                              \
            passed++;                                                          \
        } else {                                                               \
            std::cout << "  FAILED" << std::endl;                              \
            failed++;                                                          \
        }                                                                      \
    } while (0)

template <typename Predicate>
bool wait_for(Predicate condition, std::chrono::milliseconds timeout) {
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    return true;
}

std::string sample_hl7(int seq) {
    return "MSH|^~\\&|HIS|HOSPITAL|PACS|RAD|20260101120000||ADT^A01|ROT" +
           std::to_string(seq) + "|P|2.4\rPID|1||PAT001||DOE^JOHN\r";
}

std::optional<mllp_message> ack_handler(const mllp_message&,
                                        const mllp_session_info&) {
    return mllp_message::from_string(
        "MSH|^~\\&|PACS|RAD|HIS|HOSPITAL|20260101120001||ACK^A01|ACK001|P|2.4\r"
        "MSA|AA|ROT001\r");
}

#ifdef PACS_BRIDGE_HAS_OPENSSL

std::atomic<uint64_t> g_file_seq{0};

std::string temp_pem_path(const std::string& tag) {
    auto seq = g_file_seq.fetch_add(1, std::memory_order_relaxed);
    auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
#if defined(_WIN32)
    return "mllp_rot_" + tag + "_" + std::to_string(ts) + "_" + std::to_string(seq) + ".pem";
#else
    return "/tmp/mllp_rot_" + tag + "_" + std::to_string(ts) + "_" + std::to_string(seq) + ".pem";
#endif
}

struct temp_ca {
    EVP_PKEY* pkey{nullptr};
    X509* cert{nullptr};
    std::string cert_path;

    ~temp_ca() {
        if (cert) X509_free(cert);
        if (pkey) EVP_PKEY_free(pkey);
        if (!cert_path.empty()) std::remove(cert_path.c_str());
    }
};

struct temp_leaf {
    std::string cert_path;
    std::string key_path;

    ~temp_leaf() {
        if (!cert_path.empty()) std::remove(cert_path.c_str());
        if (!key_path.empty()) std::remove(key_path.c_str());
    }
};

bool generate_root_ca(temp_ca& ca, const std::string& tag) {
    ca.pkey = EVP_RSA_gen(2048);
    if (!ca.pkey) return false;
    ca.cert = X509_new();
    if (!ca.cert) return false;
    X509_set_version(ca.cert, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(ca.cert), 1);
    X509_gmtime_adj(X509_get_notBefore(ca.cert), -60);
    X509_gmtime_adj(X509_get_notAfter(ca.cert), 7200);
    X509_set_pubkey(ca.cert, ca.pkey);

    X509_NAME* name = X509_NAME_new();
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("MLLP-Test-Root-CA"), -1, -1, 0);
    X509_set_subject_name(ca.cert, name);
    X509_set_issuer_name(ca.cert, name);
    X509_NAME_free(name);

    X509V3_CTX ctx{};
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, ca.cert, ca.cert, nullptr, nullptr, 0);
    X509_EXTENSION* bc = X509V3_EXT_conf_nid(nullptr, &ctx, NID_basic_constraints, "critical,CA:TRUE");
    if (!bc) return false;
    X509_add_ext(ca.cert, bc, -1);
    X509_EXTENSION_free(bc);

    if (X509_sign(ca.cert, ca.pkey, EVP_sha256()) == 0) return false;

    ca.cert_path = temp_pem_path(tag + "_ca");
    FILE* f = std::fopen(ca.cert_path.c_str(), "wb");
    if (!f) return false;
    bool ok = PEM_write_X509(f, ca.cert) == 1;
    std::fclose(f);
    return ok;
}

bool generate_leaf_cert(const temp_ca& ca, long serial, const std::string& tag,
                        temp_leaf& out) {
    EVP_PKEY* pkey = EVP_RSA_gen(2048);
    if (!pkey) return false;
    X509* x509 = X509_new();
    if (!x509) {
        EVP_PKEY_free(pkey);
        return false;
    }
    X509_set_version(x509, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x509), serial);
    X509_gmtime_adj(X509_get_notBefore(x509), -60);
    X509_gmtime_adj(X509_get_notAfter(x509), 3600);
    X509_set_pubkey(x509, pkey);

    X509_NAME* name = X509_NAME_new();
    X509_NAME_add_entry_by_txt(
        name, "CN", MBSTRING_ASC,
        reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
    X509_set_subject_name(x509, name);
    X509_set_issuer_name(x509, X509_get_subject_name(ca.cert));
    X509_NAME_free(name);

    X509V3_CTX ctx{};
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, ca.cert, x509, nullptr, nullptr, 0);
    X509_EXTENSION* san = X509V3_EXT_conf_nid(
        nullptr, &ctx, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
    if (san) {
        X509_add_ext(x509, san, -1);
        X509_EXTENSION_free(san);
    }

    bool signed_ok = X509_sign(x509, ca.pkey, EVP_sha256()) != 0;
    out.cert_path = temp_pem_path(tag + "_cert");
    out.key_path = temp_pem_path(tag + "_key");

    FILE* cf = std::fopen(out.cert_path.c_str(), "wb");
    bool cert_ok = cf && PEM_write_X509(cf, x509) == 1;
    if (cf) std::fclose(cf);

    FILE* kf = std::fopen(out.key_path.c_str(), "wb");
    bool key_ok = kf && PEM_write_PrivateKey(kf, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1;
    if (kf) std::fclose(kf);

    X509_free(x509);
    EVP_PKEY_free(pkey);
    return signed_ok && cert_ok && key_ok;
}

long probe_server_cert_serial(uint16_t port, const std::string& ca_path) {
    SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) return -1;
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    if (SSL_CTX_load_verify_locations(ctx, ca_path.c_str(), nullptr) != 1) {
        SSL_CTX_free(ctx);
        return -1;
    }

#if defined(_WIN32)
    SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == INVALID_SOCKET) {
        SSL_CTX_free(ctx);
        return -1;
    }
#else
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        SSL_CTX_free(ctx);
        return -1;
    }
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#if defined(_WIN32)
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        SSL_CTX_free(ctx);
        return -1;
    }

    SSL* ssl = SSL_new(ctx);
    SSL_set_tlsext_host_name(ssl, "localhost");
    SSL_set_fd(ssl, static_cast<int>(fd));
    long serial = -1;
    if (SSL_connect(ssl) == 1) {
        X509* peer = SSL_get1_peer_certificate(ssl);
        if (peer) {
            serial = ASN1_INTEGER_get(X509_get0_serialNumber(peer));
            X509_free(peer);
        }
        SSL_shutdown(ssl);
    }
    SSL_free(ssl);
#if defined(_WIN32)
    ::closesocket(fd);
#else
    ::close(fd);
#endif
    SSL_CTX_free(ctx);
    return serial;
}

bool test_mllp_tls_zero_downtime_rotation() {
    constexpr uint16_t kPort = 13701;

    temp_ca ca;
    TEST_ASSERT(generate_root_ca(ca, "mllp_rot1"), "Root CA generation");
    temp_leaf cert_a;
    temp_leaf cert_b;
    TEST_ASSERT(generate_leaf_cert(ca, 101, "mllp_a", cert_a), "Leaf A generation");
    TEST_ASSERT(generate_leaf_cert(ca, 202, "mllp_b", cert_b), "Leaf B generation");

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.idle_timeout = std::chrono::seconds{10};
    scfg.tls.enabled = true;
    scfg.tls.cert_path = cert_a.cert_path;
    scfg.tls.key_path = cert_a.key_path;

    mllp_server server(scfg);
    server.set_message_handler(ack_handler);

    TEST_ASSERT(server.start().has_value(), "TLS MLLP server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    // Verify initial cert serial is 101
    TEST_ASSERT(probe_server_cert_serial(kPort, ca.cert_path) == 101,
                "Initial server certificate serial should be 101");

    // Establish pre-rotation MLLPS client
    mllp_client_config ccfg;
    ccfg.host = "127.0.0.1";
    ccfg.port = kPort;
    ccfg.connect_timeout = std::chrono::milliseconds{2000};
    ccfg.io_timeout = std::chrono::milliseconds{2000};
    ccfg.tls.enabled = true;
    ccfg.tls.ca_path = ca.cert_path;
    ccfg.tls.verify_peer = true;
    ccfg.tls.verify_hostname = "localhost";

    mllp_client pre_client(ccfg);
    TEST_ASSERT(pre_client.connect().has_value(), "Pre-rotation MLLPS client should connect");
    TEST_ASSERT(pre_client.send(mllp_message::from_string(sample_hl7(1))).has_value(),
                "Pre-rotation HL7 send should succeed");

    // Rotate server certificate to Cert B (202)
    security::tls_config next_tls = scfg.tls;
    next_tls.cert_path = cert_b.cert_path;
    next_tls.key_path = cert_b.key_path;
    TEST_ASSERT(server.reload_tls(next_tls).has_value(),
                "reload_tls with valid Cert B should succeed");

    // Existing MLLPS session must stay alive and keep exchanging HL7 messages with ACK
    auto pre_ack = pre_client.send(mllp_message::from_string(sample_hl7(2)));
    TEST_ASSERT(pre_ack.has_value() &&
                    pre_ack->response.to_string().find("MSA|AA") != std::string::npos,
                "Existing MLLPS session must survive hot TLS rotation and receive ACK");

    // New TLS connections must receive Cert B (serial 202)
    TEST_ASSERT(probe_server_cert_serial(kPort, ca.cert_path) == 202,
                "Post-rotation server certificate serial should be 202");

    mllp_client post_client(ccfg);
    TEST_ASSERT(post_client.connect().has_value(), "Post-rotation MLLPS client should connect");
    TEST_ASSERT(post_client.send(mllp_message::from_string(sample_hl7(3))).has_value(),
                "Post-rotation HL7 send should succeed");

    // Invalid reload (mismatched cert A + key B, missing file) must fail & keep Cert B active
    security::tls_config bad_mismatch = next_tls;
    bad_mismatch.cert_path = cert_a.cert_path;
    bad_mismatch.key_path = cert_b.key_path;
    TEST_ASSERT(!server.reload_tls(bad_mismatch).has_value(),
                "Mismatched cert/key reload must be rejected");

    security::tls_config bad_missing = next_tls;
    bad_missing.cert_path = "/nonexistent/cert.pem";
    TEST_ASSERT(!server.reload_tls(bad_missing).has_value(),
                "Missing cert path reload must be rejected");

    TEST_ASSERT(probe_server_cert_serial(kPort, ca.cert_path) == 202,
                "Active certificate must remain 202 after failed reload attempts");

    pre_client.disconnect();
    post_client.disconnect();
    server.stop(true, std::chrono::seconds{5});
    return true;
}

bool test_mllp_tls_slowloris_does_not_block_accept() {
    constexpr uint16_t kPort = 13703;

    temp_ca ca;
    TEST_ASSERT(generate_root_ca(ca, "mllp_slowloris"), "Root CA generation");
    temp_leaf cert_a;
    TEST_ASSERT(generate_leaf_cert(ca, 303, "mllp_slowloris_a", cert_a), "Leaf generation");

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.idle_timeout = std::chrono::seconds{5};
    scfg.tls.enabled = true;
    scfg.tls.cert_path = cert_a.cert_path;
    scfg.tls.key_path = cert_a.key_path;
    scfg.tls.handshake_timeout = std::chrono::milliseconds{3000};

    mllp_server server(scfg);
    server.set_message_handler(ack_handler);
    TEST_ASSERT(server.start().has_value(), "TLS MLLP server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    // Open 5 raw TCP sockets that never send a TLS ClientHello (slowloris)
    std::vector<int> stalled_fds;
    for (int i = 0; i < 5; ++i) {
        int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        TEST_ASSERT(fd >= 0, "Raw socket creation");
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kPort);
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        TEST_ASSERT(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0,
                    "Slowloris TCP connect");
        stalled_fds.push_back(fd);
    }

    // A legitimate TLS client must still connect and complete handshake well under 1.5s
    auto t0 = std::chrono::steady_clock::now();
    mllp_client_config ccfg;
    ccfg.host = "127.0.0.1";
    ccfg.port = kPort;
    ccfg.connect_timeout = std::chrono::milliseconds{1500};
    ccfg.io_timeout = std::chrono::milliseconds{1500};
    ccfg.tls.enabled = true;
    ccfg.tls.ca_path = ca.cert_path;
    ccfg.tls.verify_peer = true;
    ccfg.tls.verify_hostname = "localhost";

    mllp_client good_client(ccfg);
    TEST_ASSERT(good_client.connect().has_value(),
                "Legitimate TLS client must not be blocked by slowloris connections");
    auto ack = good_client.send(mllp_message::from_string(sample_hl7(9)));
    TEST_ASSERT(ack.has_value() &&
                    ack->response.to_string().find("MSA|AA") != std::string::npos,
                "Legitimate client must receive ACK while slowloris sockets are stalled");
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    TEST_ASSERT(elapsed_ms < 1500, "Handshake + ACK must complete well under 1.5s");

    good_client.disconnect();
    for (int fd : stalled_fds) {
#if defined(_WIN32)
        ::closesocket(fd);
#else
        ::close(fd);
#endif
    }
    server.stop(true, std::chrono::seconds{5});
    return true;
}

#endif  // PACS_BRIDGE_HAS_OPENSSL

bool test_mllp_plaintext_server_rejects_reload_tls() {
    constexpr uint16_t kPort = 13702;

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.tls.enabled = false;

    mllp_server server(scfg);
    server.set_message_handler(ack_handler);
    TEST_ASSERT(server.start().has_value(), "Plaintext MLLP server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    security::tls_config dummy;
    dummy.enabled = true;
    auto res = server.reload_tls(dummy);
    TEST_ASSERT(!res.has_value() && res.error() == mllp_error::invalid_configuration,
                "Plaintext MLLP server must reject reload_tls");

    server.stop(true, std::chrono::seconds{5});
    return true;
}

}  // namespace pacs::bridge::mllp::test

int main() {
    using namespace pacs::bridge::mllp::test;

    int passed = 0;
    int failed = 0;

    std::cout << "=== MLLP TLS Certificate Rotation Tests ===" << std::endl;
#ifdef PACS_BRIDGE_HAS_OPENSSL
    RUN_TEST(test_mllp_tls_zero_downtime_rotation);
    RUN_TEST(test_mllp_tls_slowloris_does_not_block_accept);
#endif
    RUN_TEST(test_mllp_plaintext_server_rejects_reload_tls);

    std::cout << "\nResults: " << passed << " passed, " << failed << " failed"
              << std::endl;
    return failed == 0 ? 0 : 1;
}
