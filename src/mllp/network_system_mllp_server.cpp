/**
 * @file network_system_mllp_server.cpp
 * @brief Implementation of network_system-based MLLP network adapter
 *
 * Bridges kcenon ecosystem's network_system v1.0.0 tcp_facade with the
 * synchronous mllp_session interface using producer-consumer buffering.
 *
 * @see network_system_mllp_server.h
 * @see https://github.com/kcenon/pacs_bridge/issues/279
 */

#ifndef PACS_BRIDGE_STANDALONE_BUILD

#include "network_system_mllp_server.h"

#include <kcenon/network/facade/tcp_facade.h>
#include <kcenon/network/interfaces/i_protocol_server.h>
#include <kcenon/network/interfaces/i_session.h>

#include <algorithm>
#include <cstring>

namespace pacs::bridge::mllp {

// =============================================================================
// network_system_session Implementation
// =============================================================================

network_system_session::network_system_session(
    std::shared_ptr<kcenon::network::interfaces::i_session> session,
    uint64_t session_id,
    std::string remote_addr,
    uint16_t remote_port,
    std::shared_ptr<std::atomic<size_t>> active_count)
    : session_(std::move(session))
    , session_id_(session_id)
    , remote_addr_(std::move(remote_addr))
    , remote_port_(remote_port)
    , connected_at_(std::chrono::system_clock::now())
    , last_activity_ns_(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              connected_at_.time_since_epoch())
              .count())
    , active_count_(std::move(active_count))
{

    // Bridge async callbacks -> synchronous receive buffer.
    if (session_) {
        session_->set_receive_callback(
            [this](const std::vector<uint8_t>& data) {
                std::lock_guard lock(buffer_mutex_);
                if (!closed_.load(std::memory_order_relaxed)) {
                    receive_buffer_.insert(
                        receive_buffer_.end(), data.begin(), data.end());
                    buffer_cv_.notify_one();
                }
            });

        session_->set_disconnection_callback(
            [this](const std::string& /*session_id*/) {
                closed_.store(true, std::memory_order_release);
                std::lock_guard lock(buffer_mutex_);
                buffer_cv_.notify_all();
            });

        session_->set_error_callback(
            [this](std::error_code /*ec*/) {
                closed_.store(true, std::memory_order_release);
                std::lock_guard lock(buffer_mutex_);
                buffer_cv_.notify_all();
            });
    }
}

network_system_session::~network_system_session() {
    close();
    if (active_count_) {
        active_count_->fetch_sub(1, std::memory_order_relaxed);
    }
}

std::expected<std::vector<uint8_t>, network_error>
network_system_session::receive(size_t max_bytes,
                                std::chrono::milliseconds timeout) {
    std::vector<uint8_t> result(max_bytes);
    auto count = receive_into(result, timeout);
    if (!count) {
        return std::unexpected(count.error());
    }
    result.resize(*count);
    return result;
}

std::expected<size_t, network_error>
network_system_session::receive_into(std::span<uint8_t> buffer,
                                     std::chrono::milliseconds timeout) {
    std::unique_lock lock(buffer_mutex_);

    auto deadline = std::chrono::steady_clock::now() + timeout;

    while (receive_buffer_.empty()) {
        if (closed_.load(std::memory_order_acquire)) {
            return std::unexpected(network_error::connection_closed);
        }

        if (buffer_cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            if (receive_buffer_.empty()) {
                return std::unexpected(network_error::timeout);
            }
            break;
        }
    }

    if (receive_buffer_.empty()) {
        return std::unexpected(network_error::connection_closed);
    }

    if (buffer.empty()) {
        return size_t{0};
    }

    size_t to_read = std::min(buffer.size(), receive_buffer_.size());
    std::memcpy(buffer.data(), receive_buffer_.data(), to_read);
    if (to_read == receive_buffer_.size()) {
        receive_buffer_.clear();
    } else {
        receive_buffer_.erase(
            receive_buffer_.begin(),
            receive_buffer_.begin() + static_cast<ptrdiff_t>(to_read));
    }

    bytes_received_.fetch_add(to_read, std::memory_order_relaxed);
    messages_received_.fetch_add(1, std::memory_order_relaxed);
    auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
    last_activity_ns_.store(now_ns, std::memory_order_relaxed);

    return to_read;
}

