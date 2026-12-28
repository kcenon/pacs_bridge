/**
 * @file subscription_manager.cpp
 * @brief FHIR Subscription manager implementation
 *
 * Implements the Subscription manager and handler for FHIR R4.
 *
 * @see include/pacs/bridge/fhir/subscription_manager.h
 * @see https://github.com/kcenon/pacs_bridge/issues/36
 */

#include "pacs/bridge/fhir/subscription_manager.h"

#include "pacs/bridge/fhir/imaging_study_resource.h"
#include "pacs/bridge/fhir/patient_resource.h"
#include "pacs/bridge/fhir/service_request_resource.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <future>
#include <iomanip>
#include <limits>
#include <mutex>
#include <queue>
#include <random>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

// Platform-specific socket headers
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

// OpenSSL headers for HTTPS support
#ifdef PACS_BRIDGE_HAS_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

namespace pacs::bridge::fhir {

// =============================================================================
// IExecutor Job Implementations (when available)
// =============================================================================

#ifndef PACS_BRIDGE_STANDALONE_BUILD

/**
 * @brief Job implementation for subscription delivery execution
 *
 * Wraps a single delivery iteration for execution via IExecutor.
 */
class subscription_delivery_job : public kcenon::common::interfaces::IJob {
public:
    explicit subscription_delivery_job(std::function<void()> work_func)
        : work_func_(std::move(work_func)) {}

    kcenon::common::VoidResult execute() override {
        if (work_func_) {
            work_func_();
        }
        return {};
    }

    std::string get_name() const override { return "subscription_delivery"; }

private:
    std::function<void()> work_func_;
};

/**
 * @brief Job implementation for subscription retry execution
 *
 * Wraps periodic retry operations for execution via IExecutor.
 */
class subscription_retry_job : public kcenon::common::interfaces::IJob {
public:
    explicit subscription_retry_job(std::function<void()> retry_func)
        : retry_func_(std::move(retry_func)) {}

    kcenon::common::VoidResult execute() override {
        if (retry_func_) {
            retry_func_();
        }
        return {};
    }

    std::string get_name() const override { return "subscription_retry"; }

private:
    std::function<void()> retry_func_;
};

#endif  // PACS_BRIDGE_STANDALONE_BUILD

// =============================================================================
// Utility Functions
// =============================================================================

namespace {

std::string generate_uuid() {
    static std::random_device rd;
    static std::mt19937 gen(rd());
    static std::uniform_int_distribution<uint32_t> dis;

    std::ostringstream ss;
    ss << std::hex << std::setfill('0');
    ss << std::setw(8) << dis(gen) << "-";
    ss << std::setw(4) << (dis(gen) & 0xFFFF) << "-";
    ss << std::setw(4) << ((dis(gen) & 0x0FFF) | 0x4000) << "-";
    ss << std::setw(4) << ((dis(gen) & 0x3FFF) | 0x8000) << "-";
    ss << std::setw(8) << dis(gen) << std::setw(4) << (dis(gen) & 0xFFFF);
    return ss.str();
}

std::string to_lower_ascii(std::string_view input) {
    std::string result;
    result.reserve(input.size());
    for (char ch : input) {
        result.push_back(
            static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return result;
}

std::string trim_ows(std::string_view input) {
    size_t start = 0;
    while (start < input.size() &&
           (input[start] == ' ' || input[start] == '\t')) {
        ++start;
    }
    size_t end = input.size();
    while (end > start &&
           (input[end - 1] == ' ' || input[end - 1] == '\t')) {
        --end;
    }
    return std::string(input.substr(start, end - start));
}

bool has_ctl_crlf_or_nul(std::string_view input) noexcept {
    for (char ch : input) {
        if (ch == '\r' || ch == '\n' || ch == '\0') {
            return true;
        }
    }
    return false;
}

class serialized_fhir_resource final : public fhir_resource {
public:
    serialized_fhir_resource(resource_type kind,
                             std::string type_name_str,
                             std::string id_str,
                             std::string version_str,
                             std::string json_str)
        : kind_(kind),
          type_name_(std::move(type_name_str)),
          json_(std::move(json_str)) {
        set_id(std::move(id_str));
        if (!version_str.empty()) {
            set_version_id(std::move(version_str));
        }
    }

    [[nodiscard]] resource_type type() const noexcept override { return kind_; }
    [[nodiscard]] std::string type_name() const override { return type_name_; }
    [[nodiscard]] std::string to_json() const override { return json_; }
    [[nodiscard]] bool validate() const override { return !json_.empty(); }

private:
    resource_type kind_;
    std::string type_name_;
    std::string json_;
};

#ifdef _WIN32
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
#else
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
#endif

constexpr size_t kMaxHttpHeaderBytes = 64 * 1024;
constexpr size_t kMaxHttpBodyBytes = 4 * 1024 * 1024;
constexpr size_t kIoChunkBytes = 64 * 1024;

void close_socket_fd(socket_t sock) noexcept {
    if (sock != kInvalidSocket) {
#ifdef _WIN32
        ::closesocket(sock);
#else
        ::close(sock);
#endif
    }
}

class scoped_socket {
public:
    scoped_socket() = default;
    explicit scoped_socket(socket_t sock) noexcept : sock_(sock) {}
    ~scoped_socket() { reset(); }

    scoped_socket(const scoped_socket&) = delete;
    scoped_socket& operator=(const scoped_socket&) = delete;

    scoped_socket(scoped_socket&& other) noexcept : sock_(other.sock_) {
        other.sock_ = kInvalidSocket;
    }

    scoped_socket& operator=(scoped_socket&& other) noexcept {
        if (this != &other) {
            reset();
            sock_ = other.sock_;
            other.sock_ = kInvalidSocket;
        }
        return *this;
    }

    [[nodiscard]] socket_t get() const noexcept { return sock_; }
    [[nodiscard]] bool valid() const noexcept { return sock_ != kInvalidSocket; }

    void reset(socket_t sock = kInvalidSocket) noexcept {
        if (sock_ != kInvalidSocket) {
            close_socket_fd(sock_);
        }
        sock_ = sock;
    }

private:
    socket_t sock_ = kInvalidSocket;
};

struct addrinfo_deleter {
    void operator()(struct addrinfo* info) const noexcept {
        if (info != nullptr) {
            ::freeaddrinfo(info);
        }
    }
};
using scoped_addrinfo = std::unique_ptr<struct addrinfo, addrinfo_deleter>;

bool ensure_networking_initialized() {
#ifdef _WIN32
    static std::once_flag init_flag;
    static bool initialized = false;
    std::call_once(init_flag, []() {
        WSADATA wsa_data{};
        initialized = (WSAStartup(MAKEWORD(2, 2), &wsa_data) == 0);
    });
    return initialized;
#else
    return true;
#endif
}

bool set_socket_nonblocking(socket_t sock) noexcept {
#ifdef _WIN32
    u_long mode = 1;
    return ::ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    int flags = ::fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return ::fcntl(sock, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

int remaining_timeout_ms(
    std::chrono::steady_clock::time_point deadline) noexcept {
    auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - now)
                         .count();
    if (remaining <= 0) {
        return 1;
    }
    constexpr auto kMaxInt =
        static_cast<decltype(remaining)>(std::numeric_limits<int>::max());
    return static_cast<int>(std::min(remaining, kMaxInt));
}

int wait_socket_ready(
    socket_t sock,
    bool for_write,
    std::chrono::steady_clock::time_point deadline) noexcept {
#ifdef _WIN32
    int timeout_ms = remaining_timeout_ms(deadline);
    if (timeout_ms <= 0) {
        return 0;
    }
    fd_set read_fds;
    fd_set write_fds;
    fd_set except_fds;
    FD_ZERO(&read_fds);
    FD_ZERO(&write_fds);
    FD_ZERO(&except_fds);
    if (for_write) {
        FD_SET(sock, &write_fds);
    } else {
        FD_SET(sock, &read_fds);
    }
    FD_SET(sock, &except_fds);

    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int rc = ::select(0,
                      for_write ? nullptr : &read_fds,
                      for_write ? &write_fds : nullptr,
                      &except_fds,
                      &tv);
    return rc > 0 ? 1 : rc;
#else
    while (true) {
        int timeout_ms = remaining_timeout_ms(deadline);
        if (timeout_ms <= 0) {
            return 0;
        }
        struct pollfd pfd {};
        pfd.fd = sock;
        pfd.events = for_write ? POLLOUT : POLLIN;
        int rc = ::poll(&pfd, 1, timeout_ms);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return rc > 0 ? 1 : rc;
    }
#endif
}

struct parsed_http_url {
    bool use_tls = false;
    std::string host;
    std::string host_header;
    uint16_t port = 80;
    std::string target;
};

bool parse_port_number(std::string_view port_str, uint16_t& port_out) noexcept {
    if (port_str.empty() || port_str.size() > 5) {
        return false;
    }
    unsigned long value = 0;
    for (char ch : port_str) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10 + static_cast<unsigned long>(ch - '0');
    }
    if (value < 1 || value > 65535) {
        return false;
    }
    port_out = static_cast<uint16_t>(value);
    return true;
}

bool parse_http_url(std::string_view url,
                    parsed_http_url& out,
                    std::string& error_out) {
    if (url.empty() || has_ctl_crlf_or_nul(url)) {
        error_out = "Invalid URL";
        return false;
    }

    auto scheme_sep = url.find("://");
    if (scheme_sep == std::string_view::npos || scheme_sep == 0) {
        error_out = "Invalid URL: missing scheme";
        return false;
    }

    std::string scheme = to_lower_ascii(url.substr(0, scheme_sep));
    uint16_t default_port = 80;
    if (scheme == "http") {
        out.use_tls = false;
        default_port = 80;
    } else if (scheme == "https") {
        out.use_tls = true;
        default_port = 443;
    } else {
        error_out = "Unsupported URL scheme: " + scheme;
        return false;
    }

    std::string_view rest = url.substr(scheme_sep + 3);
    auto fragment_pos = rest.find('#');
    if (fragment_pos != std::string_view::npos) {
        rest = rest.substr(0, fragment_pos);
    }

    auto slash_pos = rest.find('/');
    auto query_pos = rest.find('?');

    std::string_view authority;
    if (slash_pos == std::string_view::npos &&
        query_pos == std::string_view::npos) {
        authority = rest;
        out.target = "/";
    } else if (slash_pos != std::string_view::npos &&
               (query_pos == std::string_view::npos || slash_pos < query_pos)) {
        authority = rest.substr(0, slash_pos);
        out.target = std::string(rest.substr(slash_pos));
    } else {
        authority = rest.substr(0, query_pos);
        out.target = "/" + std::string(rest.substr(query_pos));
    }

    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        error_out = "Invalid URL authority";
        return false;
    }

    for (char ch : authority) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0 ||
            static_cast<unsigned char>(ch) < 0x20) {
            error_out = "Invalid character in URL authority";
            return false;
        }
    }
    for (char ch : out.target) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0 ||
            static_cast<unsigned char>(ch) < 0x20) {
            error_out = "Invalid character in URL path";
            return false;
        }
    }

    out.port = default_port;
    if (authority.front() == '[') {
        auto close_bracket = authority.find(']');
        if (close_bracket == std::string_view::npos || close_bracket == 1) {
            error_out = "Invalid IPv6 host in URL";
            return false;
        }
        out.host = std::string(authority.substr(1, close_bracket - 1));
        std::string_view suffix = authority.substr(close_bracket + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':' ||
                !parse_port_number(suffix.substr(1), out.port)) {
                error_out = "Invalid port in URL";
                return false;
            }
        }
        out.host_header = (out.port == default_port)
                              ? ("[" + out.host + "]")
                              : ("[" + out.host + "]:" + std::to_string(out.port));
    } else {
        auto first_colon = authority.find(':');
        auto last_colon = authority.rfind(':');
        if (first_colon != last_colon) {
            error_out = "Invalid host in URL";
            return false;
        }
        if (first_colon != std::string_view::npos) {
            out.host = std::string(authority.substr(0, first_colon));
            if (!parse_port_number(authority.substr(first_colon + 1), out.port)) {
                error_out = "Invalid port in URL";
                return false;
            }
        } else {
            out.host = std::string(authority);
        }
        if (out.host.empty()) {
            error_out = "Empty host in URL";
            return false;
        }
        out.host_header = (out.port == default_port)
                              ? out.host
                              : (out.host + ":" + std::to_string(out.port));
    }

    return true;
}

