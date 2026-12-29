/**
 * @file mllp_server.cpp
 * @brief MLLP server implementation for HL7 message reception
 *
 * Provides a TCP server implementation for the Minimal Lower Layer Protocol (MLLP)
 * used in healthcare message exchange. Supports concurrent connections, optional
 * TLS encryption, and comprehensive statistics tracking.
 *
 * This implementation delegates network operations to mllp_network_adapter,
 * focusing on MLLP protocol handling and message processing.
 *
 * @see include/pacs/bridge/mllp/mllp_server.h
 * @see https://github.com/kcenon/pacs_bridge/issues/278
 */

#include "pacs/bridge/mllp/mllp_server.h"

#include "pacs/bridge/mllp/mllp_network_adapter.h"
#include "pacs/bridge/monitoring/bridge_metrics.h"
#include "pacs/bridge/performance/object_pool.h"
#include "pacs/bridge/tracing/trace_manager.h"

// Include network adapters
#include "bsd_mllp_server.h"

#ifdef PACS_BRIDGE_HAS_OPENSSL
#include "tls_mllp_server.h"
#endif

#ifndef PACS_BRIDGE_STANDALONE_BUILD
#include "network_system_mllp_server.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <future>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace pacs::bridge::mllp {

// =============================================================================
// IExecutor Job Implementations (when available)
// =============================================================================

#ifndef PACS_BRIDGE_STANDALONE_BUILD

/**
 * @brief Job implementation for session handling
 *
 * Wraps a session processing task for execution via IExecutor.
 */
class mllp_session_job : public kcenon::common::interfaces::IJob {
public:
    explicit mllp_session_job(std::function<void()> handler)
        : handler_(std::move(handler)) {}

    kcenon::common::VoidResult execute() override {
        if (handler_) {
            handler_();
        }
        return std::monostate{};
    }

    std::string get_name() const override { return "mllp_session"; }

private:
    std::function<void()> handler_;
};

#endif  // PACS_BRIDGE_STANDALONE_BUILD

// =============================================================================
// Session Wrapper
// =============================================================================

/**
 * @brief Wrapper for mllp_session with additional MLLP-specific state
 *
 * Manages the receive buffer and per-session statistics for MLLP processing.
 * The underlying network I/O is delegated to mllp_session.
 */
struct session_wrapper {
    uint64_t id = 0;
    std::unique_ptr<mllp_session> session;

    // Receive buffer and O(N) MLLP framing cursor state
    std::vector<uint8_t> receive_buffer;
    size_t consume_pos = 0;
    size_t frame_start_pos = 0;
    size_t scan_pos = 0;
    bool frame_started = false;
    static constexpr size_t INITIAL_BUFFER_SIZE = 4096;

    // Per-session MLLP statistics
    std::atomic<size_t> messages_received{0};
    std::atomic<size_t> messages_sent{0};

    explicit session_wrapper(std::unique_ptr<mllp_session> sess)
        : id(sess ? sess->session_id() : 0), session(std::move(sess)) {
        receive_buffer.reserve(INITIAL_BUFFER_SIZE);
    }

    [[nodiscard]] mllp_session_info to_session_info() const {
        mllp_session_info info;
        info.session_id = id;
        if (session) {
            info.remote_address = session->remote_address();
            info.remote_port = session->remote_port();
            auto stats = session->get_stats();
            info.connected_at = stats.connected_at;
            info.bytes_received = stats.bytes_received;
            info.bytes_sent = stats.bytes_sent;
        }
        info.messages_received = messages_received.load(std::memory_order_relaxed);
        info.messages_sent = messages_sent.load(std::memory_order_relaxed);
        return info;
    }
};

// =============================================================================
// MLLP Server Implementation
// =============================================================================

/**
 * @brief Private implementation of mllp_server
 *
 * Uses PIMPL idiom to hide implementation details. Delegates network
 * operations to mllp_server_adapter while handling MLLP protocol logic.
 */
class mllp_server::impl {
public:
    explicit impl(const mllp_server_config& config)
        : config_(config), buffer_pool_(make_pool_config()) {}

    ~impl() { stop_internal(true, std::chrono::seconds{5}); }

    // Non-copyable
    impl(const impl&) = delete;
    impl& operator=(const impl&) = delete;

    // =========================================================================
    // Server Lifecycle
    // =========================================================================

