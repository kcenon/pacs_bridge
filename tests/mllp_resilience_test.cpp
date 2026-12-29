/**
 * @file mllp_resilience_test.cpp
 * @brief Resilience tests for MLLP server and security rate limiter (Wave 1-B)
 *
 * Verifies production stability under adversarial conditions:
 *   1. Connection storm exceeding max_connections (cap enforcement + recovery)
 *   2. Idle connection reaping via idle_timeout while active peers stay alive
 *   3. Oversized frame rejection (max_message_size / mllp_error::message_too_large)
 *   4. Malformed garbage prefix + fragmented MLLP frame recovery
 *   5. Per-IP rate_limiter flood isolation (attacker throttled, healthy IP unaffected)
 */

#include "pacs/bridge/mllp/mllp_client.h"
#include "pacs/bridge/mllp/mllp_server.h"
#include "pacs/bridge/mllp/mllp_types.h"
#include "pacs/bridge/security/rate_limiter.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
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

std::string sample_hl7_adt(int seq) {
    return "MSH|^~\\&|HIS|HOSPITAL|PACS|RAD|20260101120000||ADT^A01|MSG" +
           std::to_string(seq) + "|P|2.4\rPID|1||PAT001||DOE^JOHN\r";
}

std::optional<mllp_message> make_ack_handler(const mllp_message& /*msg*/,
                                             const mllp_session_info& /*sess*/) {
    return mllp_message::from_string(
        "MSH|^~\\&|PACS|RAD|HIS|HOSPITAL|20260101120001||ACK^A01|ACK001|P|2.4\r"
        "MSA|AA|MSG001\r");
}

#if !defined(_WIN32)
int connect_raw_loopback(uint16_t port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}
#endif

// =============================================================================
// 1. Connection storm exceeding max_connections
// =============================================================================
bool test_mllp_connection_storm_max_connections() {
    constexpr uint16_t kPort = 13601;
    constexpr size_t kCap = 3;

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.max_connections = kCap;
    scfg.idle_timeout = std::chrono::seconds{10};

    mllp_server server(scfg);
    server.set_message_handler(make_ack_handler);

    auto start_res = server.start();
    TEST_ASSERT(start_res.has_value(), "MLLP server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should enter running state");

    // Admit kCap healthy clients
    std::vector<std::unique_ptr<mllp_client>> healthy;
    for (size_t i = 0; i < kCap; ++i) {
        mllp_client_config ccfg;
        ccfg.host = "127.0.0.1";
        ccfg.port = kPort;
        ccfg.connect_timeout = std::chrono::milliseconds{1000};
        ccfg.io_timeout = std::chrono::milliseconds{2000};
        auto cli = std::make_unique<mllp_client>(ccfg);
        TEST_ASSERT(cli->connect().has_value(),
                    "Healthy client should connect within capacity");
        auto res = cli->send(mllp_message::from_string(sample_hl7_adt(static_cast<int>(i))));
        TEST_ASSERT(res.has_value(), "Healthy client should receive ACK pre-storm");
        healthy.push_back(std::move(cli));
    }

    TEST_ASSERT(wait_for([&] { return server.active_sessions().size() == kCap; },
                         std::chrono::milliseconds{1000}),
                "Server should report exact capacity active sessions");

    // Storm with 6 excess clients
    std::vector<std::unique_ptr<mllp_client>> storm;
    for (int i = 0; i < 6; ++i) {
        mllp_client_config ccfg;
        ccfg.host = "127.0.0.1";
        ccfg.port = kPort;
        ccfg.connect_timeout = std::chrono::milliseconds{500};
        ccfg.io_timeout = std::chrono::milliseconds{500};
        auto cli = std::make_unique<mllp_client>(ccfg);
        (void)cli->connect();
        storm.push_back(std::move(cli));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds{150});

    TEST_ASSERT(server.active_sessions().size() <= kCap,
                "Active sessions must never exceed max_connections");
    TEST_ASSERT(server.statistics().connection_errors >= 1,
                "Rejected storm connections should increment connection_errors");

    // Existing healthy clients must continue working cleanly
    for (size_t i = 0; i < healthy.size(); ++i) {
        auto res = healthy[i]->send(
            mllp_message::from_string(sample_hl7_adt(100 + static_cast<int>(i))));
        TEST_ASSERT(res.has_value(), "Healthy client must remain operational during storm");
    }

    // Tear down storm + healthy clients and verify post-storm recovery
    for (auto& c : storm) {
        c->disconnect();
    }
    for (auto& c : healthy) {
        c->disconnect();
    }
    TEST_ASSERT(wait_for([&] { return server.active_sessions().empty(); },
                         std::chrono::milliseconds{2000}),
                "All sessions should drain after disconnect");

    mllp_client_config rcfg;
    rcfg.host = "127.0.0.1";
    rcfg.port = kPort;
    rcfg.connect_timeout = std::chrono::milliseconds{1000};
    rcfg.io_timeout = std::chrono::milliseconds{2000};
    mllp_client recovery(rcfg);
    TEST_ASSERT(recovery.connect().has_value(), "Recovery client should connect post-storm");
    TEST_ASSERT(recovery.send(mllp_message::from_string(sample_hl7_adt(999))).has_value(),
                "Recovery client should receive ACK post-storm");

    recovery.disconnect();
    server.stop(true, std::chrono::seconds{5});
    return true;
}

