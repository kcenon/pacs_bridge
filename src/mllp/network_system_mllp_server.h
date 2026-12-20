#ifndef PACS_BRIDGE_MLLP_NETWORK_SYSTEM_MLLP_SERVER_H
#define PACS_BRIDGE_MLLP_NETWORK_SYSTEM_MLLP_SERVER_H

/**
 * @file network_system_mllp_server.h
 * @brief network_system-based implementation of MLLP network adapter
 *
 * Provides concrete implementations of mllp_session and mllp_server_adapter
 * using kcenon ecosystem's network_system v1.0.0 tcp_facade and i_session.
 *
 * This implementation bridges the async callback model of network_system
 * with the synchronous receive() interface of mllp_session, using a
 * producer-consumer pattern with mutex + condition_variable.
 *
 * Only available when building with kcenon ecosystem dependencies
 * (BRIDGE_STANDALONE_BUILD=OFF).
 *
 * @see https://github.com/kcenon/pacs_bridge/issues/279
 */

#ifndef PACS_BRIDGE_STANDALONE_BUILD

#include "pacs/bridge/mllp/mllp_network_adapter.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

namespace kcenon::network::interfaces {
class i_protocol_server;
class i_session;
}  // namespace kcenon::network::interfaces

namespace pacs::bridge::mllp {

// =============================================================================
// network_system Session Implementation
// =============================================================================

/**
 * @brief network_system-based implementation of mllp_session
 *
 * Wraps an i_session from kcenon's network_system. Bridges the async receive
 * callback into a synchronous receive() call using a producer-consumer buffer
 * pattern.
 */
class network_system_session : public mllp_session {
public:
    network_system_session(
        std::shared_ptr<kcenon::network::interfaces::i_session> session,
        uint64_t session_id,
        std::string remote_addr,
        uint16_t remote_port,
        std::shared_ptr<std::atomic<size_t>> active_count);

    ~network_system_session() override;

    // Implement mllp_session interface
    [[nodiscard]] std::expected<std::vector<uint8_t>, network_error>
    receive(size_t max_bytes, std::chrono::milliseconds timeout) override;

    [[nodiscard]] std::expected<size_t, network_error>
    receive_into(std::span<uint8_t> buffer,
                 std::chrono::milliseconds timeout) override;

    [[nodiscard]] std::expected<size_t, network_error>
    send(std::span<const uint8_t> data) override;

    void close() override;

    [[nodiscard]] bool is_open() const noexcept override;

    [[nodiscard]] session_stats get_stats() const noexcept override;

    [[nodiscard]] std::string remote_address() const noexcept override;

    [[nodiscard]] uint16_t remote_port() const noexcept override;

    [[nodiscard]] uint64_t session_id() const noexcept override;

private:
    std::shared_ptr<kcenon::network::interfaces::i_session> session_;
    uint64_t session_id_;
    std::string remote_addr_;
    uint16_t remote_port_;

    // Producer-consumer buffer for async -> sync bridging
    mutable std::mutex buffer_mutex_;
    std::condition_variable buffer_cv_;
    std::vector<uint8_t> receive_buffer_;

    std::atomic<bool> closed_{false};

    // Statistics (lock-free atomics)
    std::chrono::system_clock::time_point connected_at_{};
    std::atomic<size_t> bytes_received_{0};
    std::atomic<size_t> bytes_sent_{0};
    std::atomic<size_t> messages_received_{0};
    std::atomic<size_t> messages_sent_{0};
    std::atomic<int64_t> last_activity_ns_{0};

    // Shared active session counter (decremented in destructor)
    std::shared_ptr<std::atomic<size_t>> active_count_;
};

// =============================================================================
// network_system Server Adapter Implementation
// =============================================================================

/**
 * @brief network_system-based implementation of mllp_server_adapter
 *
 * Delegates TCP listening and session lifecycle to kcenon::network::facade::tcp_facade.
 */
class network_system_mllp_server : public mllp_server_adapter {
public:
    explicit network_system_mllp_server(const server_config& config);

    ~network_system_mllp_server() override;

    // Implement mllp_server_adapter interface
    [[nodiscard]] std::expected<void, network_error> start() override;

    void stop(bool wait_for_connections = true) override;

    [[nodiscard]] bool is_running() const noexcept override;

    [[nodiscard]] uint16_t port() const noexcept override;

    void on_connection(on_connection_callback callback) override;

    [[nodiscard]] size_t active_session_count() const noexcept override;

private:
    std::shared_ptr<kcenon::network::interfaces::i_protocol_server> server_;
    server_config config_;
    on_connection_callback connection_callback_;
    std::atomic<bool> running_{false};
    std::shared_ptr<std::atomic<size_t>> active_sessions_;
    std::atomic<uint64_t> next_session_id_{1};
};

}  // namespace pacs::bridge::mllp

#endif  // PACS_BRIDGE_STANDALONE_BUILD
#endif  // PACS_BRIDGE_MLLP_NETWORK_SYSTEM_MLLP_SERVER_H