    [[nodiscard]] std::expected<void, mllp_error> start() {
        std::lock_guard lock(state_mutex_);

        if (running_) {
            return std::unexpected(mllp_error::already_running);
        }

        if (!config_.is_valid()) {
            return std::unexpected(mllp_error::invalid_configuration);
        }

        // Create appropriate server adapter based on TLS configuration
        if (auto result = create_server_adapter(); !result) {
            return result;
        }

        // Set connection callback
        server_adapter_->on_connection(
            [this](std::unique_ptr<mllp_session> session) {
                handle_new_connection(std::move(session));
            });

        // Start the server adapter
        auto start_result = server_adapter_->start();
        if (!start_result) {
            server_adapter_.reset();
            return std::unexpected(mllp_error::socket_error);
        }

        running_ = true;
        stop_requested_.store(false, std::memory_order_release);

        // Update statistics
        started_at_ = std::chrono::system_clock::now();

        return {};
    }

    void stop_internal(bool wait_for_connections, std::chrono::seconds timeout) {
        (void)timeout;
        {
            std::lock_guard lock(state_mutex_);
            if (!running_) {
                return;
            }
            stop_requested_.store(true, std::memory_order_release);
        }

        // Stop the server adapter (stops accepting new connections)
        if (server_adapter_) {
            server_adapter_->stop(wait_for_connections);
        }

        // Close all sessions to unblock any poll() calls.
        // This causes session threads to exit their receive loop.
        close_all_sessions_internal(false);

        // Wait for all session threads/futures to complete
        {
            std::unique_lock lock(threads_mutex_);
            for (auto& entry : session_threads_) {
                if (entry.thread.joinable()) {
                    entry.thread.join();
                }
            }
            session_threads_.clear();

#ifndef PACS_BRIDGE_STANDALONE_BUILD
            // Wait for executor-based session tasks
            for (auto& f : session_futures_) {
                if (f.valid()) {
                    f.wait_for(std::chrono::seconds{5});
                }
            }
            session_futures_.clear();
#endif
        }

        // Cleanup
        server_adapter_.reset();

        {
            std::lock_guard lock(state_mutex_);
            running_ = false;
        }
    }

    [[nodiscard]] bool is_running() const noexcept {
        std::shared_lock lock(state_mutex_);
        return running_;
    }

    [[nodiscard]] std::expected<void, mllp_error> reload_tls(
        const security::tls_config& new_config) {
        std::shared_ptr<mllp_server_adapter> adapter;
        {
            std::unique_lock lock(state_mutex_);
            if (!running_ || !server_adapter_) {
                return std::unexpected(mllp_error::not_running);
            }
            if (!config_.tls.enabled) {
                return std::unexpected(mllp_error::invalid_configuration);
            }
            adapter = server_adapter_;
        }
        // Build & validate new SSL_CTX completely off state_mutex_
        auto res = adapter->reload_tls(new_config);
        if (!res) {
            return std::unexpected(mllp_error::invalid_configuration);
        }
        {
            std::unique_lock lock(state_mutex_);
            config_.tls = new_config;
        }
        return {};
    }

    // =========================================================================
    // Handler Registration
    // =========================================================================

    void set_message_handler(message_handler handler) {
        std::lock_guard lock(handlers_mutex_);
        message_handler_ = std::move(handler);
    }

    void set_connection_handler(connection_handler handler) {
        std::lock_guard lock(handlers_mutex_);
        connection_handler_ = std::move(handler);
    }

    void set_error_handler(error_handler handler) {
        std::lock_guard lock(handlers_mutex_);
        error_handler_ = std::move(handler);
    }

    // =========================================================================
    // Server Information
    // =========================================================================

    [[nodiscard]] uint16_t port() const noexcept { return config_.port; }

    [[nodiscard]] bool is_tls_enabled() const noexcept {
        return config_.tls.enabled;
    }

    [[nodiscard]] mllp_server_statistics statistics() const {
        mllp_server_statistics result;
        {
            std::shared_lock lock(state_mutex_);
            result.started_at = started_at_;
        }
        result.total_connections =
            total_connections_.load(std::memory_order_relaxed);
        result.active_connections =
            active_connections_.load(std::memory_order_relaxed);
        result.messages_received =
            messages_received_.load(std::memory_order_relaxed);
        result.messages_sent =
            messages_sent_.load(std::memory_order_relaxed);
        result.bytes_received =
            bytes_received_.load(std::memory_order_relaxed);
        result.bytes_sent = bytes_sent_.load(std::memory_order_relaxed);
        result.connection_errors =
            connection_errors_.load(std::memory_order_relaxed);
        result.protocol_errors =
            protocol_errors_.load(std::memory_order_relaxed);
        return result;
    }