scoped_socket connect_tcp_with_deadline(
    const std::string& host,
    uint16_t port,
    std::chrono::steady_clock::time_point deadline,
    std::string& error_out) {
    if (!ensure_networking_initialized()) {
        error_out = "Failed to initialize platform networking";
        return {};
    }

    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    struct addrinfo* raw_info = nullptr;
    std::string port_str = std::to_string(port);
    int gai_rc = ::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &raw_info);
    if (gai_rc != 0 || raw_info == nullptr) {
        error_out = "DNS resolution failed for host: " + host;
        return {};
    }
    scoped_addrinfo info(raw_info);

    bool saw_timeout = false;
    for (struct addrinfo* p = info.get(); p != nullptr; p = p->ai_next) {
        if (std::chrono::steady_clock::now() >= deadline) {
            saw_timeout = true;
            break;
        }

        scoped_socket sock(::socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (!sock.valid()) {
            continue;
        }

#ifdef SO_NOSIGPIPE
        int one = 1;
        (void)::setsockopt(sock.get(), SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

        if (!set_socket_nonblocking(sock.get())) {
            continue;
        }

#ifdef _WIN32
        int rc = ::connect(sock.get(), p->ai_addr, static_cast<int>(p->ai_addrlen));
#else
        int rc = ::connect(sock.get(), p->ai_addr,
                           static_cast<socklen_t>(p->ai_addrlen));
#endif
        if (rc == 0) {
            return sock;
        }

#ifdef _WIN32
        bool in_progress = (WSAGetLastError() == WSAEWOULDBLOCK);
#else
        bool in_progress = (errno == EINPROGRESS);
#endif
        if (!in_progress) {
            continue;
        }

        int wait_rc = wait_socket_ready(sock.get(), true, deadline);
        if (wait_rc == 0) {
            saw_timeout = true;
            break;
        }
        if (wait_rc < 0) {
            continue;
        }

        int so_err = 0;
#ifdef _WIN32
        int opt_len = static_cast<int>(sizeof(so_err));
        int opt_rc = ::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR,
                                  reinterpret_cast<char*>(&so_err), &opt_len);
#else
        socklen_t opt_len = static_cast<socklen_t>(sizeof(so_err));
        int opt_rc = ::getsockopt(sock.get(), SOL_SOCKET, SO_ERROR,
                                  &so_err, &opt_len);
#endif
        if (opt_rc == 0 && so_err == 0) {
            return sock;
        }
    }

    error_out = saw_timeout
                    ? ("Connection timed out to " + host + ":" + port_str)
                    : ("Failed to connect to " + host + ":" + port_str);
    return {};
}

#ifdef PACS_BRIDGE_HAS_OPENSSL
struct ssl_ctx_deleter {
    void operator()(SSL_CTX* ctx) const noexcept {
        if (ctx != nullptr) {
            SSL_CTX_free(ctx);
        }
    }
};

struct ssl_deleter {
    void operator()(SSL* ssl) const noexcept {
        if (ssl != nullptr) {
            SSL_free(ssl);
        }
    }
};

using scoped_ssl_ctx = std::unique_ptr<SSL_CTX, ssl_ctx_deleter>;
using scoped_ssl = std::unique_ptr<SSL, ssl_deleter>;

std::string get_openssl_error_string() {
    unsigned long err_code = ERR_get_error();
    if (err_code == 0) {
        return "unknown TLS error";
    }
    char buffer[256];
    ERR_error_string_n(err_code, buffer, sizeof(buffer));
    return std::string(buffer);
}
#endif

class http_transport {
public:
    explicit http_transport(scoped_socket sock) noexcept
        : sock_(std::move(sock)) {}

    ~http_transport() {
#ifdef PACS_BRIDGE_HAS_OPENSSL
        if (ssl_) {
            (void)SSL_shutdown(ssl_.get());
        }
#endif
    }

    http_transport(const http_transport&) = delete;
    http_transport& operator=(const http_transport&) = delete;

