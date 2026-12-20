/**
 * @file mllp_client.cpp
 * @brief MLLP client implementation for HL7 message transmission
 *
 * Provides a TCP client implementation for sending HL7 messages using the
 * Minimal Lower Layer Protocol (MLLP). Supports connection management,
 * automatic retry with exponential backoff, and TLS encryption.
 *
 * Key implementation details:
 * - Uses BSD sockets for cross-platform TCP networking
 * - Implements proper MLLP framing with VT/FS/CR markers
 * - Supports TLS 1.2/1.3 via OpenSSL when PACS_BRIDGE_HAS_OPENSSL is defined
 * - Thread-safe operations for concurrent message sending
 * - Connection pooling support via mllp_connection_pool
 *
 * @see include/pacs/bridge/mllp/mllp_client.h
 * @see https://github.com/kcenon/pacs_bridge/issues/13
 */

#include "pacs/bridge/mllp/mllp_client.h"

#include "pacs/bridge/monitoring/bridge_metrics.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <future>
#include <mutex>
#include <queue>
#include <set>
#include <shared_mutex>
#include <thread>

// Platform-specific socket headers
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using socket_t = SOCKET;
constexpr socket_t INVALID_SOCKET_VALUE = INVALID_SOCKET;
// ssize_t is POSIX-specific, define for Windows
using ssize_t = std::ptrdiff_t;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t INVALID_SOCKET_VALUE = -1;
#endif

// OpenSSL headers for TLS support
#ifdef PACS_BRIDGE_HAS_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

namespace pacs::bridge::mllp {

// =============================================================================
// IExecutor Job Implementations (when available)
// =============================================================================

#ifndef PACS_BRIDGE_STANDALONE_BUILD

/**
 * @brief Job implementation for async send operations
 *
 * Wraps a send operation for execution via IExecutor.
 */
class mllp_send_job : public kcenon::common::interfaces::IJob {
public:
    using result_type = std::expected<mllp_client::send_result, mllp_error>;
    using promise_type = std::promise<result_type>;

    explicit mllp_send_job(std::function<result_type()> send_func,
                           std::shared_ptr<promise_type> promise)
        : send_func_(std::move(send_func)), promise_(std::move(promise)) {}

    kcenon::common::VoidResult execute() override {
        if (send_func_ && promise_) {
            promise_->set_value(send_func_());
        }
        return std::monostate{};
    }

    std::string get_name() const override { return "mllp_send"; }

private:
    std::function<result_type()> send_func_;
    std::shared_ptr<promise_type> promise_;
};

/**
 * @brief Job implementation for health check execution
 *
 * Wraps a single health check iteration for execution via IExecutor.
 */
class mllp_health_check_job : public kcenon::common::interfaces::IJob {
public:
    explicit mllp_health_check_job(std::function<void()> check_func)
        : check_func_(std::move(check_func)) {}

    kcenon::common::VoidResult execute() override {
        if (check_func_) {
            check_func_();
        }
        return std::monostate{};
    }

    std::string get_name() const override { return "mllp_health_check"; }

private:
    std::function<void()> check_func_;
};

#endif  // PACS_BRIDGE_STANDALONE_BUILD

// =============================================================================
// Shared TLS Context Helper
// =============================================================================

#ifdef PACS_BRIDGE_HAS_OPENSSL
struct ssl_ctx_deleter {
    void operator()(SSL_CTX* ctx) const noexcept {
        if (ctx) {
            SSL_CTX_free(ctx);
        }
    }
};
using shared_ssl_ctx_t = std::shared_ptr<SSL_CTX>;

inline shared_ssl_ctx_t create_shared_ssl_context(const mllp_client_config& cfg) {
    const SSL_METHOD* method = TLS_client_method();
    SSL_CTX* raw_ctx = SSL_CTX_new(method);
    if (!raw_ctx) {
        return nullptr;
    }
    shared_ssl_ctx_t ctx(raw_ctx, ssl_ctx_deleter{});

    int min_version =
        (cfg.tls.min_version == security::tls_version::tls_1_3)
            ? TLS1_3_VERSION
            : TLS1_2_VERSION;
    SSL_CTX_set_min_proto_version(ctx.get(), min_version);

    if (!cfg.tls.ca_path.empty()) {
        if (SSL_CTX_load_verify_locations(
                ctx.get(), cfg.tls.ca_path.string().c_str(), nullptr) != 1) {
            return nullptr;
        }
    }

    if (!cfg.tls.cert_path.empty()) {
        if (SSL_CTX_use_certificate_chain_file(
                ctx.get(), cfg.tls.cert_path.string().c_str()) != 1) {
            return nullptr;
        }
    }

    if (!cfg.tls.key_path.empty()) {
        if (SSL_CTX_use_PrivateKey_file(
                ctx.get(), cfg.tls.key_path.string().c_str(),
                SSL_FILETYPE_PEM) != 1) {
            return nullptr;
        }

        if (SSL_CTX_check_private_key(ctx.get()) != 1) {
            return nullptr;
        }
    }

    if (cfg.tls.verify_peer) {
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
    }

    return ctx;
}
#else
using shared_ssl_ctx_t = std::shared_ptr<void>;
#endif

// =============================================================================
// MLLP Client Implementation
// =============================================================================

/**
 * @brief Private implementation of mllp_client
 *
 * Uses PIMPL idiom to hide implementation details. Manages TCP connection,
 * TLS handshake, message framing, and response reading.
 */
class mllp_client::impl {
public:
    explicit impl(const mllp_client_config& config) : config_(config) {
        receive_buffer_.reserve(8192);
        read_buffer_.resize(8192);
        send_buffer_.reserve(8192);
    }