std::expected<size_t, network_error>
network_system_session::send(std::span<const uint8_t> data) {
    if (closed_.load(std::memory_order_acquire) || !session_ ||
        !session_->is_connected()) {
        return std::unexpected(network_error::connection_closed);
    }

    std::vector<uint8_t> buffer(data.begin(), data.end());
    size_t bytes = buffer.size();
    auto res = session_->send(std::move(buffer));
    if (!res.is_ok()) {
        return std::unexpected(network_error::socket_error);
    }

    bytes_sent_.fetch_add(bytes, std::memory_order_relaxed);
    messages_sent_.fetch_add(1, std::memory_order_relaxed);
    auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
    last_activity_ns_.store(now_ns, std::memory_order_relaxed);

    return bytes;
}

void network_system_session::close() {
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true)) {
        return;
    }

    if (session_) {
        session_->set_receive_callback(nullptr);
        session_->set_disconnection_callback(nullptr);
        session_->set_error_callback(nullptr);
        session_->close();
    }

    std::lock_guard lock(buffer_mutex_);
    buffer_cv_.notify_all();
}

bool network_system_session::is_open() const noexcept {
    return !closed_.load(std::memory_order_acquire);
}

session_stats network_system_session::get_stats() const noexcept {
    session_stats s;
    s.bytes_received = bytes_received_.load(std::memory_order_relaxed);
    s.bytes_sent = bytes_sent_.load(std::memory_order_relaxed);
    s.messages_received = messages_received_.load(std::memory_order_relaxed);
    s.messages_sent = messages_sent_.load(std::memory_order_relaxed);
    s.connected_at = connected_at_;
    s.last_activity = std::chrono::system_clock::time_point(
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::nanoseconds(
                last_activity_ns_.load(std::memory_order_relaxed))));
    return s;
}

std::string network_system_session::remote_address() const noexcept {
    return remote_addr_;
}

uint16_t network_system_session::remote_port() const noexcept {
    return remote_port_;
}

uint64_t network_system_session::session_id() const noexcept {
    return session_id_;
}

// =============================================================================
// network_system_mllp_server Implementation
// =============================================================================

network_system_mllp_server::network_system_mllp_server(
    const server_config& config)
    : config_(config)
    , active_sessions_(std::make_shared<std::atomic<size_t>>(0))
{}

network_system_mllp_server::~network_system_mllp_server() {
    stop(false);
}

std::expected<void, network_error> network_system_mllp_server::start() {
    if (running_.load()) {
        return std::unexpected(network_error::invalid_config);
    }

    if (!config_.is_valid()) {
        return std::unexpected(network_error::invalid_config);
    }

    kcenon::network::facade::tcp_server_config tcp_cfg{};
    tcp_cfg.server_id = "mllp_network_system";
    tcp_cfg.bind_address =
        config_.bind_address.empty() ? "0.0.0.0" : config_.bind_address;
    tcp_cfg.port = config_.port;
    tcp_cfg.keep_alive = config_.keep_alive;

    auto server_res = kcenon::network::facade::tcp_facade::create_server(tcp_cfg);
    if (!server_res.is_ok()) {
        return std::unexpected(network_error::socket_error);
    }
    server_ = std::move(server_res.value());

    server_->set_connection_callback(
        [this](std::shared_ptr<kcenon::network::interfaces::i_session> session) {
            if (!running_.load(std::memory_order_acquire) || !session) {
                return;
            }
            uint64_t sid = next_session_id_.fetch_add(1);
            std::string remote_addr = session->id();
            uint16_t remote_port = 0;

            auto mllp_sess = std::make_unique<network_system_session>(
                std::move(session), sid, std::move(remote_addr), remote_port,
                active_sessions_);

            active_sessions_->fetch_add(1, std::memory_order_relaxed);
            if (connection_callback_) {
                connection_callback_(std::move(mllp_sess));
            }
        });

    auto start_res = server_->start(config_.port);
    if (!start_res.is_ok()) {
        server_.reset();
        return std::unexpected(network_error::bind_failed);
    }

    running_.store(true, std::memory_order_release);
    return {};
}

void network_system_mllp_server::stop(bool /*wait_for_connections*/) {
    if (!running_.exchange(false)) {
        return;
    }

    if (server_) {
        (void)server_->stop();
        server_.reset();
    }
}

bool network_system_mllp_server::is_running() const noexcept {
    return running_.load();
}

uint16_t network_system_mllp_server::port() const noexcept {
    return config_.port;
}

void network_system_mllp_server::on_connection(
    on_connection_callback callback) {
    connection_callback_ = std::move(callback);
}

size_t network_system_mllp_server::active_session_count() const noexcept {
    return active_sessions_->load(std::memory_order_relaxed);
}

}  // namespace pacs::bridge::mllp

#endif  // PACS_BRIDGE_STANDALONE_BUILD