    bool enable_tls(const std::string& host,
                    std::chrono::steady_clock::time_point deadline,
                    std::string& error_out) {
#ifdef PACS_BRIDGE_HAS_OPENSSL
        ERR_clear_error();
        scoped_ssl_ctx ctx(SSL_CTX_new(TLS_client_method()));
        if (!ctx) {
            error_out = "Failed to create SSL_CTX: " + get_openssl_error_string();
            return false;
        }

        if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION) != 1) {
            error_out = "Failed to set minimum TLS version";
            return false;
        }

        (void)SSL_CTX_set_default_verify_paths(ctx.get());
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);

        scoped_ssl ssl(SSL_new(ctx.get()));
        if (!ssl) {
            error_out = "Failed to create SSL object: " + get_openssl_error_string();
            return false;
        }

        if (SSL_set_fd(ssl.get(), static_cast<int>(sock_.get())) != 1) {
            error_out = "Failed to attach socket to SSL";
            return false;
        }

        if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl.get()),
                                          host.c_str()) != 1) {
            std::string sni_host = host;
            if (SSL_set_tlsext_host_name(ssl.get(), sni_host.data()) != 1 ||
                X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl.get()),
                                            host.c_str(), host.size()) != 1) {
                error_out = "Failed to configure TLS hostname verification";
                return false;
            }
        }

        while (true) {
            if (std::chrono::steady_clock::now() >= deadline) {
                error_out = "TLS handshake timed out";
                return false;
            }

            int rc = SSL_connect(ssl.get());
            if (rc == 1) {
                ctx_ = std::move(ctx);
                ssl_ = std::move(ssl);
                return true;
            }

            int ssl_err = SSL_get_error(ssl.get(), rc);
            if (ssl_err == SSL_ERROR_WANT_READ ||
                ssl_err == SSL_ERROR_WANT_WRITE) {
                int wait_rc = wait_socket_ready(
                    sock_.get(), ssl_err == SSL_ERROR_WANT_WRITE, deadline);
                if (wait_rc == 0) {
                    error_out = "TLS handshake timed out";
                    return false;
                }
                if (wait_rc < 0) {
                    error_out = "Socket poll failed during TLS handshake";
                    return false;
                }
                continue;
            }

            long verify_rc = SSL_get_verify_result(ssl.get());
            if (verify_rc != X509_V_OK) {
                error_out = std::string("TLS certificate verification failed: ") +
                            X509_verify_cert_error_string(verify_rc);
            } else {
                error_out = "TLS handshake failed: " + get_openssl_error_string();
            }
            return false;
        }
#else
        (void)host;
        (void)deadline;
        error_out = "HTTPS delivery requires OpenSSL support (BRIDGE_ENABLE_TLS)";
        return false;
#endif
    }

    bool write_all(std::string_view data,
                   std::chrono::steady_clock::time_point deadline,
                   std::string& error_out) {
        size_t offset = 0;
        while (offset < data.size()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                error_out = "HTTP request write timed out";
                return false;
            }

            size_t chunk = std::min<size_t>(data.size() - offset, kIoChunkBytes);
            const char* ptr = data.data() + offset;

#ifdef PACS_BRIDGE_HAS_OPENSSL
            if (ssl_) {
                int written = SSL_write(ssl_.get(), ptr, static_cast<int>(chunk));
                if (written > 0) {
                    offset += static_cast<size_t>(written);
                    continue;
                }
                int ssl_err = SSL_get_error(ssl_.get(), written);
                if (ssl_err == SSL_ERROR_WANT_READ ||
                    ssl_err == SSL_ERROR_WANT_WRITE) {
                    int wait_rc = wait_socket_ready(
                        sock_.get(), ssl_err == SSL_ERROR_WANT_WRITE, deadline);
                    if (wait_rc == 0) {
                        error_out = "HTTP request write timed out";
                        return false;
                    }
                    if (wait_rc < 0) {
                        error_out = "Socket error during TLS write";
                        return false;
                    }
                    continue;
                }
                error_out = "TLS write failed: " + get_openssl_error_string();
                return false;
            }
#endif

#ifdef _WIN32
            int written = ::send(sock_.get(), ptr, static_cast<int>(chunk), 0);
            if (written > 0) {
                offset += static_cast<size_t>(written);
                continue;
            }
            if (written < 0 && WSAGetLastError() == WSAEWOULDBLOCK) {
                int wait_rc = wait_socket_ready(sock_.get(), true, deadline);
                if (wait_rc == 0) {
                    error_out = "HTTP request write timed out";
                    return false;
                }
                if (wait_rc < 0) {
                    error_out = "Socket error during write";
                    return false;
                }
                continue;
            }
#else
            int send_flags = 0;
#ifdef MSG_NOSIGNAL
            send_flags = MSG_NOSIGNAL;
#endif
            ssize_t written = ::send(sock_.get(), ptr, chunk, send_flags);
            if (written > 0) {
                offset += static_cast<size_t>(written);
                continue;
            }
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                int wait_rc = wait_socket_ready(sock_.get(), true, deadline);
                if (wait_rc == 0) {
                    error_out = "HTTP request write timed out";
                    return false;
                }
                if (wait_rc < 0) {
                    error_out = "Socket error during write";
                    return false;
                }
                continue;
            }
#endif
            error_out = "Socket write failed";
            return false;
        }
        return true;
    }

    size_t read_some(char* buf,
                     size_t max_len,
                     std::chrono::steady_clock::time_point deadline,
                     bool& eof,
                     std::string& error_out) {
        eof = false;
        size_t chunk = std::min<size_t>(max_len, kIoChunkBytes);

        while (true) {
            if (std::chrono::steady_clock::now() >= deadline) {
                error_out = "HTTP response read timed out";
                return 0;
            }

#ifdef PACS_BRIDGE_HAS_OPENSSL
            if (ssl_) {
                int n = SSL_read(ssl_.get(), buf, static_cast<int>(chunk));
                if (n > 0) {
                    return static_cast<size_t>(n);
                }
                int ssl_err = SSL_get_error(ssl_.get(), n);
                if (ssl_err == SSL_ERROR_ZERO_RETURN) {
                    eof = true;
                    return 0;
                }
                if (ssl_err == SSL_ERROR_SYSCALL && n == 0 &&
                    ERR_peek_error() == 0) {
                    eof = true;
                    return 0;
                }
                if (ssl_err == SSL_ERROR_WANT_READ ||
                    ssl_err == SSL_ERROR_WANT_WRITE) {
                    int wait_rc = wait_socket_ready(
                        sock_.get(), ssl_err == SSL_ERROR_WANT_WRITE, deadline);
                    if (wait_rc == 0) {
                        error_out = "HTTP response read timed out";
                        return 0;
                    }
                    if (wait_rc < 0) {
                        error_out = "Socket error during TLS read";
                        return 0;
                    }
                    continue;
                }
                error_out = "TLS read failed: " + get_openssl_error_string();
                return 0;
            }
#endif

#ifdef _WIN32
            int n = ::recv(sock_.get(), buf, static_cast<int>(chunk), 0);
            if (n > 0) {
                return static_cast<size_t>(n);
            }
            if (n == 0) {
                eof = true;
                return 0;
            }
            if (WSAGetLastError() == WSAEWOULDBLOCK) {
                int wait_rc = wait_socket_ready(sock_.get(), false, deadline);
                if (wait_rc == 0) {
                    error_out = "HTTP response read timed out";
                    return 0;
                }
                if (wait_rc < 0) {
                    error_out = "Socket error during read";
                    return 0;
                }
                continue;
            }
#else
            ssize_t n = ::recv(sock_.get(), buf, chunk, 0);
            if (n > 0) {
                return static_cast<size_t>(n);
            }
            if (n == 0) {
                eof = true;
                return 0;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                int wait_rc = wait_socket_ready(sock_.get(), false, deadline);
                if (wait_rc == 0) {
                    error_out = "HTTP response read timed out";
                    return 0;
                }
                if (wait_rc < 0) {
                    error_out = "Socket error during read";
                    return 0;
                }
                continue;
            }
#endif
            error_out = "Socket read failed";
            return 0;
        }
    }

private:
    scoped_socket sock_;