    ~impl() { disconnect_internal(false); }

    // Non-copyable
    impl(const impl&) = delete;
    impl& operator=(const impl&) = delete;

    void set_shared_ssl_ctx(shared_ssl_ctx_t ctx) {
        std::lock_guard lock(connection_mutex_);
        ssl_ctx_ = std::move(ctx);
    }

    // =========================================================================
    // Connection Management
    // =========================================================================

    [[nodiscard]] std::expected<void, mllp_error> connect() {
        std::lock_guard lock(connection_mutex_);

        if (connected_) {
            return {};  // Already connected
        }

        if (!config_.is_valid()) {
            return std::unexpected(mllp_error::invalid_configuration);
        }

        connect_attempts_.fetch_add(1, std::memory_order_relaxed);

        // Initialize platform networking
        if (auto result = initialize_networking(); !result) {
            return result;
        }

        // Resolve hostname
        struct addrinfo hints {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;

        struct addrinfo* result_info = nullptr;
        std::string port_str = std::to_string(config_.port);

        int resolve_result =
            getaddrinfo(config_.host.c_str(), port_str.c_str(), &hints, &result_info);
        if (resolve_result != 0 || !result_info) {
            return std::unexpected(mllp_error::connection_failed);
        }

        // Create socket
        socket_ = ::socket(result_info->ai_family, result_info->ai_socktype,
                           result_info->ai_protocol);
        if (socket_ == INVALID_SOCKET_VALUE) {
            freeaddrinfo(result_info);
            return std::unexpected(mllp_error::socket_error);
        }

        // Set socket to non-blocking for connect timeout
        set_socket_nonblocking(true);

        // Attempt connection
        int connect_result =
            ::connect(socket_, result_info->ai_addr,
                     static_cast<socklen_t>(result_info->ai_addrlen));
        freeaddrinfo(result_info);

        if (connect_result < 0) {
#ifdef _WIN32
            int err = WSAGetLastError();
            if (err != WSAEWOULDBLOCK)
#else
            if (errno != EINPROGRESS)
#endif
            {
                close_socket();
                return std::unexpected(mllp_error::connection_failed);
            }

            // Wait for connection with timeout
            if (!wait_for_connect()) {
                close_socket();
                return std::unexpected(mllp_error::timeout);
            }
        }

        // Set socket back to blocking mode
        set_socket_nonblocking(false);

        // Configure socket options
        configure_socket();

        // Perform TLS handshake if enabled
        if (config_.tls.enabled) {
            if (auto tls_result = perform_tls_handshake(); !tls_result) {
                close_socket();
                return tls_result;
            }
        }

        // Update session info
        session_info_.session_id = ++session_counter_;
        session_info_.remote_address = config_.host;
        session_info_.remote_port = config_.port;
        session_info_.connected_at = std::chrono::system_clock::now();
        session_info_.tls_enabled = config_.tls.enabled;
        session_bytes_sent_.store(0, std::memory_order_relaxed);
        session_bytes_received_.store(0, std::memory_order_relaxed);

        connected_ = true;
        connect_successes_.fetch_add(1, std::memory_order_relaxed);

        // Record metrics: new connection established
        monitoring::bridge_metrics_collector::instance().record_mllp_connection();

        return {};
    }

    void disconnect_internal(bool graceful) {
        std::lock_guard lock(connection_mutex_);

        if (!connected_) {
            return;
        }

#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (ssl_) {
            if (graceful) {
                SSL_shutdown(ssl_);
            }
            SSL_free(ssl_);
            ssl_ = nullptr;
        }
#endif

        close_socket();
        connected_ = false;
        reset_receive_buffer();
    }

    [[nodiscard]] bool is_connected() const noexcept {
        std::shared_lock lock(connection_mutex_);
        return connected_;
    }

    [[nodiscard]] std::expected<void, mllp_error> reconnect() {
        disconnect_internal(true);
        reconnections_.fetch_add(1, std::memory_order_relaxed);
        return connect();
    }

    // =========================================================================
    // Message Operations
    // =========================================================================