    [[nodiscard]] std::vector<mllp_session_info> active_sessions() const {
        std::vector<mllp_session_info> result;
        std::shared_lock lock(sessions_mutex_);
        result.reserve(sessions_.size());
        for (const auto& [id, wrapper] : sessions_) {
            auto info = wrapper->to_session_info();
            info.local_port = config_.port;
            result.push_back(info);
        }
        return result;
    }

    [[nodiscard]] const mllp_server_config& config() const noexcept {
        return config_;
    }

    // =========================================================================
    // Connection Management
    // =========================================================================

    void close_session(uint64_t session_id, bool graceful) {
        std::shared_ptr<session_wrapper> wrapper;
        {
            std::unique_lock lock(sessions_mutex_);
            auto it = sessions_.find(session_id);
            if (it == sessions_.end()) {
                return;
            }
            wrapper = std::move(it->second);
            sessions_.erase(it);
            active_connections_.store(sessions_.size(), std::memory_order_relaxed);

            // Update metrics: decrement active connection count
            monitoring::bridge_metrics_collector::instance()
                .set_mllp_active_connections(sessions_.size());
        }

        // Notify disconnection
        notify_connection(wrapper->to_session_info(), false);

        // Close session
        if (wrapper->session && !graceful) {
            wrapper->session->close();
        }
    }

    void close_all_sessions_internal(bool graceful) {
        std::unordered_map<uint64_t, std::shared_ptr<session_wrapper>> sessions_copy;
        {
            std::unique_lock lock(sessions_mutex_);
            sessions_copy = std::move(sessions_);
            sessions_.clear();
            active_connections_.store(0, std::memory_order_relaxed);

            // Update metrics: all connections closed
            monitoring::bridge_metrics_collector::instance()
                .set_mllp_active_connections(0);
        }

        for (auto& [id, wrapper] : sessions_copy) {
            notify_connection(wrapper->to_session_info(), false);
            if (wrapper->session && !graceful) {
                wrapper->session->close();
            }
        }
    }

private:
    struct worker_thread_entry {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> finished;
    };

    static performance::memory_config make_pool_config() {
        performance::memory_config cfg;
        cfg.enable_buffer_pool = true;
        cfg.default_buffer_size = 8192;
        cfg.message_buffer_pool_size = 64;
        cfg.enable_small_object_pool = false;
        cfg.enable_tracking = false;
        return cfg;
    }

    void reap_finished_workers_locked() {
        auto it = session_threads_.begin();
        while (it != session_threads_.end()) {
            if (it->finished && it->finished->load(std::memory_order_acquire)) {
                if (it->thread.joinable()) {
                    it->thread.join();
                }
                it = session_threads_.erase(it);
            } else {
                ++it;
            }
        }

#ifndef PACS_BRIDGE_STANDALONE_BUILD
        auto fit = session_futures_.begin();
        while (fit != session_futures_.end()) {
            if (!fit->valid() ||
                fit->wait_for(std::chrono::seconds{0}) ==
                    std::future_status::ready) {
                fit = session_futures_.erase(fit);
            } else {
                ++fit;
            }
        }
#endif
    }

    // =========================================================================
    // Server Adapter Creation
    // =========================================================================

    [[nodiscard]] std::expected<void, mllp_error> create_server_adapter() {
        // Create server_config from mllp_server_config
        server_config adapter_config;
        adapter_config.port = config_.port;
        adapter_config.bind_address = config_.bind_address;
        adapter_config.backlog = static_cast<int>(config_.max_connections);
        adapter_config.keep_alive = true;
        adapter_config.no_delay = true;
        adapter_config.reuse_addr = true;

        if (config_.tls.enabled) {
#ifdef PACS_BRIDGE_HAS_OPENSSL
            server_adapter_ = std::make_unique<tls_mllp_server>(
                adapter_config, config_.tls);
#else
            // TLS requested but OpenSSL not available
            return std::unexpected(mllp_error::invalid_configuration);
#endif
        } else {
#ifndef PACS_BRIDGE_STANDALONE_BUILD
            // Prefer network_system adapter when kcenon ecosystem is available
            server_adapter_ =
                std::make_unique<network_system_mllp_server>(adapter_config);
#else
            server_adapter_ = std::make_unique<bsd_mllp_server>(adapter_config);
#endif
        }

        return {};
    }