#ifdef PACS_BRIDGE_HAS_OPENSSL
    scoped_ssl_ctx ctx_;
    scoped_ssl ssl_;
#endif
};

bool parse_status_code(std::string_view status_line, int& status_out) noexcept {
    if (status_line.size() < 12 || status_line.substr(0, 7) != "HTTP/1.") {
        return false;
    }
    if (status_line[7] != '0' && status_line[7] != '1') {
        return false;
    }
    size_t pos = 8;
    if (pos >= status_line.size() || status_line[pos] != ' ') {
        return false;
    }
    while (pos < status_line.size() && status_line[pos] == ' ') {
        ++pos;
    }
    if (pos + 3 > status_line.size()) {
        return false;
    }
    int code = 0;
    for (size_t i = 0; i < 3; ++i) {
        char ch = status_line[pos + i];
        if (ch < '0' || ch > '9') {
            return false;
        }
        code = code * 10 + (ch - '0');
    }
    if (pos + 3 < status_line.size() && status_line[pos + 3] != ' ') {
        return false;
    }
    if (code < 100 || code > 599) {
        return false;
    }
    status_out = code;
    return true;
}

bool parse_decimal_size(std::string_view value, size_t& size_out) noexcept {
    if (value.empty()) {
        return false;
    }
    size_t result = 0;
    for (char ch : value) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        size_t digit = static_cast<size_t>(ch - '0');
        if (result > (std::numeric_limits<size_t>::max() - digit) / 10) {
            return false;
        }
        result = result * 10 + digit;
    }
    size_out = result;
    return true;
}

bool parse_hex_size(std::string_view value, size_t& size_out) noexcept {
    auto semi = value.find(';');
    if (semi != std::string_view::npos) {
        value = value.substr(0, semi);
    }
    std::string trimmed = trim_ows(value);
    if (trimmed.empty()) {
        return false;
    }
    size_t result = 0;
    for (char ch : trimmed) {
        size_t digit = 0;
        if (ch >= '0' && ch <= '9') {
            digit = static_cast<size_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            digit = static_cast<size_t>(ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            digit = static_cast<size_t>(ch - 'A' + 10);
        } else {
            return false;
        }
        if (result > (std::numeric_limits<size_t>::max() - digit) / 16) {
            return false;
        }
        result = result * 16 + digit;
    }
    size_out = result;
    return true;
}

bool read_until_delimiter(http_transport& transport,
                          std::string& buffer,
                          std::string_view delimiter,
                          size_t max_bytes,
                          std::chrono::steady_clock::time_point deadline,
                          size_t& pos_out,
                          std::string& error_out) {
    char tmp[4096];
    while (true) {
        auto pos = buffer.find(delimiter);
        if (pos != std::string::npos) {
            pos_out = pos;
            return true;
        }
        if (buffer.size() >= max_bytes) {
            error_out = "HTTP response exceeded maximum allowed size";
            return false;
        }
        bool eof = false;
        size_t to_read = std::min<size_t>(sizeof(tmp), max_bytes - buffer.size());
        size_t n = transport.read_some(tmp, to_read, deadline, eof, error_out);
        if (n > 0) {
            buffer.append(tmp, n);
            continue;
        }
        if (eof) {
            error_out = "Unexpected EOF while reading HTTP response";
        }
        return false;
    }
}

bool read_exact_bytes(http_transport& transport,
                      std::string& buffer,
                      size_t count,
                      std::chrono::steady_clock::time_point deadline,
                      std::string& out,
                      std::string& error_out) {
    char tmp[4096];
    while (buffer.size() < count) {
        bool eof = false;
        size_t to_read = std::min<size_t>(sizeof(tmp), count - buffer.size());
        size_t n = transport.read_some(tmp, to_read, deadline, eof, error_out);
        if (n > 0) {
            buffer.append(tmp, n);
            continue;
        }
        if (eof) {
            error_out = "Incomplete HTTP response body";
        }
        return false;
    }
    out.append(buffer.data(), count);
    buffer.erase(0, count);
    return true;
}

bool read_chunked_body(http_transport& transport,
                       std::string& buffer,
                       std::chrono::steady_clock::time_point deadline,
                       std::string& body_out,
                       std::string& error_out) {
    while (true) {
        size_t line_end = 0;
        if (!read_until_delimiter(transport, buffer, "\r\n",
                                  kMaxHttpHeaderBytes, deadline, line_end,
                                  error_out)) {
            return false;
        }
        std::string size_line = buffer.substr(0, line_end);
        buffer.erase(0, line_end + 2);

        size_t chunk_size = 0;
        if (!parse_hex_size(size_line, chunk_size)) {
            error_out = "Malformed HTTP chunk size";
            return false;
        }

        if (chunk_size == 0) {
            // Consume optional trailers terminated by an empty line
            while (true) {
                size_t trailer_end = 0;
                if (!read_until_delimiter(transport, buffer, "\r\n",
                                          kMaxHttpHeaderBytes, deadline,
                                          trailer_end, error_out)) {
                    return false;
                }
                buffer.erase(0, trailer_end + 2);
                if (trailer_end == 0) {
                    return true;
                }
            }
        }

        if (chunk_size > kMaxHttpBodyBytes - body_out.size()) {
            error_out = "HTTP chunked response body exceeded maximum size";
            return false;
        }

        if (!read_exact_bytes(transport, buffer, chunk_size, deadline, body_out,
                              error_out)) {
            return false;
        }

        std::string crlf;
        if (!read_exact_bytes(transport, buffer, 2, deadline, crlf, error_out)) {
            return false;
        }
        if (crlf != "\r\n") {
            error_out = "Malformed HTTP chunk terminator";
            return false;
        }
    }
}

}  // namespace

// =============================================================================
// In-Memory Subscription Storage Implementation
// =============================================================================

class in_memory_subscription_storage::impl {
public:
    mutable std::shared_mutex mutex;
    std::unordered_map<std::string, std::string> subscriptions;  // id -> JSON
};

in_memory_subscription_storage::in_memory_subscription_storage()
    : pimpl_(std::make_unique<impl>()) {}

in_memory_subscription_storage::~in_memory_subscription_storage() = default;

bool in_memory_subscription_storage::store(
    const std::string& id,
    const subscription_resource& subscription) {
    std::unique_lock lock(pimpl_->mutex);
    pimpl_->subscriptions[id] = subscription.to_json();
    return true;
}

std::unique_ptr<subscription_resource> in_memory_subscription_storage::get(
    const std::string& id) const {
    std::shared_lock lock(pimpl_->mutex);
    auto it = pimpl_->subscriptions.find(id);
    if (it == pimpl_->subscriptions.end()) {
        return nullptr;
    }
    return subscription_resource::from_json(it->second);
}

bool in_memory_subscription_storage::update(
    const std::string& id,
    const subscription_resource& subscription) {
    std::unique_lock lock(pimpl_->mutex);
    auto it = pimpl_->subscriptions.find(id);
    if (it == pimpl_->subscriptions.end()) {
        return false;
    }
    it->second = subscription.to_json();
    return true;
}

bool in_memory_subscription_storage::remove(const std::string& id) {
    std::unique_lock lock(pimpl_->mutex);
    return pimpl_->subscriptions.erase(id) > 0;
}

std::vector<std::unique_ptr<subscription_resource>>
in_memory_subscription_storage::get_active() const {
    std::vector<std::unique_ptr<subscription_resource>> result;
    std::shared_lock lock(pimpl_->mutex);

    for (const auto& [id, json] : pimpl_->subscriptions) {
        auto sub = subscription_resource::from_json(json);
        if (sub && sub->status() == subscription_status::active) {
            result.push_back(std::move(sub));
        }
    }

    return result;
}

std::vector<std::unique_ptr<subscription_resource>>
in_memory_subscription_storage::get_by_resource_type(
    const std::string& resource_type) const {
    std::vector<std::unique_ptr<subscription_resource>> result;
    std::shared_lock lock(pimpl_->mutex);

    for (const auto& [id, json] : pimpl_->subscriptions) {
        auto sub = subscription_resource::from_json(json);
        if (sub && sub->status() == subscription_status::active) {
            auto criteria = parse_subscription_criteria(sub->criteria());
            if (criteria && criteria->resource_type == resource_type) {
                result.push_back(std::move(sub));
            }
        }
    }

    return result;
}