    [[nodiscard]] std::expected<send_result, mllp_error>
    send(const mllp_message& message) {
        std::lock_guard lock(send_mutex_);

        if (!is_connected()) {
            // Try to connect if keep_alive is enabled
            if (config_.keep_alive) {
                if (auto result = connect(); !result) {
                    return std::unexpected(result.error());
                }
            } else {
                return std::unexpected(mllp_error::not_running);
            }
        }

        auto start_time = std::chrono::steady_clock::now();
        size_t retry_count = 0;

        frame_message_into(message, send_buffer_);

        while (retry_count <= config_.retry_count) {
            if (retry_count > 0) {
                // Wait before retry with bounded exponential backoff (avoid shift UB)
                size_t shift = std::min<size_t>(retry_count - 1, 10);
                auto delay = config_.retry_delay * (size_t{1} << shift);
                std::this_thread::sleep_for(delay);

                // Reconnect
                if (auto result = reconnect(); !result) {
                    retry_count++;
                    continue;
                }
            }

            // Send framed message
            if (auto result = send_data(send_buffer_); !result) {
                send_errors_.fetch_add(1, std::memory_order_relaxed);
                retry_count++;
                continue;
            }

            // Wait for response
            auto response = receive_response();
            if (!response) {
                send_errors_.fetch_add(1, std::memory_order_relaxed);
                retry_count++;
                continue;
            }

            // Calculate round-trip time
            auto end_time = std::chrono::steady_clock::now();
            auto rtt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                end_time - start_time);
            auto rtt_us = std::chrono::duration_cast<std::chrono::microseconds>(
                end_time - start_time);

            // Update statistics atomically
            messages_sent_.fetch_add(1, std::memory_order_relaxed);
            messages_received_.fetch_add(1, std::memory_order_relaxed);
            rtt_samples_.fetch_add(1, std::memory_order_relaxed);
            total_rtt_us_.fetch_add(
                static_cast<uint64_t>(std::max<int64_t>(0, rtt_us.count())),
                std::memory_order_relaxed);

            send_result result;
            result.response = std::move(*response);
            result.round_trip_time = rtt_ms;
            result.retry_count = retry_count;

            return result;
        }

        return std::unexpected(mllp_error::connection_failed);
    }

    [[nodiscard]] std::expected<send_result, mllp_error>
    send(std::string_view hl7_content) {
        return send(mllp_message::from_string(hl7_content));
    }

    [[nodiscard]] std::future<std::expected<send_result, mllp_error>>
    send_async(const mllp_message& message) {
#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            auto promise = std::make_shared<std::promise<std::expected<send_result, mllp_error>>>();
            auto future = promise->get_future();

            auto job = std::make_unique<mllp_send_job>(
                [this, message]() { return send(message); },
                promise);

            auto result = config_.executor->execute(std::move(job));
            if (result.is_ok()) {
                return future;
            }
            // Fallback to std::async if executor fails
        }
#endif
        return std::async(std::launch::async, [this, message] {
            return send(message);
        });
    }

    [[nodiscard]] std::expected<void, mllp_error>
    send_no_ack(const mllp_message& message) {
        std::lock_guard lock(send_mutex_);

        if (!is_connected()) {
            if (config_.keep_alive) {
                if (auto result = connect(); !result) {
                    return std::unexpected(result.error());
                }
            } else {
                return std::unexpected(mllp_error::not_running);
            }
        }

        frame_message_into(message, send_buffer_);
        if (auto result = send_data(send_buffer_); !result) {
            send_errors_.fetch_add(1, std::memory_order_relaxed);
            return result;
        }

        messages_sent_.fetch_add(1, std::memory_order_relaxed);
        return {};
    }

    // =========================================================================
    // Connection Information
    // =========================================================================

    [[nodiscard]] std::optional<mllp_session_info> session_info() const {
        std::shared_lock lock(connection_mutex_);
        if (connected_) {
            auto info = session_info_;
            info.bytes_sent = session_bytes_sent_.load(std::memory_order_relaxed);
            info.bytes_received = session_bytes_received_.load(std::memory_order_relaxed);
            return info;
        }
        return std::nullopt;
    }

    [[nodiscard]] const mllp_client_config& config() const noexcept {
        return config_;
    }

    [[nodiscard]] bool is_tls_active() const noexcept {
        std::shared_lock lock(connection_mutex_);
        return connected_ && config_.tls.enabled;
    }

    [[nodiscard]] std::optional<std::string> tls_version() const {
        std::shared_lock lock(connection_mutex_);
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (connected_ && ssl_) {
            return std::string(SSL_get_version(ssl_));
        }
#endif
        return std::nullopt;
    }

    [[nodiscard]] std::optional<std::string> tls_cipher() const {
        std::shared_lock lock(connection_mutex_);
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (connected_ && ssl_) {
            return std::string(SSL_get_cipher_name(ssl_));
        }
#endif
        return std::nullopt;
    }

    [[nodiscard]] std::optional<security::certificate_info> server_certificate() const {
        std::shared_lock lock(connection_mutex_);
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (connected_ && ssl_) {
            X509* cert = SSL_get_peer_certificate(ssl_);
            if (cert) {
                security::certificate_info info;

                // Extract subject
                char* subject = X509_NAME_oneline(
                    X509_get_subject_name(cert), nullptr, 0);
                if (subject) {
                    info.subject = subject;
                    OPENSSL_free(subject);
                }

                // Extract issuer
                char* issuer = X509_NAME_oneline(
                    X509_get_issuer_name(cert), nullptr, 0);
                if (issuer) {
                    info.issuer = issuer;
                    OPENSSL_free(issuer);
                }

                X509_free(cert);
                return info;
            }
        }
#endif
        return std::nullopt;
    }

    [[nodiscard]] statistics get_statistics() const {
        statistics s;
        s.messages_sent = messages_sent_.load(std::memory_order_relaxed);
        s.messages_received = messages_received_.load(std::memory_order_relaxed);
        s.bytes_sent = bytes_sent_.load(std::memory_order_relaxed);
        s.bytes_received = bytes_received_.load(std::memory_order_relaxed);
        s.send_errors = send_errors_.load(std::memory_order_relaxed);
        s.connect_attempts = connect_attempts_.load(std::memory_order_relaxed);
        s.connect_successes = connect_successes_.load(std::memory_order_relaxed);
        s.reconnections = reconnections_.load(std::memory_order_relaxed);
        auto samples = rtt_samples_.load(std::memory_order_relaxed);
        if (samples > 0) {
            s.avg_round_trip_ms =
                static_cast<double>(total_rtt_us_.load(std::memory_order_relaxed)) /
                (1000.0 * static_cast<double>(samples));
        }
        return s;
    }