    // =========================================================================
    // Connection Handling
    // =========================================================================

    void handle_new_connection(std::unique_ptr<mllp_session> session) {
        if (!session) {
            return;
        }

        // Create shared session wrapper
        auto wrapper = std::make_shared<session_wrapper>(std::move(session));
        uint64_t session_id = wrapper->id;
        auto session_info = wrapper->to_session_info();

        // Atomically enforce max_connections and insert session under one unique_lock
        // to eliminate TOCTOU when multiple async TLS handshake threads complete concurrently.
        {
            std::unique_lock lock(sessions_mutex_);
            if (sessions_.size() >= config_.max_connections) {
                connection_errors_.fetch_add(1, std::memory_order_relaxed);
                wrapper->session->close();
                return;
            }
            sessions_[session_id] = wrapper;
            active_connections_.store(sessions_.size(), std::memory_order_relaxed);

            // Update metrics
            auto& metrics = monitoring::bridge_metrics_collector::instance();
            metrics.record_mllp_connection();
            metrics.set_mllp_active_connections(sessions_.size());
        }

        // Update statistics and notify connection handler
        total_connections_.fetch_add(1, std::memory_order_relaxed);
        notify_connection(session_info, true);

        // Start session handler and reap any finished workers
#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            auto job = std::make_unique<mllp_session_job>(
                [this, wrapper = std::move(wrapper)]() mutable {
                    handle_session(std::move(wrapper), nullptr);
                });
            auto result = config_.executor->execute(std::move(job));
            if (result.is_ok()) {
                std::lock_guard lock(threads_mutex_);
                reap_finished_workers_locked();
                session_futures_.push_back(std::move(result.value()));
            }
        } else {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::lock_guard lock(threads_mutex_);
            reap_finished_workers_locked();
            session_threads_.push_back(worker_thread_entry{
                std::thread([this, wrapper = std::move(wrapper), done]() mutable {
                    handle_session(std::move(wrapper), done);
                }),
                done});
        }
#else
        {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::lock_guard lock(threads_mutex_);
            reap_finished_workers_locked();
            session_threads_.push_back(worker_thread_entry{
                std::thread([this, wrapper = std::move(wrapper), done]() mutable {
                    handle_session(std::move(wrapper), done);
                }),
                done});
        }