std::vector<std::string> in_memory_subscription_storage::keys() const {
    std::vector<std::string> result;
    std::shared_lock lock(pimpl_->mutex);
    result.reserve(pimpl_->subscriptions.size());

    for (const auto& [id, json] : pimpl_->subscriptions) {
        result.push_back(id);
    }

    return result;
}

void in_memory_subscription_storage::clear() {
    std::unique_lock lock(pimpl_->mutex);
    pimpl_->subscriptions.clear();
}

// =============================================================================
// HTTP Client Implementation
// =============================================================================

/**
 * @brief Cross-platform HTTP/1.1 client for REST-hook delivery
 *
 * Uses BSD sockets / WinSock2 for `http://` endpoints and OpenSSL TLS 1.2+
 * with peer certificate verification for `https://` endpoints when built
 * with `PACS_BRIDGE_HAS_OPENSSL`.
 */
class socket_http_client final : public http_client {
public:
    response post(
        const std::string& url,
        const std::string& body,
        const std::map<std::string, std::string>& headers,
        std::chrono::milliseconds timeout) override {
        response resp;
        resp.status_code = 0;

        if (timeout <= std::chrono::milliseconds::zero()) {
            resp.error = "Request timeout must be positive";
            return resp;
        }

        parsed_http_url parsed;
        std::string parse_err;
        if (!parse_http_url(url, parsed, parse_err)) {
            resp.error = std::move(parse_err);
            return resp;
        }

        for (const auto& [key, value] : headers) {
            if (key.empty() || has_ctl_crlf_or_nul(key) ||
                has_ctl_crlf_or_nul(value)) {
                resp.error = "Invalid HTTP header";
                return resp;
            }
        }

#ifndef PACS_BRIDGE_HAS_OPENSSL
        if (parsed.use_tls) {
            resp.error =
                "HTTPS delivery requires OpenSSL support (BRIDGE_ENABLE_TLS)";
            return resp;
        }
#endif

        auto deadline = std::chrono::steady_clock::now() + timeout;

        std::string io_err;
        scoped_socket sock =
            connect_tcp_with_deadline(parsed.host, parsed.port, deadline, io_err);
        if (!sock.valid()) {
            resp.error = std::move(io_err);
            return resp;
        }

        http_transport transport(std::move(sock));
        if (parsed.use_tls) {
            if (!transport.enable_tls(parsed.host, deadline, io_err)) {
                resp.error = std::move(io_err);
                return resp;
            }
        }

        // Format HTTP/1.1 POST request
        std::ostringstream req;
        req << "POST " << parsed.target << " HTTP/1.1\r\n";
        req << "Host: " << parsed.host_header << "\r\n";

        bool has_content_type = false;
        bool has_user_agent = false;
        bool has_accept = false;

        for (const auto& [key, value] : headers) {
            std::string lower_key = to_lower_ascii(key);
            if (lower_key == "host" || lower_key == "content-length" ||
                lower_key == "connection") {
                continue;
            }
            if (lower_key == "content-type") {
                has_content_type = true;
            } else if (lower_key == "user-agent") {
                has_user_agent = true;
            } else if (lower_key == "accept") {
                has_accept = true;
            }
            req << key << ": " << value << "\r\n";
        }

        if (!has_content_type) {
            req << "Content-Type: application/fhir+json\r\n";
        }
        if (!has_user_agent) {
            req << "User-Agent: PACS-Bridge-FHIR/1.0\r\n";
        }
        if (!has_accept) {
            req << "Accept: application/fhir+json, application/json, */*\r\n";
        }
        req << "Content-Length: " << body.size() << "\r\n";
        req << "Connection: close\r\n";
        req << "\r\n";
        req << body;

        std::string raw_request = req.str();
        if (!transport.write_all(raw_request, deadline, io_err)) {
            resp.error = std::move(io_err);
            return resp;
        }

        // Read HTTP response headers (skipping any 1xx interim responses)
        std::string buffer;
        int status_code = 0;
        std::map<std::string, std::string> parsed_headers;
        std::optional<std::string> content_length_val;
        std::optional<std::string> transfer_encoding_val;

        while (true) {
            size_t header_end = 0;
            if (!read_until_delimiter(transport, buffer, "\r\n\r\n",
                                      kMaxHttpHeaderBytes, deadline, header_end,
                                      io_err)) {
                resp.error = std::move(io_err);
                return resp;
            }

            std::string header_block = buffer.substr(0, header_end);
            buffer.erase(0, header_end + 4);

            auto first_crlf = header_block.find("\r\n");
            std::string_view status_line =
                (first_crlf == std::string::npos)
                    ? std::string_view(header_block)
                    : std::string_view(header_block).substr(0, first_crlf);

            if (!parse_status_code(status_line, status_code)) {
                resp.error = "Malformed HTTP status line";
                return resp;
            }

            parsed_headers.clear();
            content_length_val.reset();
            transfer_encoding_val.reset();

            if (first_crlf != std::string::npos) {
                size_t line_start = first_crlf + 2;
                while (line_start < header_block.size()) {
                    auto next_crlf = header_block.find("\r\n", line_start);
                    std::string_view line =
                        (next_crlf == std::string::npos)
                            ? std::string_view(header_block).substr(line_start)
                            : std::string_view(header_block)
                                  .substr(line_start, next_crlf - line_start);

                    auto colon = line.find(':');
                    if (colon != std::string_view::npos) {
                        std::string key = trim_ows(line.substr(0, colon));
                        std::string val = trim_ows(line.substr(colon + 1));
                        if (!key.empty()) {
                            std::string lower_key = to_lower_ascii(key);
                            if (lower_key == "content-length") {
                                content_length_val = val;
                            } else if (lower_key == "transfer-encoding") {
                                transfer_encoding_val = val;
                            }
                            parsed_headers[std::move(key)] = std::move(val);
                        }
                    }

                    if (next_crlf == std::string::npos) {
                        break;
                    }
                    line_start = next_crlf + 2;
                }
            }

            if (status_code >= 100 && status_code < 200) {
                continue;
            }
            break;
        }

        std::string resp_body;
        if (status_code != 204 && status_code != 304) {
            bool is_chunked = transfer_encoding_val.has_value() &&
                              to_lower_ascii(*transfer_encoding_val)
                                      .find("chunked") != std::string::npos;

            if (is_chunked) {
                if (!read_chunked_body(transport, buffer, deadline, resp_body,
                                       io_err)) {
                    resp.error = std::move(io_err);
                    return resp;
                }
            } else if (content_length_val.has_value()) {
                size_t content_length = 0;
                if (!parse_decimal_size(*content_length_val, content_length) ||
                    content_length > kMaxHttpBodyBytes) {
                    resp.error = "Invalid HTTP Content-Length header";
                    return resp;
                }
                if (!read_exact_bytes(transport, buffer, content_length,
                                      deadline, resp_body, io_err)) {
                    resp.error = std::move(io_err);
                    return resp;
                }
            } else {
                // Read until EOF (Connection: close was sent)
                if (buffer.size() > kMaxHttpBodyBytes) {
                    resp.error = "HTTP response body exceeded maximum size";
                    return resp;
                }
                resp_body = std::move(buffer);
                buffer.clear();

                char tmp[4096];
                while (true) {
                    if (resp_body.size() >= kMaxHttpBodyBytes) {
                        resp.error = "HTTP response body exceeded maximum size";
                        return resp;
                    }
                    bool eof = false;
                    size_t to_read = std::min<size_t>(
                        sizeof(tmp), kMaxHttpBodyBytes - resp_body.size());
                    size_t n = transport.read_some(tmp, to_read, deadline, eof,
                                                   io_err);
                    if (n > 0) {
                        resp_body.append(tmp, n);
                        continue;
                    }
                    if (eof) {
                        break;
                    }
                    resp.error = std::move(io_err);
                    return resp;
                }
            }
        }

        resp.status_code = status_code;
        resp.headers = std::move(parsed_headers);
        resp.body = std::move(resp_body);
        return resp;
    }
};

std::unique_ptr<http_client> create_http_client() {
    return std::make_unique<socket_http_client>();
}

// =============================================================================
// Subscription Manager Implementation
// =============================================================================