private:
    // =========================================================================
    // Platform Initialization
    // =========================================================================

    [[nodiscard]] std::expected<void, mllp_error> initialize_networking() {
#ifdef _WIN32
        static std::once_flag init_flag;
        static bool init_result = false;

        std::call_once(init_flag, [] {
            WSADATA wsa_data;
            init_result = (WSAStartup(MAKEWORD(2, 2), &wsa_data) == 0);
        });

        if (!init_result) {
            return std::unexpected(mllp_error::socket_error);
        }
#endif
        return {};
    }

    // =========================================================================
    // Socket Operations
    // =========================================================================

    void close_socket() {
        if (socket_ != INVALID_SOCKET_VALUE) {
#ifdef _WIN32
            closesocket(socket_);
#else
            ::close(socket_);
#endif
            socket_ = INVALID_SOCKET_VALUE;
        }
    }

    void set_socket_nonblocking(bool nonblocking) {
#ifdef _WIN32
        u_long mode = nonblocking ? 1 : 0;
        ioctlsocket(socket_, FIONBIO, &mode);
#else
        int flags = fcntl(socket_, F_GETFL, 0);
        if (nonblocking) {
            fcntl(socket_, F_SETFL, flags | O_NONBLOCK);
        } else {
            fcntl(socket_, F_SETFL, flags & ~O_NONBLOCK);
        }
#endif
    }

    [[nodiscard]] bool wait_for_connect() {
        auto timeout_ms = config_.connect_timeout.count();

#ifdef _WIN32
        fd_set write_fds;
        FD_ZERO(&write_fds);
        FD_SET(socket_, &write_fds);

        struct timeval tv;
        tv.tv_sec = static_cast<long>(timeout_ms / 1000);
        tv.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);

        int result = select(0, nullptr, &write_fds, nullptr, &tv);
        return result > 0;
#else
        struct pollfd pfd {};
        pfd.fd = socket_;
        pfd.events = POLLOUT;

        int result = poll(&pfd, 1, static_cast<int>(timeout_ms));
        if (result > 0 && (pfd.revents & POLLOUT)) {
            // Check for connection errors
            int error = 0;
            socklen_t len = sizeof(error);
            getsockopt(socket_, SOL_SOCKET, SO_ERROR, &error, &len);
            return error == 0;
        }
        return false;
#endif
    }

    void configure_socket() {
        // Set TCP_NODELAY for low latency
        int flag = 1;
#ifdef _WIN32
        setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY,
                   reinterpret_cast<const char*>(&flag), sizeof(flag));
#else
        setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
#endif

        // Set read/write timeout
        auto timeout_ms = config_.io_timeout.count();

#ifdef _WIN32
        DWORD timeout = static_cast<DWORD>(timeout_ms);
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        setsockopt(socket_, SOL_SOCKET, SO_SNDTIMEO,
                   reinterpret_cast<const char*>(&timeout), sizeof(timeout));