#endif
    }

    // =========================================================================
    // Session Handling
    // =========================================================================

    void handle_session(std::shared_ptr<session_wrapper> wrapper,
                        std::shared_ptr<std::atomic<bool>> done) {
        struct finish_guard {
            std::shared_ptr<std::atomic<bool>> flag;
            ~finish_guard() {
                if (flag) {
                    flag->store(true, std::memory_order_release);
                }
            }
        } guard{done};

        constexpr size_t READ_BUFFER_SIZE = 8192;
        auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
            config_.idle_timeout);

        std::optional<performance::scoped_buffer> pooled_read_buf;
        std::vector<uint8_t> fallback_read_buf;
        if (auto buf_res = buffer_pool_.acquire(READ_BUFFER_SIZE); buf_res) {
            pooled_read_buf.emplace(buffer_pool_, std::move(*buf_res));
        } else {
            fallback_read_buf.resize(READ_BUFFER_SIZE);
        }
        std::span<uint8_t> read_span =
            pooled_read_buf
                ? std::span<uint8_t>(pooled_read_buf->data(),
                                     pooled_read_buf->capacity())
                : std::span<uint8_t>(fallback_read_buf);

        std::vector<uint8_t> send_scratch;
        send_scratch.reserve(READ_BUFFER_SIZE);

        while (!stop_requested_.load(std::memory_order_acquire)) {
            if (!wrapper || !wrapper->session ||
                !wrapper->session->is_open()) {
                break;
            }

            // Read directly into pooled/reusable buffer without per-recv allocations
            auto read_result = wrapper->session->receive_into(read_span, timeout);

            if (!read_result) {
                auto error = read_result.error();
                if (error == network_error::timeout ||
                    error == network_error::connection_closed) {
                    break;
                }
                // Other error
                connection_errors_.fetch_add(1, std::memory_order_relaxed);
                break;
            }

            const size_t bytes = *read_result;
            if (bytes == 0) {
                continue;
            }

            // Update statistics
            bytes_received_.fetch_add(bytes, std::memory_order_relaxed);

            // Append to session receive buffer
            wrapper->receive_buffer.insert(
                wrapper->receive_buffer.end(),
                read_span.data(),
                read_span.data() + bytes);

            // Check unconsumed buffer size limit
            if (wrapper->receive_buffer.size() - wrapper->consume_pos >
                config_.max_message_size) {
                protocol_errors_.fetch_add(1, std::memory_order_relaxed);
                notify_error(mllp_error::message_too_large,
                             wrapper->to_session_info(),
                             "Message exceeds maximum size");
                break;
            }

            // Process complete MLLP messages using O(N) cursor framing
            process_messages(wrapper.get(), send_scratch);
        }

        // Remove from active sessions map if still present
        if (wrapper) {
            close_session(wrapper->id, true);
        }
    }

    void process_messages(session_wrapper* wrapper,
                          std::vector<uint8_t>& send_scratch) {
        auto& buffer = wrapper->receive_buffer;

        while (true) {
            if (!wrapper->frame_started) {
                size_t search_start =
                    std::max(wrapper->consume_pos, wrapper->scan_pos);
                if (search_start >= buffer.size()) {
                    buffer.clear();
                    wrapper->consume_pos = 0;
                    wrapper->frame_start_pos = 0;
                    wrapper->scan_pos = 0;
                    break;
                }

                const void* found = std::memchr(
                    buffer.data() + search_start,
                    static_cast<uint8_t>(MLLP_START_BYTE),
                    buffer.size() - search_start);
                if (!found) {
                    // No start marker found, discard outside-frame data
                    buffer.clear();
                    wrapper->consume_pos = 0;
                    wrapper->frame_start_pos = 0;
                    wrapper->scan_pos = 0;
                    wrapper->frame_started = false;
                    break;
                }

                auto start_idx = static_cast<size_t>(
                    static_cast<const uint8_t*>(found) - buffer.data());
                wrapper->frame_started = true;
                wrapper->frame_start_pos = start_idx + 1;
                wrapper->scan_pos = wrapper->frame_start_pos;
            }

            if (buffer.size() < wrapper->frame_start_pos + 2) {
                // Need at least FS + CR
                break;
            }

            size_t search_from =
                (wrapper->scan_pos > wrapper->frame_start_pos)
                    ? (wrapper->scan_pos - 1)
                    : wrapper->frame_start_pos;
            bool found_complete = false;
            size_t end_idx = 0;

            while (search_from + 1 < buffer.size()) {
                const void* found = std::memchr(
                    buffer.data() + search_from,
                    static_cast<uint8_t>(MLLP_END_BYTE),
                    buffer.size() - 1 - search_from);
                if (!found) {
                    wrapper->scan_pos = buffer.size();
                    break;
                }

                auto candidate_idx = static_cast<size_t>(
                    static_cast<const uint8_t*>(found) - buffer.data());
                if (buffer[candidate_idx + 1] ==
                    static_cast<uint8_t>(MLLP_CARRIAGE_RETURN)) {
                    end_idx = candidate_idx;
                    found_complete = true;
                    break;
                }

                search_from = candidate_idx + 1;
            }

            if (!found_complete) {
                wrapper->scan_pos = buffer.size();
                break;
            }

            // Start tracing span for message receive
            auto span = tracing::trace_manager::instance().start_span(
                "mllp_receive", tracing::span_kind::server);
            if (span.is_active()) {
                span.set_attribute("mllp.port", static_cast<int64_t>(config_.port))
                    .set_attribute("mllp.remote_address",
                                   wrapper->session->remote_address())
                    .set_attribute(
                        "mllp.remote_port",
                        static_cast<int64_t>(wrapper->session->remote_port()))
                    .set_attribute("mllp.session_id",
                                   static_cast<int64_t>(wrapper->id));
            }

            // Extract message content (between VT and FS)
            mllp_message msg;
            msg.content.assign(
                buffer.begin() + static_cast<ptrdiff_t>(wrapper->frame_start_pos),
                buffer.begin() + static_cast<ptrdiff_t>(end_idx));
            msg.session = wrapper->to_session_info();
            msg.received_at = std::chrono::system_clock::now();

            if (span.is_active()) {
                span.set_attribute("mllp.message_size",
                                   static_cast<int64_t>(msg.content.size()));
            }

            // Advance cursors past consumed message (including CR)
            wrapper->consume_pos = end_idx + 2;
            wrapper->frame_started = false;
            wrapper->frame_start_pos = wrapper->consume_pos;
            wrapper->scan_pos = wrapper->consume_pos;

            // Update statistics
            wrapper->messages_received.fetch_add(1, std::memory_order_relaxed);
            messages_received_.fetch_add(1, std::memory_order_relaxed);

            // Call message handler outside sessions_mutex_
            std::optional<mllp_message> response;
            bool handler_failed = false;
            mllp_error handler_error_code = mllp_error::invalid_frame;
            std::array<char, 256> err_buf{};
            std::string_view handler_error_msg;
            {
                std::shared_lock lock(handlers_mutex_);
                if (message_handler_) {
                    try {
                        response = message_handler_(msg, *msg.session);
                    } catch (const std::bad_alloc&) {
                        handler_failed = true;
                        handler_error_code = mllp_error::message_too_large;
                        handler_error_msg =
                            "Message handler exhausted memory (std::bad_alloc)";
                    } catch (const std::exception& e) {
                        handler_failed = true;
                        handler_error_code = mllp_error::invalid_frame;
                        const char* what = e.what();
                        if (what && what[0] != '\0') {
                            const size_t n =
                                std::min(std::strlen(what), err_buf.size() - 1);
                            std::memcpy(err_buf.data(), what, n);
                            err_buf[n] = '\0';
                            handler_error_msg = std::string_view(err_buf.data(), n);
                        } else {
                            handler_error_msg =
                                "Message handler threw std::exception";
                        }
                    } catch (...) {
                        handler_failed = true;
                        handler_error_code = mllp_error::invalid_frame;
                        handler_error_msg =
                            "Message handler threw unknown exception";
                    }
                }
            }

            if (handler_failed) {
                protocol_errors_.fetch_add(1, std::memory_order_relaxed);
                try {
                    if (span.is_active()) {
                        span.set_error(handler_error_msg);
                    }
                    notify_error(handler_error_code, msg.session,
                                 handler_error_msg);
                } catch (...) {
                    // Never allow error reporting to terminate the session worker
                }
                continue;
            }

            // Send response if provided
            if (response) {
                send_response(wrapper, *response, send_scratch);
                if (span.is_active()) {
                    span.set_attribute("mllp.response_sent", true);
                }
            } else if (span.is_active()) {
                span.set_attribute("mllp.response_sent", false);
            }
        }

        // Compact unconsumed tail once per batch
        if (wrapper->consume_pos >= buffer.size()) {
            buffer.clear();
            wrapper->consume_pos = 0;
            wrapper->frame_start_pos = 0;
            wrapper->scan_pos = 0;
            wrapper->frame_started = false;
        } else if (wrapper->consume_pos > 0) {
            size_t remaining = buffer.size() - wrapper->consume_pos;
            std::memmove(buffer.data(), buffer.data() + wrapper->consume_pos,
                         remaining);
            buffer.resize(remaining);
            if (wrapper->frame_started) {
                wrapper->frame_start_pos -= wrapper->consume_pos;
            } else {
                wrapper->frame_start_pos = 0;
            }
            wrapper->scan_pos -= wrapper->consume_pos;
            wrapper->consume_pos = 0;
        }
    }

    void send_response(session_wrapper* wrapper, const mllp_message& response,
                       std::vector<uint8_t>& send_scratch) {
        if (!wrapper->session || !wrapper->session->is_open()) {
            return;
        }

        send_scratch.resize(response.content.size() + 3);
        send_scratch[0] = static_cast<uint8_t>(MLLP_START_BYTE);
        if (!response.content.empty()) {
            std::memcpy(send_scratch.data() + 1, response.content.data(),
                        response.content.size());
        }
        send_scratch[response.content.size() + 1] =
            static_cast<uint8_t>(MLLP_END_BYTE);
        send_scratch[response.content.size() + 2] =
            static_cast<uint8_t>(MLLP_CARRIAGE_RETURN);

        auto send_result = wrapper->session->send(send_scratch);

        if (send_result) {
            wrapper->messages_sent.fetch_add(1, std::memory_order_relaxed);
            messages_sent_.fetch_add(1, std::memory_order_relaxed);
            bytes_sent_.fetch_add(send_result.value(), std::memory_order_relaxed);
        }
    }

    // =========================================================================
    // Handler Notification
    // =========================================================================

    void notify_connection(const mllp_session_info& session, bool connected) {
        std::shared_lock lock(handlers_mutex_);
        if (connection_handler_) {
            connection_handler_(session, connected);
        }
    }

    void notify_error(mllp_error error,
                      const std::optional<mllp_session_info>& session,
                      std::string_view details) {
        std::shared_lock lock(handlers_mutex_);
        if (error_handler_) {
            error_handler_(error, session, details);
        }
    }

    // =========================================================================
    // Member Variables
    // =========================================================================

    mllp_server_config config_;
    performance::message_buffer_pool buffer_pool_;

    // Network adapter (BSD or TLS)
    std::shared_ptr<mllp_server_adapter> server_adapter_;

    // State management
    mutable std::shared_mutex state_mutex_;
    bool running_ = false;
    std::atomic<bool> stop_requested_{false};
    std::chrono::system_clock::time_point started_at_{};

    // Threads
    std::mutex threads_mutex_;
    std::vector<worker_thread_entry> session_threads_;