struct pending_notification {
    std::string subscription_id;
    resource_type resource_kind = resource_type::unknown;
    std::string resource_json;
    std::string resource_type;
    std::string resource_id;
    std::string resource_version_id;
    std::chrono::system_clock::time_point created_at;
    uint32_t retry_count = 0;
    std::chrono::system_clock::time_point next_retry_at;
};

namespace {

std::unique_ptr<fhir_resource> reconstruct_notification_resource(
    const pending_notification& notification) {
    std::unique_ptr<fhir_resource> parsed;
    if (notification.resource_type == "ImagingStudy") {
        parsed = imaging_study_resource::from_json(notification.resource_json);
    } else if (notification.resource_type == "Patient") {
        parsed = patient_resource::from_json(notification.resource_json);
    } else if (notification.resource_type == "ServiceRequest") {
        parsed = service_request_resource::from_json(notification.resource_json);
    } else if (notification.resource_type == "Subscription") {
        parsed = subscription_resource::from_json(notification.resource_json);
    }

    if (parsed) {
        if (parsed->id().empty() && !notification.resource_id.empty()) {
            parsed->set_id(notification.resource_id);
        }
        if (parsed->version_id().empty() &&
            !notification.resource_version_id.empty()) {
            parsed->set_version_id(notification.resource_version_id);
        }
        return parsed;
    }

    return std::make_unique<serialized_fhir_resource>(
        notification.resource_kind,
        notification.resource_type,
        notification.resource_id,
        notification.resource_version_id,
        notification.resource_json);
}

}  // namespace

class subscription_manager::impl {
public:
    impl(std::shared_ptr<subscription_storage> storage,
         std::unique_ptr<http_client> client,
         const delivery_config& cfg)
        : storage_(std::move(storage)),
          client_(std::move(client)),
          config_(cfg),
          running_(false),
          accepting_notifications_(false) {}

    ~impl() {
        stop(false);
    }

    bool start() {
        std::lock_guard lifecycle_lock(lifecycle_mutex_);
        if (running_.load()) {
            return false;  // Already running
        }

        accepting_notifications_.store(true);
        running_.store(true);

#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            schedule_delivery_job();
            schedule_retry_job();
        } else {
            delivery_thread_ = std::thread([this] { delivery_loop(); });
            retry_thread_ = std::thread([this] { retry_loop(); });
        }
#else
        delivery_thread_ = std::thread([this] { delivery_loop(); });
        retry_thread_ = std::thread([this] { retry_loop(); });
#endif

        return true;
    }

    void stop(bool wait_for_pending) {
        std::lock_guard lifecycle_lock(lifecycle_mutex_);
        if (!running_.load()) {
            return;  // Not running
        }

        accepting_notifications_.store(false);

        if (wait_for_pending) {
            // Wait for queued and in-flight notifications while worker is active
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::seconds(10), [this] {
                return pending_queue_.empty() && in_flight_deliveries_ == 0;
            });
        }

        running_.store(false);
        queue_cv_.notify_all();
        retry_cv_.notify_all();

#ifndef PACS_BRIDGE_STANDALONE_BUILD
        // Wait for executor-based jobs to complete
        if (config_.executor) {
            if (delivery_future_.valid()) {
                delivery_future_.wait_for(std::chrono::seconds{5});
            }
            if (retry_future_.valid()) {
                retry_future_.wait_for(std::chrono::seconds{5});
            }
        }
#endif

        if (delivery_thread_.joinable()) {
            delivery_thread_.join();
        }
        if (retry_thread_.joinable()) {
            retry_thread_.join();
        }
    }

    bool is_running() const noexcept {
        return running_.load();
    }

    resource_result<std::unique_ptr<subscription_resource>> create_subscription(
        const subscription_resource& subscription) {
        auto new_sub = std::make_unique<subscription_resource>();

        // Copy properties
        new_sub->set_status(subscription.status());
        new_sub->set_criteria(subscription.criteria());
        new_sub->set_channel(subscription.channel());

        if (subscription.reason().has_value()) {
            new_sub->set_reason(*subscription.reason());
        }
        if (subscription.end().has_value()) {
            new_sub->set_end(*subscription.end());
        }
        for (const auto& contact : subscription.contacts()) {
            new_sub->add_contact(contact);
        }

        // Generate ID
        std::string id = generate_uuid();
        new_sub->set_id(id);
        new_sub->set_version_id("1");

        // Validate
        if (!new_sub->validate()) {
            return operation_outcome::validation_error(
                "Invalid subscription resource: missing required fields");
        }

        // Store
        if (!storage_->store(id, *new_sub)) {
            return operation_outcome::internal_error(
                "Failed to store subscription");
        }

        // Update stats
        if (new_sub->status() == subscription_status::active) {
            std::lock_guard stats_lock(stats_mutex_);
            ++stats_.active_subscriptions;
        }

        return new_sub;
    }

    resource_result<std::unique_ptr<subscription_resource>> get_subscription(
        const std::string& id) {
        auto sub = storage_->get(id);
        if (!sub) {
            return operation_outcome::not_found("Subscription", id);
        }
        return sub;
    }

    resource_result<std::unique_ptr<subscription_resource>> update_subscription(
        const std::string& id,
        const subscription_resource& subscription) {
        auto existing = storage_->get(id);
        if (!existing) {
            return operation_outcome::not_found("Subscription", id);
        }

        auto updated = std::make_unique<subscription_resource>();

        // Copy properties
        updated->set_id(id);
        updated->set_status(subscription.status());
        updated->set_criteria(subscription.criteria());
        updated->set_channel(subscription.channel());

        if (subscription.reason().has_value()) {
            updated->set_reason(*subscription.reason());
        }
        if (subscription.end().has_value()) {
            updated->set_end(*subscription.end());
        }
        if (subscription.error().has_value()) {
            updated->set_error(*subscription.error());
        }
        for (const auto& contact : subscription.contacts()) {
            updated->add_contact(contact);
        }

        // Update version
        std::string version_id = existing->version_id();
        if (version_id.empty()) {
            version_id = "1";
        }
        int version = std::stoi(version_id) + 1;
        updated->set_version_id(std::to_string(version));

        // Validate
        if (!updated->validate()) {
            return operation_outcome::validation_error(
                "Invalid subscription resource: missing required fields");
        }

        // Update stats
        if (existing->status() == subscription_status::active &&
            updated->status() != subscription_status::active) {
            std::lock_guard stats_lock(stats_mutex_);
            --stats_.active_subscriptions;
        } else if (existing->status() != subscription_status::active &&
                   updated->status() == subscription_status::active) {
            std::lock_guard stats_lock(stats_mutex_);
            ++stats_.active_subscriptions;
        }

        // Store
        if (!storage_->update(id, *updated)) {
            return operation_outcome::internal_error(
                "Failed to update subscription");
        }

        return updated;
    }

    resource_result<std::monostate> delete_subscription(const std::string& id) {
        auto existing = storage_->get(id);
        if (!existing) {
            return operation_outcome::not_found("Subscription", id);
        }

        if (existing->status() == subscription_status::active) {
            std::lock_guard stats_lock(stats_mutex_);
            --stats_.active_subscriptions;
        }

        if (!storage_->remove(id)) {
            return operation_outcome::internal_error(
                "Failed to delete subscription");
        }

        return std::monostate{};
    }

    std::vector<std::unique_ptr<subscription_resource>> list_subscriptions() const {
        std::vector<std::unique_ptr<subscription_resource>> result;
        auto keys = storage_->keys();

        for (const auto& key : keys) {
            auto sub = storage_->get(key);
            if (sub) {
                result.push_back(std::move(sub));
            }
        }

        return result;
    }

    void notify(const fhir_resource& resource) {
        if (!config_.enabled || !running_.load() ||
            !accepting_notifications_.load()) {
            return;
        }

        // Get matching subscriptions
        auto subscriptions = storage_->get_by_resource_type(resource.type_name());

        for (auto& sub : subscriptions) {
            auto criteria = parse_subscription_criteria(sub->criteria());
            if (!criteria || !matches_criteria(resource, *criteria)) {
                continue;
            }

            // Create pending notification
            pending_notification notification;
            notification.subscription_id = sub->id();
            notification.resource_kind = resource.type();
            notification.resource_json = resource.to_json();
            notification.resource_type = resource.type_name();
            notification.resource_id = resource.id();
            notification.resource_version_id = resource.version_id();
            notification.created_at = std::chrono::system_clock::now();
            notification.retry_count = 0;
            notification.next_retry_at = notification.created_at;

            // Enqueue
            {
                std::lock_guard lock(queue_mutex_);
                pending_queue_.push(std::move(notification));
                std::lock_guard stats_lock(stats_mutex_);
                ++stats_.pending_notifications;
            }
            queue_cv_.notify_one();
        }
    }

    void set_event_callback(subscription_event_callback callback) {
        std::lock_guard lock(callback_mutex_);
        callback_ = std::move(callback);
    }

    void clear_event_callback() {
        std::lock_guard lock(callback_mutex_);
        callback_ = nullptr;
    }

    subscription_manager_stats get_statistics() const {
        std::lock_guard stats_lock(stats_mutex_);
        return stats_;
    }

    const delivery_config& config() const noexcept {
        return config_;
    }