#else
        struct timeval tv {};
        tv.tv_sec = static_cast<time_t>(timeout_ms / 1000);
        tv.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000) * 1000);
        setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(socket_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
    }

    // =========================================================================
    // TLS Operations
    // =========================================================================

    [[nodiscard]] std::expected<void, mllp_error> perform_tls_handshake() {
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (!ssl_ctx_) {
            ssl_ctx_ = create_shared_ssl_context(config_);
            if (!ssl_ctx_) {
                return std::unexpected(mllp_error::connection_failed);
            }
        }

        // Create SSL object
        ssl_ = SSL_new(ssl_ctx_.get());
        if (!ssl_) {
            return std::unexpected(mllp_error::connection_failed);
        }

        SSL_set_fd(ssl_, static_cast<int>(socket_));

        // Set SNI hostname
        if (config_.tls.verify_hostname) {
            SSL_set_tlsext_host_name(ssl_, config_.tls.verify_hostname->c_str());
        } else {
            SSL_set_tlsext_host_name(ssl_, config_.host.c_str());
        }

        // Perform handshake
        if (SSL_connect(ssl_) <= 0) {
            SSL_free(ssl_);
            ssl_ = nullptr;
            return std::unexpected(mllp_error::connection_failed);
        }

        // Store TLS info in session
        session_info_.tls_version = std::string(SSL_get_version(ssl_));
        session_info_.tls_cipher = std::string(SSL_get_cipher_name(ssl_));

        // Get server certificate info
        X509* cert = SSL_get_peer_certificate(ssl_);
        if (cert) {
            char* subject = X509_NAME_oneline(
                X509_get_subject_name(cert), nullptr, 0);
            if (subject) {
                session_info_.peer_certificate_subject = std::string(subject);
                OPENSSL_free(subject);
            }
            X509_free(cert);
        }

        return {};
#else
        // TLS requested but OpenSSL not available
        return std::unexpected(mllp_error::connection_failed);
#endif
    }

    // =========================================================================
    // Data Transfer
    // =========================================================================

    static void frame_message_into(const mllp_message& msg, std::vector<uint8_t>& out) {
        out.resize(msg.content.size() + 3);
        out[0] = static_cast<uint8_t>(MLLP_START_BYTE);
        if (!msg.content.empty()) {
            std::memcpy(out.data() + 1, msg.content.data(), msg.content.size());
        }
        out[msg.content.size() + 1] = static_cast<uint8_t>(MLLP_END_BYTE);
        out[msg.content.size() + 2] = static_cast<uint8_t>(MLLP_CARRIAGE_RETURN);
    }

    void reset_receive_buffer() noexcept {
        receive_buffer_.clear();
        frame_started_ = false;
        frame_start_pos_ = 0;
        scan_pos_ = 0;
    }

    [[nodiscard]] std::expected<void, mllp_error>
    send_data(const std::vector<uint8_t>& data) {
        size_t total_sent = 0;

        while (total_sent < data.size()) {
            ssize_t sent = 0;

#ifdef PACS_BRIDGE_HAS_OPENSSL
            if (ssl_) {
                sent = SSL_write(ssl_, data.data() + total_sent,
                                 static_cast<int>(data.size() - total_sent));
            } else
#endif
            {
                sent = ::send(socket_,
                              reinterpret_cast<const char*>(data.data() + total_sent),
                              static_cast<int>(data.size() - total_sent), 0);
            }

            if (sent <= 0) {
                return std::unexpected(mllp_error::socket_error);
            }

            const auto count = static_cast<size_t>(sent);
            total_sent += count;
            bytes_sent_.fetch_add(count, std::memory_order_relaxed);
            session_bytes_sent_.fetch_add(count, std::memory_order_relaxed);
        }

        return {};
    }

    [[nodiscard]] std::optional<mllp_message> receive_response() {
        reset_receive_buffer();

        auto start_time = std::chrono::steady_clock::now();
        auto timeout = config_.io_timeout;

        while (true) {
            // Check timeout
            auto elapsed = std::chrono::steady_clock::now() - start_time;
            if (elapsed >= timeout) {
                return std::nullopt;
            }

            // Read data using reusable buffer
            ssize_t bytes_read = 0;

#ifdef PACS_BRIDGE_HAS_OPENSSL
            if (ssl_) {
                bytes_read = SSL_read(ssl_, read_buffer_.data(),
                                      static_cast<int>(read_buffer_.size()));
            } else
#endif
            {
                bytes_read = ::recv(socket_,
                                    reinterpret_cast<char*>(read_buffer_.data()),
                                    static_cast<int>(read_buffer_.size()), 0);
            }

            if (bytes_read <= 0) {
                return std::nullopt;
            }

            const auto count = static_cast<size_t>(bytes_read);
            bytes_received_.fetch_add(count, std::memory_order_relaxed);
            session_bytes_received_.fetch_add(count, std::memory_order_relaxed);

            // Append to buffer
            receive_buffer_.insert(receive_buffer_.end(),
                                   read_buffer_.begin(),
                                   read_buffer_.begin() + bytes_read);

            // Check for complete MLLP message using O(N) cursor scan
            auto msg = extract_message();
            if (msg) {
                return msg;
            }
        }
    }

    [[nodiscard]] std::optional<mllp_message> extract_message() {
        if (!frame_started_) {
            if (scan_pos_ >= receive_buffer_.size()) {
                return std::nullopt;
            }
            const void* found = std::memchr(
                receive_buffer_.data() + scan_pos_,
                static_cast<uint8_t>(MLLP_START_BYTE),
                receive_buffer_.size() - scan_pos_);
            if (!found) {
                // Discard leading garbage outside an MLLP frame
                reset_receive_buffer();
                return std::nullopt;
            }
            auto idx = static_cast<size_t>(
                static_cast<const uint8_t*>(found) - receive_buffer_.data());
            frame_started_ = true;
            frame_start_pos_ = idx + 1;
            scan_pos_ = frame_start_pos_;
        }

        if (receive_buffer_.size() < frame_start_pos_ + 2) {
            return std::nullopt;
        }

        size_t search_from =
            (scan_pos_ > frame_start_pos_) ? (scan_pos_ - 1) : frame_start_pos_;

        while (search_from + 1 < receive_buffer_.size()) {
            const void* found = std::memchr(
                receive_buffer_.data() + search_from,
                static_cast<uint8_t>(MLLP_END_BYTE),
                receive_buffer_.size() - 1 - search_from);
            if (!found) {
                scan_pos_ = receive_buffer_.size();
                return std::nullopt;
            }

            auto end_idx = static_cast<size_t>(
                static_cast<const uint8_t*>(found) - receive_buffer_.data());
            if (receive_buffer_[end_idx + 1] ==
                static_cast<uint8_t>(MLLP_CARRIAGE_RETURN)) {
                mllp_message msg;
                msg.content.assign(receive_buffer_.begin() + static_cast<std::ptrdiff_t>(frame_start_pos_),
                                   receive_buffer_.begin() + static_cast<std::ptrdiff_t>(end_idx));
                msg.received_at = std::chrono::system_clock::now();

                size_t consumed = end_idx + 2;
                if (consumed >= receive_buffer_.size()) {
                    reset_receive_buffer();
                } else {
                    size_t remaining = receive_buffer_.size() - consumed;
                    std::memmove(receive_buffer_.data(),
                                 receive_buffer_.data() + consumed, remaining);
                    receive_buffer_.resize(remaining);
                    frame_started_ = false;
                    frame_start_pos_ = 0;
                    scan_pos_ = 0;
                }
                return msg;
            }

            search_from = end_idx + 1;
        }

        scan_pos_ = receive_buffer_.size();
        return std::nullopt;
    }

    // =========================================================================
    // Member Variables
    // =========================================================================

    mllp_client_config config_;
    socket_t socket_ = INVALID_SOCKET_VALUE;

    // TLS state