#ifndef PACS_BRIDGE_STANDALONE_BUILD
    // Futures for executor-based session tasks
    std::vector<std::future<void>> session_futures_;
#endif

    // Sessions (shared_ptr eliminates UAF when close_session runs concurrently)
    mutable std::shared_mutex sessions_mutex_;
    std::unordered_map<uint64_t, std::shared_ptr<session_wrapper>> sessions_;

    // Handlers
    mutable std::shared_mutex handlers_mutex_;
    message_handler message_handler_;
    connection_handler connection_handler_;
    error_handler error_handler_;

    // Atomic statistics
    std::atomic<size_t> total_connections_{0};
    std::atomic<size_t> active_connections_{0};
    std::atomic<size_t> messages_received_{0};
    std::atomic<size_t> messages_sent_{0};
    std::atomic<size_t> bytes_received_{0};
    std::atomic<size_t> bytes_sent_{0};
    std::atomic<size_t> connection_errors_{0};
    std::atomic<size_t> protocol_errors_{0};
};

// =============================================================================
// MLLP Server Public Interface
// =============================================================================

mllp_server::mllp_server(const mllp_server_config& config)
    : pimpl_(std::make_unique<impl>(config)) {}

mllp_server::~mllp_server() = default;

mllp_server::mllp_server(mllp_server&&) noexcept = default;
mllp_server& mllp_server::operator=(mllp_server&&) noexcept = default;