// =============================================================================
// 2. Idle timeout reaping vs active client keepalive
// =============================================================================
bool test_mllp_idle_timeout_reaping() {
    constexpr uint16_t kPort = 13602;

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.max_connections = 8;
    scfg.idle_timeout = std::chrono::seconds{1};

    mllp_server server(scfg);
    server.set_message_handler(make_ack_handler);

    TEST_ASSERT(server.start().has_value(), "Server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    // Idle client: connects and never sends
    mllp_client_config icfg;
    icfg.host = "127.0.0.1";
    icfg.port = kPort;
    icfg.connect_timeout = std::chrono::milliseconds{1000};
    mllp_client idle_cli(icfg);
    TEST_ASSERT(idle_cli.connect().has_value(), "Idle client should connect");

    // Active client: sends periodically faster than 1s idle_timeout
    mllp_client_config acfg;
    acfg.host = "127.0.0.1";
    acfg.port = kPort;
    acfg.connect_timeout = std::chrono::milliseconds{1000};
    acfg.io_timeout = std::chrono::milliseconds{2000};
    mllp_client active_cli(acfg);
    TEST_ASSERT(active_cli.connect().has_value(), "Active client should connect");

    TEST_ASSERT(wait_for([&] { return server.active_sessions().size() == 2; },
                         std::chrono::milliseconds{1000}),
                "Both clients should be registered");

    // Keep active client alive across ~1.6s while idle client exceeds 1s timeout
    for (int i = 0; i < 4; ++i) {
        auto res = active_cli.send(mllp_message::from_string(sample_hl7_adt(200 + i)));
        TEST_ASSERT(res.has_value(), "Active client should stay alive and receive ACK");
        std::this_thread::sleep_for(std::chrono::milliseconds{400});
    }

    TEST_ASSERT(wait_for([&] { return server.active_sessions().size() == 1; },
                         std::chrono::milliseconds{2000}),
                "Idle session should be reaped while active session stays open");

    // Active client should still succeed after idle client was reaped
    TEST_ASSERT(active_cli.send(mllp_message::from_string(sample_hl7_adt(299))).has_value(),
                "Active client should continue working after idle reap");

    idle_cli.disconnect();
    active_cli.disconnect();
    server.stop(true, std::chrono::seconds{5});
    return true;
}

// =============================================================================
// 3. Oversized frame rejection (max_message_size)
// =============================================================================
bool test_mllp_oversized_frame_rejection() {
#if defined(_WIN32)
    std::cout << "  (skipped raw socket oversized frame test on Windows)" << std::endl;
    return true;
#else
    constexpr uint16_t kPort = 13603;

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.max_connections = 8;
    scfg.idle_timeout = std::chrono::seconds{5};
    scfg.max_message_size = 512;

    mllp_server server(scfg);
    server.set_message_handler(make_ack_handler);

    std::atomic<bool> got_too_large{false};
    server.set_error_handler([&](mllp_error err,
                                 const std::optional<mllp_session_info>& /*sess*/,
                                 std::string_view /*details*/) {
        if (err == mllp_error::message_too_large) {
            got_too_large.store(true, std::memory_order_release);
        }
    });

    TEST_ASSERT(server.start().has_value(), "Server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    int raw_fd = connect_raw_loopback(kPort);
    TEST_ASSERT(raw_fd >= 0, "Raw socket should connect");

    // Send VT + 1024 bytes without FS+CR terminator (> 512B max_message_size)
    std::string payload;
    payload.push_back(MLLP_START_BYTE);
    payload.append(1024, 'A');
    ssize_t sent = ::send(raw_fd, payload.data(), payload.size(), 0);
    TEST_ASSERT(sent == static_cast<ssize_t>(payload.size()),
                "Oversized payload should be sent");

    TEST_ASSERT(wait_for([&] { return got_too_large.load(std::memory_order_acquire); },
                         std::chrono::milliseconds{2000}),
                "Server should report mllp_error::message_too_large");
    TEST_ASSERT(server.statistics().protocol_errors >= 1,
                "Protocol errors counter should increment on oversized frame");

    ::close(raw_fd);

    // Healthy client should still be served cleanly
    mllp_client_config ccfg;
    ccfg.host = "127.0.0.1";
    ccfg.port = kPort;
    ccfg.connect_timeout = std::chrono::milliseconds{1000};
    ccfg.io_timeout = std::chrono::milliseconds{2000};
    mllp_client healthy(ccfg);
    TEST_ASSERT(healthy.connect().has_value(), "Healthy client should connect");
    TEST_ASSERT(healthy.send(mllp_message::from_string(sample_hl7_adt(301))).has_value(),
                "Healthy client should succeed after oversized peer eviction");

    healthy.disconnect();
    server.stop(true, std::chrono::seconds{5});
    return true;
#endif
}

// =============================================================================
// 4. Malformed garbage prefix + fragmented MLLP frame recovery
// =============================================================================
bool test_mllp_malformed_and_fragmented_recovery() {
#if defined(_WIN32)
    std::cout << "  (skipped raw socket malformed frame test on Windows)" << std::endl;
    return true;
#else
    constexpr uint16_t kPort = 13604;

    mllp_server_config scfg;
    scfg.bind_address = "127.0.0.1";
    scfg.port = kPort;
    scfg.max_connections = 8;
    scfg.idle_timeout = std::chrono::seconds{5};

    mllp_server server(scfg);
    std::atomic<int> handled{0};
    server.set_message_handler([&](const mllp_message& msg,
                                   const mllp_session_info& sess) {
        handled.fetch_add(1, std::memory_order_acq_rel);
        return make_ack_handler(msg, sess);
    });

    TEST_ASSERT(server.start().has_value(), "Server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    int raw_fd = connect_raw_loopback(kPort);
    TEST_ASSERT(raw_fd >= 0, "Raw socket should connect");

    // Send garbage bytes without VT start marker
    const std::string garbage = "GARBAGE_PREFIX_NO_VT_MARKER";
    TEST_ASSERT(::send(raw_fd, garbage.data(), garbage.size(), 0) ==
                    static_cast<ssize_t>(garbage.size()),
                "Garbage prefix should send");
    std::this_thread::sleep_for(std::chrono::milliseconds{30});

    // Follow with a valid MLLP frame split across two TCP writes
    const std::string hl7 = sample_hl7_adt(401);
    std::string frame;
    frame.push_back(MLLP_START_BYTE);
    frame.append(hl7);
    frame.push_back(MLLP_END_BYTE);
    frame.push_back(MLLP_CARRIAGE_RETURN);

    const size_t split = frame.size() / 2;
    TEST_ASSERT(::send(raw_fd, frame.data(), split, 0) == static_cast<ssize_t>(split),
                "First fragment should send");
    std::this_thread::sleep_for(std::chrono::milliseconds{30});
    TEST_ASSERT(::send(raw_fd, frame.data() + split, frame.size() - split, 0) ==
                    static_cast<ssize_t>(frame.size() - split),
                "Second fragment should send");

    TEST_ASSERT(wait_for([&] { return handled.load(std::memory_order_acquire) == 1; },
                         std::chrono::milliseconds{2000}),
                "Server should recover from garbage prefix and reassemble fragmented frame");

    ::close(raw_fd);
    server.stop(true, std::chrono::seconds{5});
    return true;
#endif
}

// =============================================================================
// 5. Per-IP rate_limiter flood isolation
// =============================================================================
bool test_rate_limiter_per_ip_flood_isolation() {
    security::rate_limit_config rcfg;
    rcfg.enabled = true;
    rcfg.algorithm = security::rate_limit_algorithm::sliding_window;
    rcfg.per_ip_limit.enabled = true;
    rcfg.per_ip_limit.max_requests = 5;
    rcfg.per_ip_limit.window_duration = std::chrono::seconds{2};
    rcfg.global_limit.enabled = false;
    rcfg.per_app_limit.enabled = false;

    security::rate_limiter limiter(rcfg);

    int attacker_allowed = 0;
    int attacker_denied = 0;
    for (int i = 0; i < 20; ++i) {
        auto res = limiter.check_request("10.0.0.99", "ROGUE_APP");
        if (res.allowed) {
            ++attacker_allowed;
        } else {
            ++attacker_denied;
        }
    }

    TEST_ASSERT(attacker_allowed == 5,
                "Attacker IP should only be allowed up to per_ip max_requests (5)");
    TEST_ASSERT(attacker_denied == 15,
                "Excess attacker requests should be denied (15)");

    // Healthy peer IP must remain completely unaffected during attacker flood
    for (int i = 0; i < 5; ++i) {
        auto res = limiter.check_request("10.0.0.10", "HEALTHY_RIS");
        TEST_ASSERT(res.allowed, "Healthy IP must not be throttled by attacker flood");
    }

    return true;
}

// =============================================================================
// 6. Unreachable pool: no mutex deadlock across connect() & fast teardown
// =============================================================================
bool test_mllp_pool_unreachable_no_deadlock_fast_shutdown() {
#if defined(_WIN32)
    return true;
#else
    // Reserve an unused loopback port and close it immediately
    int probe_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT(probe_fd >= 0, "Failed to open probe socket");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    TEST_ASSERT(::bind(probe_fd, reinterpret_cast<sockaddr*>(&addr),
                       sizeof(addr)) == 0,
                "Failed to bind ephemeral probe socket");
    socklen_t len = sizeof(addr);
    TEST_ASSERT(::getsockname(probe_fd, reinterpret_cast<sockaddr*>(&addr),
                              &len) == 0,
                "Failed to query probe port");
    uint16_t unused_port = ntohs(addr.sin_port);
    ::close(probe_fd);

    mllp_pool_config pool_cfg;
    pool_cfg.client_config.host = "127.0.0.1";
    pool_cfg.client_config.port = unused_port;
    pool_cfg.client_config.connect_timeout = std::chrono::milliseconds{100};
    pool_cfg.client_config.io_timeout = std::chrono::milliseconds{100};
    pool_cfg.min_connections = 3;
    pool_cfg.max_connections = 4;
    pool_cfg.health_check_interval = std::chrono::seconds{30};

    auto start = std::chrono::steady_clock::now();
    {
        mllp_connection_pool pool(pool_cfg);

        // Concurrent statistics + send against unreachable backend must not deadlock
        std::atomic<int> stats_reads{0};
        std::thread reader([&]() {
            for (int i = 0; i < 10; ++i) {
                auto st = pool.statistics();
                (void)st;
                stats_reads.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds{5});
            }
        });

        auto send_res = pool.send(mllp_message::from_string(sample_hl7_adt(1)));
        TEST_ASSERT(!send_res.has_value(),
                    "Send to unreachable server should fail cleanly");
        reader.join();
        TEST_ASSERT(stats_reads.load() == 10,
                    "Statistics reads should complete without blocking");
    }
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    TEST_ASSERT(elapsed < std::chrono::milliseconds{3000},
                "Pool destruction should interrupt health_check_interval wait");

    return true;
#endif
}

// =============================================================================
// 7. Concurrent close_session() during active session I/O (no UAF / TSan race)
// =============================================================================
bool test_mllp_concurrent_close_session_no_uaf() {
#if defined(_WIN32)
    return true;
#else
    constexpr uint16_t kPort = 13606;

    mllp_server_config cfg;
    cfg.port = kPort;
    cfg.bind_address = "127.0.0.1";
    cfg.max_connections = 16;
    cfg.idle_timeout = std::chrono::seconds{5};

    mllp_server server(cfg);
    server.set_message_handler(make_ack_handler);
    TEST_ASSERT(server.start().has_value(),
                "Concurrent close_session server should start");

    std::atomic<bool> stop_closer{false};
    std::thread closer([&]() {
        while (!stop_closer.load(std::memory_order_acquire)) {
            auto active = server.active_sessions();
            for (const auto& s : active) {
                server.close_session(s.session_id, false);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{5});
        }
    });

    std::vector<std::thread> clients;
    for (int i = 0; i < 4; ++i) {
        clients.emplace_back([i]() {
            for (int iter = 0; iter < 5; ++iter) {
                mllp_client_config ccfg;
                ccfg.host = "127.0.0.1";
                ccfg.port = kPort;
                ccfg.connect_timeout = std::chrono::milliseconds{500};
                ccfg.io_timeout = std::chrono::milliseconds{500};
                ccfg.retry_count = 0;
                mllp_client client(ccfg);
                if (client.connect()) {
                    (void)client.send(
                        mllp_message::from_string(sample_hl7_adt(i * 10 + iter)));
                    client.disconnect(false);
                }
            }
        });
    }

    for (auto& t : clients) {
        t.join();
    }
    stop_closer.store(true, std::memory_order_release);
    closer.join();
    server.stop(true);
    return true;
#endif
}

// =============================================================================
// 8. Large payload + split FS/CR delimiter + pipelined multi-frame cursor test
// =============================================================================
bool test_mllp_large_and_split_delimiter_framing() {
#if defined(_WIN32)
    return true;
#else
    constexpr uint16_t kPort = 13607;

    mllp_server_config cfg;
    cfg.port = kPort;
    cfg.bind_address = "127.0.0.1";
    cfg.max_message_size = 256 * 1024;
    cfg.idle_timeout = std::chrono::seconds{5};

    std::mutex recv_mutex;
    std::vector<std::string> received;

    mllp_server server(cfg);
    server.set_message_handler(
        [&](const mllp_message& msg, const mllp_session_info&) {
            std::lock_guard lock(recv_mutex);
            received.push_back(msg.to_string());
            return std::optional<mllp_message>{};
        });
    TEST_ASSERT(server.start().has_value(),
                "Large framing server should start");

    int fd = connect_raw_loopback(kPort);
    TEST_ASSERT(fd >= 0, "Failed to connect raw client for large frame test");

    // Payload > 32 KB with stray 0x1c NOT followed by 0x0d inside body
    std::string body1(36000, 'X');
    body1[1000] = static_cast<char>(MLLP_END_BYTE);
    body1[1001] = 'A';
    const std::string body2 = sample_hl7_adt(42);

    std::string part1;
    part1.push_back(MLLP_START_BYTE);
    part1 += body1;
    part1.push_back(MLLP_END_BYTE);  // Split right between FS and CR

    std::string part2;
    part2.push_back(MLLP_CARRIAGE_RETURN);
    part2.push_back(MLLP_START_BYTE);
    part2 += body2;
    part2.push_back(MLLP_END_BYTE);
    part2.push_back(MLLP_CARRIAGE_RETURN);

    ssize_t s1 = ::send(fd, part1.data(), part1.size(), 0);
    TEST_ASSERT(s1 == static_cast<ssize_t>(part1.size()),
                "First split frame send should succeed");
    std::this_thread::sleep_for(std::chrono::milliseconds{25});
    ssize_t s2 = ::send(fd, part2.data(), part2.size(), 0);
    TEST_ASSERT(s2 == static_cast<ssize_t>(part2.size()),
                "Second split+pipelined send should succeed");

    TEST_ASSERT(wait_for([&]() {
        std::lock_guard lock(recv_mutex);
        return received.size() == 2;
    }, std::chrono::milliseconds{3000}), "Should receive both frames cleanly");

    {
        std::lock_guard lock(recv_mutex);
        TEST_ASSERT(received[0] == body1, "Large message content must match");
        TEST_ASSERT(received[1] == body2, "Pipelined second message must match");
    }

    ::close(fd);
    server.stop(true);
    return true;
#endif
}

// =============================================================================
// 9. Message handler exception isolation (std::bad_alloc / std::exception)
// =============================================================================
bool test_mllp_handler_exception_isolation() {
#if defined(_WIN32)
    return true;
#else
    constexpr uint16_t kPort = 13608;

    mllp_server_config cfg;
    cfg.port = kPort;
    cfg.bind_address = "127.0.0.1";
    cfg.max_connections = 8;
    cfg.idle_timeout = std::chrono::seconds{5};

    std::atomic<int> call_count{0};
    std::atomic<bool> saw_bad_alloc_error{false};
    std::atomic<bool> saw_runtime_error{false};

    mllp_server server(cfg);
    server.set_message_handler(
        [&](const mllp_message& msg, const mllp_session_info& sess) {
            const int n = call_count.fetch_add(1, std::memory_order_acq_rel);
            if (n == 0) {
                throw std::bad_alloc();
            }
            if (n == 1) {
                throw std::runtime_error("simulated handler failure");
            }
            return make_ack_handler(msg, sess);
        });

    server.set_error_handler([&](mllp_error err,
                                 const std::optional<mllp_session_info>& /*sess*/,
                                 std::string_view details) {
        if (err == mllp_error::message_too_large) {
            saw_bad_alloc_error.store(true, std::memory_order_release);
        } else if (err == mllp_error::invalid_frame &&
                   details.find("simulated handler failure") != std::string_view::npos) {
            saw_runtime_error.store(true, std::memory_order_release);
        }
    });

    TEST_ASSERT(server.start().has_value(),
                "Exception isolation server should start");
    TEST_ASSERT(wait_for([&] { return server.is_running(); },
                         std::chrono::milliseconds{1000}),
                "Server should be running");

    // Send two frames that trigger bad_alloc and runtime_error on one raw session
    int raw_fd = connect_raw_loopback(kPort);
    TEST_ASSERT(raw_fd >= 0, "Raw socket should connect");

    auto send_frame = [&](int seq) {
        const auto framed = mllp_message::from_string(sample_hl7_adt(seq)).frame();
        return ::send(raw_fd, framed.data(), framed.size(), 0) ==
               static_cast<ssize_t>(framed.size());
    };

    TEST_ASSERT(send_frame(1), "First frame should send");
    TEST_ASSERT(wait_for([&] { return saw_bad_alloc_error.load(std::memory_order_acquire); },
                         std::chrono::milliseconds{2000}),
                "Server should catch std::bad_alloc without terminating");

    TEST_ASSERT(send_frame(2), "Second frame should send on surviving session");
    TEST_ASSERT(wait_for([&] { return saw_runtime_error.load(std::memory_order_acquire); },
                         std::chrono::milliseconds{2000}),
                "Server should catch std::exception without terminating");

    // Third message on a client connection must still succeed and receive ACK
    mllp_client_config ccfg;
    ccfg.host = "127.0.0.1";
    ccfg.port = kPort;
    ccfg.connect_timeout = std::chrono::milliseconds{1000};
    ccfg.io_timeout = std::chrono::milliseconds{2000};
    mllp_client client(ccfg);
    TEST_ASSERT(client.connect().has_value(), "Healthy client should connect");
    auto ack = client.send(mllp_message::from_string(sample_hl7_adt(3)));
    TEST_ASSERT(ack.has_value(),
                "Server should remain healthy and return ACK after handler exceptions");
    TEST_ASSERT(server.statistics().protocol_errors >= 2,
                "Protocol errors counter should reflect caught handler exceptions");

    client.disconnect();
    ::close(raw_fd);
    server.stop(true);
    return true;
#endif
}

}  // namespace pacs::bridge::mllp::test

int main() {
    using namespace pacs::bridge::mllp::test;

    int passed = 0;
    int failed = 0;

    std::cout << "=== MLLP Resilience Tests ===" << std::endl;
    RUN_TEST(test_mllp_connection_storm_max_connections);
    RUN_TEST(test_mllp_idle_timeout_reaping);
    RUN_TEST(test_mllp_oversized_frame_rejection);
    RUN_TEST(test_mllp_malformed_and_fragmented_recovery);
    RUN_TEST(test_rate_limiter_per_ip_flood_isolation);
    RUN_TEST(test_mllp_pool_unreachable_no_deadlock_fast_shutdown);
    RUN_TEST(test_mllp_concurrent_close_session_no_uaf);
    RUN_TEST(test_mllp_large_and_split_delimiter_framing);
    RUN_TEST(test_mllp_handler_exception_isolation);

    std::cout << "\nResults: " << passed << " passed, " << failed << " failed"
              << std::endl;
    return failed == 0 ? 0 : 1;
}