#ifdef PACS_BRIDGE_HAS_OPENSSL
    shared_ssl_ctx_t ssl_ctx_;
    SSL* ssl_ = nullptr;
#else
    shared_ssl_ctx_t ssl_ctx_;
    void* ssl_ = nullptr;
#endif

    // Connection state
    mutable std::shared_mutex connection_mutex_;
    std::mutex send_mutex_;
    bool connected_ = false;

    // Session info
    static inline std::atomic<uint64_t> session_counter_{0};
    mllp_session_info session_info_;
    std::atomic<size_t> session_bytes_sent_{0};
    std::atomic<size_t> session_bytes_received_{0};

    // Reusable I/O buffers and MLLP framing cursor state
    std::vector<uint8_t> receive_buffer_;
    std::vector<uint8_t> read_buffer_;
    std::vector<uint8_t> send_buffer_;
    bool frame_started_ = false;
    size_t frame_start_pos_ = 0;
    size_t scan_pos_ = 0;

    // Atomic statistics
    std::atomic<size_t> messages_sent_{0};
    std::atomic<size_t> messages_received_{0};
    std::atomic<size_t> bytes_sent_{0};
    std::atomic<size_t> bytes_received_{0};
    std::atomic<size_t> send_errors_{0};
    std::atomic<size_t> connect_attempts_{0};
    std::atomic<size_t> connect_successes_{0};
    std::atomic<size_t> reconnections_{0};
    std::atomic<size_t> rtt_samples_{0};
    std::atomic<uint64_t> total_rtt_us_{0};
};

// =============================================================================
// MLLP Client Public Interface
// =============================================================================

mllp_client::mllp_client(const mllp_client_config& config)
    : pimpl_(std::make_unique<impl>(config)) {}

mllp_client::~mllp_client() = default;

mllp_client::mllp_client(mllp_client&&) noexcept = default;
mllp_client& mllp_client::operator=(mllp_client&&) noexcept = default;

std::expected<void, mllp_error> mllp_client::connect() {
    return pimpl_->connect();
}

void mllp_client::disconnect(bool graceful) {
    pimpl_->disconnect_internal(graceful);
}

bool mllp_client::is_connected() const noexcept {
    return pimpl_->is_connected();
}

std::expected<void, mllp_error> mllp_client::reconnect() {
    return pimpl_->reconnect();
}

std::expected<mllp_client::send_result, mllp_error>
mllp_client::send(const mllp_message& message) {
    return pimpl_->send(message);
}

std::expected<mllp_client::send_result, mllp_error>
mllp_client::send(std::string_view hl7_content) {
    return pimpl_->send(hl7_content);
}

std::future<std::expected<mllp_client::send_result, mllp_error>>
mllp_client::send_async(const mllp_message& message) {
    return pimpl_->send_async(message);
}

std::expected<void, mllp_error>
mllp_client::send_no_ack(const mllp_message& message) {
    return pimpl_->send_no_ack(message);
}

std::optional<mllp_session_info> mllp_client::session_info() const {
    return pimpl_->session_info();
}

const mllp_client_config& mllp_client::config() const noexcept {
    return pimpl_->config();
}

bool mllp_client::is_tls_active() const noexcept {
    return pimpl_->is_tls_active();
}

std::optional<std::string> mllp_client::tls_version() const {
    return pimpl_->tls_version();
}

std::optional<std::string> mllp_client::tls_cipher() const {
    return pimpl_->tls_cipher();
}

std::optional<security::certificate_info> mllp_client::server_certificate() const {
    return pimpl_->server_certificate();
}