void mllp_server::set_message_handler(message_handler handler) {
    pimpl_->set_message_handler(std::move(handler));
}

void mllp_server::set_connection_handler(connection_handler handler) {
    pimpl_->set_connection_handler(std::move(handler));
}

void mllp_server::set_error_handler(error_handler handler) {
    pimpl_->set_error_handler(std::move(handler));
}

std::expected<void, mllp_error> mllp_server::start() {
    return pimpl_->start();
}

void mllp_server::stop(bool wait_for_connections, std::chrono::seconds timeout) {
    pimpl_->stop_internal(wait_for_connections, timeout);
}

bool mllp_server::is_running() const noexcept {
    return pimpl_->is_running();
}

std::expected<void, mllp_error> mllp_server::reload_tls(
    const security::tls_config& new_config) {
    return pimpl_->reload_tls(new_config);
}

uint16_t mllp_server::port() const noexcept {
    return pimpl_->port();
}

bool mllp_server::is_tls_enabled() const noexcept {
    return pimpl_->is_tls_enabled();
}

mllp_server_statistics mllp_server::statistics() const {
    return pimpl_->statistics();
}

std::vector<mllp_session_info> mllp_server::active_sessions() const {
    return pimpl_->active_sessions();
}

const mllp_server_config& mllp_server::config() const noexcept {
    return pimpl_->config();
}

void mllp_server::close_session(uint64_t session_id, bool graceful) {
    pimpl_->close_session(session_id, graceful);
}

void mllp_server::close_all_sessions(bool graceful) {
    pimpl_->close_all_sessions_internal(graceful);
}

}  // namespace pacs::bridge::mllp
