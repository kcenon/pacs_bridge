#ifndef PACS_BRIDGE_TESTS_INTEGRATION_PORT_HELPER_H
#define PACS_BRIDGE_TESTS_INTEGRATION_PORT_HELPER_H

/**
 * @file port_helper.h
 * @brief Cross-platform OS ephemeral port probing helper for tests
 */

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>

namespace pacs::bridge::integration::test::detail {

/**
 * @brief Acquire an ephemeral loopback port from the OS via port 0 binding
 *
 * Avoids collisions with static port ranges and recently issued ports within
 * the same test process, falling back to an atomic counter only if socket
 * probing fails.
 */
inline uint16_t acquire_ephemeral_test_port(uint16_t fallback_start = 12800) {
    static std::atomic<uint16_t> fallback_counter{fallback_start};
    static std::mutex recent_mutex;
    static std::deque<uint16_t> recent_ports;

#ifdef _WIN32
    struct wsa_guard {
        bool ok = false;
        wsa_guard() {
            WSADATA wsa_data{};
            ok = (WSAStartup(MAKEWORD(2, 2), &wsa_data) == 0);
        }
        ~wsa_guard() {
            if (ok) {
                WSACleanup();
            }
        }
    } wsa;
    if (!wsa.ok) {
        return fallback_counter.fetch_add(1);
    }
#endif

    auto probe_os_port = []() -> uint16_t {
#ifdef _WIN32
        SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) {
            return 0;
        }
#else
        int sock = ::socket(AF_INET, SOCK_STREAM, 0);
        if (sock < 0) {
            return 0;
        }
#endif
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;

        uint16_t port = 0;
        if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
#ifdef _WIN32
            int len = sizeof(addr);
#else
            socklen_t len = sizeof(addr);
#endif
            if (::getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
                port = ntohs(addr.sin_port);
            }
        }
#ifdef _WIN32
        ::closesocket(sock);
#else
        ::close(sock);
#endif
        return port;
    };

    std::lock_guard<std::mutex> lock(recent_mutex);
    for (int attempt = 0; attempt < 16; ++attempt) {
        const uint16_t candidate = probe_os_port();
        if (candidate == 0) {
            break;
        }
        if (std::find(recent_ports.begin(), recent_ports.end(), candidate) ==
            recent_ports.end()) {
            recent_ports.push_back(candidate);
            if (recent_ports.size() > 64) {
                recent_ports.pop_front();
            }
            return candidate;
        }
    }
    return fallback_counter.fetch_add(1);
}

}  // namespace pacs::bridge::integration::test::detail

#endif  // PACS_BRIDGE_TESTS_INTEGRATION_PORT_HELPER_H