mllp_client::statistics mllp_client::get_statistics() const {
    return pimpl_->get_statistics();
}

// =============================================================================
// MLLP Connection Pool Implementation
// =============================================================================

/**
 * @brief Private implementation of mllp_connection_pool
 *
 * Manages a pool of mllp_client connections for high-throughput scenarios.
 * Provides connection reuse, health checking, and automatic scaling.
 */
class mllp_connection_pool::impl {
public:
    explicit impl(const mllp_pool_config& config) : config_(config) {
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (config_.client_config.tls.enabled) {
            shared_ssl_ctx_ = create_shared_ssl_context(config_.client_config);
        }
#endif

        // Pre-create up to min_connections without unbounded retries on failure
        for (size_t i = 0; i < config_.min_connections; ++i) {
            auto client = make_client();
            if (!client->connect()) {
                break;
            }
            idle_connections_.push(std::move(client));
            total_created_++;
        }

        // Start health check
        running_.store(true, std::memory_order_release);
#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            schedule_health_check();
        } else {
            health_check_thread_ = std::thread([this] { health_check_loop(); });
        }
#else
        health_check_thread_ = std::thread([this] { health_check_loop(); });
#endif
    }

    ~impl() {
        {
            std::lock_guard lock(mutex_);
            running_.store(false, std::memory_order_release);
        }
        cv_.notify_all();

#ifndef PACS_BRIDGE_STANDALONE_BUILD
        // Wait for executor-based health check to complete safely
        if (config_.executor) {
            std::future<void> pending_future;
            {
                std::lock_guard flock(future_mutex_);
                pending_future = std::move(health_check_future_);
            }
            if (pending_future.valid()) {
                pending_future.wait_for(std::chrono::seconds{5});
            }
        }
#endif

        if (health_check_thread_.joinable()) {
            health_check_thread_.join();
        }

        // Move connections out under lock, then destroy outside lock
        std::queue<std::unique_ptr<mllp_client>> to_close;
        {
            std::lock_guard lock(mutex_);
            idle_connections_.swap(to_close);
            active_connections_.clear();
        }
        while (!to_close.empty()) {
            to_close.pop();
        }
    }

    [[nodiscard]] std::expected<mllp_client::send_result, mllp_error>
    send(const mllp_message& message) {
        // Acquire connection
        auto client = acquire_connection();
        if (!client) {
            return std::unexpected(mllp_error::connection_failed);
        }

        // Send message
        auto result = client->send(message);

        // Release connection
        release_connection(std::move(client));

        return result;
    }

    [[nodiscard]] pool_statistics statistics() const {
        std::lock_guard lock(mutex_);
        pool_statistics stats;
        stats.active_connections = active_connections_.size();
        stats.idle_connections = idle_connections_.size();
        stats.total_created = total_created_;
        stats.total_closed = total_closed_;
        stats.waiting_requests = waiting_count_;
        return stats;
    }