private:
    void delivery_loop() {
        while (running_.load()) {
            pending_notification notification;

            {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait(lock, [this] {
                    return !pending_queue_.empty() || !running_.load();
                });

                if (!running_.load()) {
                    break;
                }

                if (pending_queue_.empty()) {
                    continue;
                }

                notification = std::move(pending_queue_.front());
                pending_queue_.pop();
                ++in_flight_deliveries_;
                {
                    std::lock_guard stats_lock(stats_mutex_);
                    --stats_.pending_notifications;
                }
            }

            deliver_notification(notification);

            {
                std::lock_guard lock(queue_mutex_);
                --in_flight_deliveries_;
            }
            queue_cv_.notify_all();
        }
    }

    void retry_loop() {
        while (running_.load()) {
            std::unique_lock lock(retry_mutex_);
            retry_cv_.wait_for(lock, std::chrono::seconds(1), [this] {
                return !running_.load();
            });

            if (!running_.load()) {
                break;
            }

            // Process retry queue
            auto now = std::chrono::system_clock::now();
            std::vector<pending_notification> to_retry;

            {
                std::lock_guard retry_lock(retry_queue_mutex_);
                auto it = retry_queue_.begin();
                while (it != retry_queue_.end()) {
                    if (it->next_retry_at <= now) {
                        to_retry.push_back(std::move(*it));
                        it = retry_queue_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // Re-queue for delivery
            for (auto& notification : to_retry) {
                {
                    std::lock_guard lock(queue_mutex_);
                    pending_queue_.push(std::move(notification));
                    std::lock_guard stats_lock(stats_mutex_);
                    ++stats_.pending_notifications;
                }
                queue_cv_.notify_one();
            }
        }
    }

    void deliver_notification(pending_notification& notification) {
        auto sub = storage_->get(notification.subscription_id);
        if (!sub || sub->status() != subscription_status::active) {
            return;
        }

        const auto& channel = sub->channel();
        if (channel.type != subscription_channel_type::rest_hook) {
            return;
        }

        // Build headers
        std::map<std::string, std::string> headers;
        headers["Content-Type"] = channel.payload.value_or("application/fhir+json");

        for (const auto& header : channel.header) {
            auto colon_pos = header.find(':');
            if (colon_pos != std::string::npos) {
                std::string key = header.substr(0, colon_pos);
                std::string value = header.substr(colon_pos + 1);
                // Trim leading whitespace from value
                while (!value.empty() && value[0] == ' ') {
                    value = value.substr(1);
                }
                headers[key] = value;
            }
        }

        // Deliver
        {
            std::lock_guard stats_lock(stats_mutex_);
            ++stats_.total_notifications_sent;
        }

        http_client::response response;
        if (!client_) {
            response.status_code = 0;
            response.error = "HTTP client is not configured";
        } else {
            response = client_->post(
                channel.endpoint,
                notification.resource_json,
                headers,
                config_.request_timeout);
        }

        bool success = (response.status_code >= 200 && response.status_code < 300);

        if (success) {
            {
                std::lock_guard stats_lock(stats_mutex_);
                ++stats_.successful_deliveries;
            }

            // Invoke callback outside callback_mutex_
            subscription_event_callback cb;
            {
                std::lock_guard lock(callback_mutex_);
                cb = callback_;
            }
            if (cb) {
                auto event_resource = reconstruct_notification_resource(notification);
                cb(notification.subscription_id,
                   *event_resource,
                   delivery_status::completed,
                   std::nullopt);
            }
        } else {
            // Handle failure
            ++notification.retry_count;

            std::string error_msg = response.error.value_or(
                "HTTP " + std::to_string(response.status_code));

            if (notification.retry_count < config_.max_retries) {
                // Schedule retry
                auto delay = std::min(
                    config_.initial_retry_delay * (1 << notification.retry_count),
                    config_.max_retry_delay);
                notification.next_retry_at =
                    std::chrono::system_clock::now() + delay;

                {
                    std::lock_guard lock(retry_queue_mutex_);
                    retry_queue_.push_back(std::move(notification));
                }
            } else {
                // Max retries reached
                {
                    std::lock_guard stats_lock(stats_mutex_);
                    ++stats_.failed_deliveries;
                }

                // Optionally set subscription to error state
                auto existing = storage_->get(notification.subscription_id);
                if (existing) {
                    existing->set_status(subscription_status::error);
                    existing->set_error(error_msg);
                    (void)storage_->update(notification.subscription_id, *existing);
                    std::lock_guard stats_lock(stats_mutex_);
                    --stats_.active_subscriptions;
                }

                // Invoke callback outside callback_mutex_
                subscription_event_callback cb;
                {
                    std::lock_guard lock(callback_mutex_);
                    cb = callback_;
                }
                if (cb) {
                    auto event_resource =
                        reconstruct_notification_resource(notification);
                    cb(notification.subscription_id,
                       *event_resource,
                       delivery_status::abandoned,
                       error_msg);
                }
            }
        }
    }

    std::shared_ptr<subscription_storage> storage_;
    std::unique_ptr<http_client> client_;
    delivery_config config_;

    std::mutex lifecycle_mutex_;
    std::atomic<bool> running_;
    std::atomic<bool> accepting_notifications_;
    std::thread delivery_thread_;
    std::thread retry_thread_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::queue<pending_notification> pending_queue_;
    size_t in_flight_deliveries_ = 0;

    std::mutex retry_mutex_;
    std::condition_variable retry_cv_;
    std::mutex retry_queue_mutex_;
    std::vector<pending_notification> retry_queue_;

    std::mutex callback_mutex_;
    subscription_event_callback callback_;

    mutable std::mutex stats_mutex_;
    mutable subscription_manager_stats stats_;

#ifndef PACS_BRIDGE_STANDALONE_BUILD
    // Futures for tracking executor-based jobs
    std::future<void> delivery_future_;
    std::future<void> retry_future_;

    /**
     * @brief Schedule delivery job using IExecutor
     *
     * Processes notifications and reschedules itself for continuous operation.
     */
    void schedule_delivery_job() {
        if (!running_.load() || !config_.executor) {
            return;
        }

        auto job = std::make_unique<subscription_delivery_job>([this]() {
            if (!running_.load()) {
                return;
            }

            pending_notification notification;
            bool has_notification = false;

            {
                std::unique_lock lock(queue_mutex_);
                queue_cv_.wait_for(lock, std::chrono::milliseconds{100}, [this] {
                    return !pending_queue_.empty() || !running_.load();
                });

                if (!running_.load()) {
                    return;
                }

                if (!pending_queue_.empty()) {
                    notification = std::move(pending_queue_.front());
                    pending_queue_.pop();
                    ++in_flight_deliveries_;
                    {
                        std::lock_guard stats_lock(stats_mutex_);
                        --stats_.pending_notifications;
                    }
                    has_notification = true;
                }
            }

            if (has_notification) {
                deliver_notification(notification);
                {
                    std::lock_guard lock(queue_mutex_);
                    --in_flight_deliveries_;
                }
                queue_cv_.notify_all();
            }

            // Reschedule for next iteration
            schedule_delivery_job();
        });

        auto result = config_.executor->execute(std::move(job));
        if (result.is_ok()) {
            delivery_future_ = std::move(result.value());
        }
    }

    /**
     * @brief Schedule retry job using IExecutor with delayed execution
     *
     * Processes retry queue and reschedules itself.
     */
    void schedule_retry_job() {
        if (!running_.load() || !config_.executor) {
            return;
        }

        auto job = std::make_unique<subscription_retry_job>([this]() {
            if (!running_.load()) {
                return;
            }

            // Process retry queue
            auto now = std::chrono::system_clock::now();
            std::vector<pending_notification> to_retry;

            {
                std::lock_guard retry_lock(retry_queue_mutex_);
                auto it = retry_queue_.begin();
                while (it != retry_queue_.end()) {
                    if (it->next_retry_at <= now) {
                        to_retry.push_back(std::move(*it));
                        it = retry_queue_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            // Re-queue for delivery
            for (auto& notification : to_retry) {
                {
                    std::lock_guard lock(queue_mutex_);
                    pending_queue_.push(std::move(notification));
                    std::lock_guard stats_lock(stats_mutex_);
                    ++stats_.pending_notifications;
                }
                queue_cv_.notify_one();
            }

            // Reschedule for next iteration
            schedule_retry_job();
        });

        auto result = config_.executor->execute_delayed(
            std::move(job), std::chrono::milliseconds{1000});
        if (result.is_ok()) {
            retry_future_ = std::move(result.value());
        }
    }
#endif
};

// =============================================================================
// Subscription Manager Public Interface
// =============================================================================

subscription_manager::subscription_manager(
    std::shared_ptr<subscription_storage> storage,
    const delivery_config& delivery_cfg)
    : impl_(std::make_unique<impl>(
          std::move(storage),
          create_http_client(),
          delivery_cfg)) {}

subscription_manager::subscription_manager(
    std::shared_ptr<subscription_storage> storage,
    std::unique_ptr<http_client> client,
    const delivery_config& delivery_cfg)
    : impl_(std::make_unique<impl>(
          std::move(storage),
          std::move(client),
          delivery_cfg)) {}

subscription_manager::~subscription_manager() = default;

bool subscription_manager::start() {
    return impl_->start();
}

void subscription_manager::stop(bool wait_for_pending) {
    impl_->stop(wait_for_pending);
}

bool subscription_manager::is_running() const noexcept {
    return impl_->is_running();
}

resource_result<std::unique_ptr<subscription_resource>>
subscription_manager::create_subscription(const subscription_resource& subscription) {
    return impl_->create_subscription(subscription);
}

resource_result<std::unique_ptr<subscription_resource>>
subscription_manager::get_subscription(const std::string& id) {
    return impl_->get_subscription(id);
}

resource_result<std::unique_ptr<subscription_resource>>
subscription_manager::update_subscription(
    const std::string& id,
    const subscription_resource& subscription) {
    return impl_->update_subscription(id, subscription);
}

resource_result<std::monostate>
subscription_manager::delete_subscription(const std::string& id) {
    return impl_->delete_subscription(id);
}

std::vector<std::unique_ptr<subscription_resource>>
subscription_manager::list_subscriptions() const {
    return impl_->list_subscriptions();
}

void subscription_manager::notify(const fhir_resource& resource) {
    impl_->notify(resource);
}

void subscription_manager::set_event_callback(subscription_event_callback callback) {
    impl_->set_event_callback(std::move(callback));
}

void subscription_manager::clear_event_callback() {
    impl_->clear_event_callback();
}

subscription_manager_stats subscription_manager::get_statistics() const {
    return impl_->get_statistics();
}

const delivery_config& subscription_manager::config() const noexcept {
    return impl_->config();
}

// =============================================================================
// Subscription Handler Implementation
// =============================================================================

class subscription_handler::impl {
public:
    explicit impl(std::shared_ptr<subscription_manager> manager)
        : manager_(std::move(manager)) {}

    std::shared_ptr<subscription_manager> manager_;
};

subscription_handler::subscription_handler(
    std::shared_ptr<subscription_manager> manager)
    : pimpl_(std::make_unique<impl>(std::move(manager))) {}

subscription_handler::~subscription_handler() = default;

subscription_handler::subscription_handler(
    subscription_handler&&) noexcept = default;

subscription_handler& subscription_handler::operator=(
    subscription_handler&&) noexcept = default;

resource_type subscription_handler::handled_type() const noexcept {
    return resource_type::subscription;
}

std::string_view subscription_handler::type_name() const noexcept {
    return "Subscription";
}

resource_result<std::unique_ptr<fhir_resource>> subscription_handler::read(
    const std::string& id) {
    auto result = pimpl_->manager_->get_subscription(id);
    if (is_success(result)) {
        auto& sub = std::get<std::unique_ptr<subscription_resource>>(result);
        return std::unique_ptr<fhir_resource>(sub.release());
    }
    return get_outcome(result);
}

resource_result<std::unique_ptr<fhir_resource>> subscription_handler::create(
    std::unique_ptr<fhir_resource> resource) {
    auto* subscription = dynamic_cast<subscription_resource*>(resource.get());
    if (!subscription) {
        return operation_outcome::validation_error(
            "Invalid resource type: expected Subscription");
    }

    auto result = pimpl_->manager_->create_subscription(*subscription);
    if (is_success(result)) {
        auto& sub = std::get<std::unique_ptr<subscription_resource>>(result);
        return std::unique_ptr<fhir_resource>(sub.release());
    }
    return get_outcome(result);
}

resource_result<std::unique_ptr<fhir_resource>> subscription_handler::update(
    const std::string& id,
    std::unique_ptr<fhir_resource> resource) {
    auto* subscription = dynamic_cast<subscription_resource*>(resource.get());
    if (!subscription) {
        return operation_outcome::validation_error(
            "Invalid resource type: expected Subscription");
    }

    auto result = pimpl_->manager_->update_subscription(id, *subscription);
    if (is_success(result)) {
        auto& sub = std::get<std::unique_ptr<subscription_resource>>(result);
        return std::unique_ptr<fhir_resource>(sub.release());
    }
    return get_outcome(result);
}

resource_result<std::monostate> subscription_handler::delete_resource(
    const std::string& id) {
    return pimpl_->manager_->delete_subscription(id);
}

resource_result<search_result> subscription_handler::search(
    const std::map<std::string, std::string>& params,
    const pagination_params& pagination) {
    search_result result;

    auto all_subs = pimpl_->manager_->list_subscriptions();

    // Filter based on search parameters
    std::vector<std::unique_ptr<subscription_resource>> matching;

    for (auto& sub : all_subs) {
        bool matches = true;

        for (const auto& [param_name, param_value] : params) {
            if (param_name == "_id") {
                if (sub->id() != param_value) {
                    matches = false;
                    break;
                }
            } else if (param_name == "status") {
                if (to_string(sub->status()) != param_value) {
                    matches = false;
                    break;
                }
            } else if (param_name == "criteria") {
                if (sub->criteria().find(param_value) == std::string::npos) {
                    matches = false;
                    break;
                }
            }
        }

        if (matches) {
            matching.push_back(std::move(sub));
        }
    }

    result.total = matching.size();

    // Apply pagination
    size_t start = pagination.offset;
    size_t count = pagination.count;

    if (start >= matching.size()) {
        return result;
    }

    size_t end = std::min(start + count, matching.size());

    for (size_t i = start; i < end; ++i) {
        result.entries.push_back(std::move(matching[i]));
        result.search_modes.push_back("match");
    }

    return result;
}

std::map<std::string, std::string>
subscription_handler::supported_search_params() const {
    return {{"_id", "Resource ID"},
            {"status", "Subscription status"},
            {"criteria", "Subscription criteria (partial match)"}};
}

bool subscription_handler::supports_interaction(
    interaction_type type) const noexcept {
    switch (type) {
        case interaction_type::read:
        case interaction_type::create:
        case interaction_type::update:
        case interaction_type::delete_resource:
        case interaction_type::search:
            return true;
        default:
            return false;
    }
}

std::vector<interaction_type>
subscription_handler::supported_interactions() const {
    return {interaction_type::read,
            interaction_type::create,
            interaction_type::update,
            interaction_type::delete_resource,
            interaction_type::search};
}

}  // namespace pacs::bridge::fhir