private:
    std::unique_ptr<mllp_client> make_client() {
        auto client = std::make_unique<mllp_client>(config_.client_config);
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (config_.client_config.tls.enabled) {
            shared_ssl_ctx_t ctx;
            {
                std::lock_guard ctx_lock(ssl_ctx_mutex_);
                if (!shared_ssl_ctx_) {
                    shared_ssl_ctx_ =
                        create_shared_ssl_context(config_.client_config);
                }
                ctx = shared_ssl_ctx_;
            }
            if (ctx) {
                client->pimpl_->set_shared_ssl_ctx(std::move(ctx));
            }
        }
#endif
        return client;
    }

    [[nodiscard]] std::unique_ptr<mllp_client> acquire_connection() {
        std::unique_lock lock(mutex_);

        waiting_count_++;

        // Wait for available connection or free capacity slot
        bool available = cv_.wait_for(lock, std::chrono::seconds{30}, [this] {
            return !running_.load(std::memory_order_acquire) ||
                   !idle_connections_.empty() ||
                   (idle_connections_.size() + active_connections_.size() +
                    pending_creates_) < config_.max_connections;
        });

        waiting_count_--;

        if (!running_.load(std::memory_order_acquire) || !available) {
            return nullptr;
        }

        // Get idle connection if available
        if (!idle_connections_.empty()) {
            auto client = std::move(idle_connections_.front());
            idle_connections_.pop();
            active_connections_.insert(client.get());
            return client;
        }

        // Reserve a creation slot and perform network connect outside mutex_
        if ((idle_connections_.size() + active_connections_.size() +
             pending_creates_) < config_.max_connections) {
            pending_creates_++;
            lock.unlock();

            auto client = make_client();
            bool connected = client->connect().has_value();

            lock.lock();
            pending_creates_--;

            if (!connected) {
                cv_.notify_one();
                return nullptr;
            }

            if (!running_.load(std::memory_order_acquire)) {
                total_closed_++;
                cv_.notify_all();
                return nullptr;
            }

            total_created_++;
            active_connections_.insert(client.get());
            return client;
        }

        return nullptr;
    }

    void release_connection(std::unique_ptr<mllp_client> client) {
        if (!client) return;

        std::unique_ptr<mllp_client> discarded;
        {
            std::lock_guard lock(mutex_);
            active_connections_.erase(client.get());

            if (client->is_connected() && running_.load(std::memory_order_acquire)) {
                idle_connections_.push(std::move(client));
                cv_.notify_one();
                return;
            }

            discarded = std::move(client);
            total_closed_++;
            cv_.notify_one();
        }
        // Destroy disconnected client outside mutex_
        discarded.reset();
    }

    void perform_health_check() {
        std::vector<std::unique_ptr<mllp_client>> stale_clients;
        size_t deficit = 0;

        {
            std::lock_guard lock(mutex_);
            if (!running_.load(std::memory_order_acquire)) {
                return;
            }

            // Separate healthy vs stale idle connections under lock
            std::queue<std::unique_ptr<mllp_client>> valid_connections;
            while (!idle_connections_.empty()) {
                auto client = std::move(idle_connections_.front());
                idle_connections_.pop();

                if (client->is_connected()) {
                    valid_connections.push(std::move(client));
                } else {
                    stale_clients.push_back(std::move(client));
                    total_closed_++;
                }
            }
            idle_connections_ = std::move(valid_connections);

            size_t current_total = idle_connections_.size() +
                                   active_connections_.size() +
                                   pending_creates_;
            size_t target = std::min(config_.min_connections, config_.max_connections);
            if (current_total < target) {
                deficit = target - current_total;
                pending_creates_ += deficit;
            }
        }

        // Close stale connections outside mutex_
        stale_clients.clear();

        // Replenish up to deficit outside mutex_, capping on first connect failure
        size_t remaining_slots = deficit;
        for (size_t i = 0; i < deficit; ++i) {
            if (!running_.load(std::memory_order_acquire)) {
                break;
            }

            auto client = make_client();
            if (!client->connect()) {
                // Stop retrying this cycle if backend is unreachable
                break;
            }

            std::lock_guard lock(mutex_);
            if (remaining_slots > 0) {
                pending_creates_--;
                remaining_slots--;
            }
            if (running_.load(std::memory_order_acquire)) {
                total_created_++;
                idle_connections_.push(std::move(client));
                cv_.notify_one();
            } else {
                total_closed_++;
            }
        }

        if (remaining_slots > 0) {
            std::lock_guard lock(mutex_);
            pending_creates_ -= remaining_slots;
            cv_.notify_all();
        }
    }

#ifndef PACS_BRIDGE_STANDALONE_BUILD
    /**
     * @brief Schedule health check using IExecutor with delayed execution
     */
    void schedule_health_check() {
        if (!running_.load(std::memory_order_acquire) || !config_.executor) {
            return;
        }

        auto delay = std::chrono::duration_cast<std::chrono::milliseconds>(
            config_.health_check_interval);

        auto job = std::make_unique<mllp_health_check_job>([this]() {
            if (!running_.load(std::memory_order_acquire)) {
                return;
            }

            perform_health_check();

            if (running_.load(std::memory_order_acquire)) {
                schedule_health_check();
            }
        });

        std::lock_guard flock(future_mutex_);
        if (!running_.load(std::memory_order_acquire)) {
            return;
        }
        auto result = config_.executor->execute_delayed(std::move(job), delay);
        if (result.is_ok()) {
            health_check_future_ = std::move(result.value());
        }
    }
#endif  // PACS_BRIDGE_STANDALONE_BUILD

    void health_check_loop() {
        while (running_.load(std::memory_order_acquire)) {
            {
                std::unique_lock lock(mutex_);
                cv_.wait_for(lock, config_.health_check_interval, [this] {
                    return !running_.load(std::memory_order_acquire);
                });
                if (!running_.load(std::memory_order_acquire)) {
                    break;
                }
            }

            perform_health_check();
        }
    }

    mllp_pool_config config_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;

    std::queue<std::unique_ptr<mllp_client>> idle_connections_;
    std::set<mllp_client*> active_connections_;
    size_t pending_creates_ = 0;

    std::atomic<bool> running_{false};
    std::thread health_check_thread_;

#ifdef PACS_BRIDGE_HAS_OPENSSL
    std::mutex ssl_ctx_mutex_;
    shared_ssl_ctx_t shared_ssl_ctx_;
#endif

#ifndef PACS_BRIDGE_STANDALONE_BUILD
    // Mutex-protected future for tracking executor-based health check job
    std::mutex future_mutex_;
    std::future<void> health_check_future_;
#endif

    size_t total_created_ = 0;
    size_t total_closed_ = 0;
    size_t waiting_count_ = 0;
};

// =============================================================================
// MLLP Connection Pool Public Interface
// =============================================================================

mllp_connection_pool::mllp_connection_pool(const mllp_pool_config& config)
    : pimpl_(std::make_unique<impl>(config)) {}

mllp_connection_pool::~mllp_connection_pool() = default;

std::expected<mllp_client::send_result, mllp_error>
mllp_connection_pool::send(const mllp_message& message) {
    return pimpl_->send(message);
}

mllp_connection_pool::pool_statistics mllp_connection_pool::statistics() const {
    return pimpl_->statistics();
}

}  // namespace pacs::bridge::mllp
