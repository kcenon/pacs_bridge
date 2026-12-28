/**
 * @file subscription_test.cpp
 * @brief Unit tests for FHIR Subscription resource and manager
 *
 * Tests cover:
 * - Subscription resource creation and serialization
 * - Subscription status and channel type parsing
 * - Criteria parsing and matching
 * - Subscription storage (in-memory)
 * - Subscription manager CRUD operations
 * - Subscription handler integration
 *
 * @see https://github.com/kcenon/pacs_bridge/issues/36
 */

#include "pacs/bridge/fhir/subscription_resource.h"
#include "pacs/bridge/fhir/subscription_manager.h"
#include "pacs/bridge/fhir/imaging_study_resource.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace pacs::bridge::fhir::test {

// =============================================================================
// Test Utilities
// =============================================================================

#define TEST_ASSERT(condition, message)                                        \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::cerr << "FAILED: " << message << " at " << __FILE__ << ":"    \
                      << __LINE__ << std::endl;                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

#define RUN_TEST(test_fn)                                                      \
    do {                                                                       \
        std::cout << "Running " << #test_fn << "... ";                         \
        if (test_fn()) {                                                       \
            std::cout << "PASSED" << std::endl;                                \
            passed++;                                                          \
        } else {                                                               \
            std::cout << "FAILED" << std::endl;                                \
            failed++;                                                          \
        }                                                                      \
    } while (0)

// =============================================================================
// Subscription Status Tests
// =============================================================================

bool test_subscription_status_to_string() {
    TEST_ASSERT(to_string(subscription_status::requested) == "requested",
                "requested status string");
    TEST_ASSERT(to_string(subscription_status::active) == "active",
                "active status string");
    TEST_ASSERT(to_string(subscription_status::error) == "error",
                "error status string");
    TEST_ASSERT(to_string(subscription_status::off) == "off",
                "off status string");
    return true;
}

bool test_subscription_status_parsing() {
    auto requested = parse_subscription_status("requested");
    TEST_ASSERT(requested.has_value() &&
                *requested == subscription_status::requested,
                "parse requested");

    auto active = parse_subscription_status("ACTIVE");
    TEST_ASSERT(active.has_value() && *active == subscription_status::active,
                "parse ACTIVE (uppercase)");

    auto off = parse_subscription_status("off");
    TEST_ASSERT(off.has_value() && *off == subscription_status::off,
                "parse off");

    auto invalid = parse_subscription_status("invalid");
    TEST_ASSERT(!invalid.has_value(), "invalid status returns nullopt");

    return true;
}

// =============================================================================
// Channel Type Tests
// =============================================================================

bool test_channel_type_to_string() {
    TEST_ASSERT(to_string(subscription_channel_type::rest_hook) == "rest-hook",
                "rest-hook channel string");
    TEST_ASSERT(to_string(subscription_channel_type::websocket) == "websocket",
                "websocket channel string");
    TEST_ASSERT(to_string(subscription_channel_type::email) == "email",
                "email channel string");
    TEST_ASSERT(to_string(subscription_channel_type::message) == "message",
                "message channel string");
    return true;
}

bool test_channel_type_parsing() {
    auto rest_hook = parse_channel_type("rest-hook");
    TEST_ASSERT(rest_hook.has_value() &&
                *rest_hook == subscription_channel_type::rest_hook,
                "parse rest-hook");

    auto websocket = parse_channel_type("WEBSOCKET");
    TEST_ASSERT(websocket.has_value() &&
                *websocket == subscription_channel_type::websocket,
                "parse WEBSOCKET (uppercase)");

    auto invalid = parse_channel_type("invalid");
    TEST_ASSERT(!invalid.has_value(), "invalid channel type returns nullopt");

    return true;
}

// =============================================================================
// Subscription Resource Tests
// =============================================================================

bool test_subscription_resource_creation() {
    subscription_resource sub;
    sub.set_id("sub-123");
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy?status=available");
    sub.set_reason("Monitor for completed studies");

    subscription_channel channel;
    channel.type = subscription_channel_type::rest_hook;
    channel.endpoint = "https://emr.hospital.local/fhir-notify";
    channel.payload = "application/fhir+json";
    channel.header.push_back("Authorization: Bearer token123");
    sub.set_channel(channel);

    TEST_ASSERT(sub.id() == "sub-123", "subscription ID");
    TEST_ASSERT(sub.status() == subscription_status::active, "subscription status");
    TEST_ASSERT(sub.criteria() == "ImagingStudy?status=available",
                "subscription criteria");
    TEST_ASSERT(sub.reason().has_value() &&
                *sub.reason() == "Monitor for completed studies",
                "subscription reason");
    TEST_ASSERT(sub.channel().type == subscription_channel_type::rest_hook,
                "channel type");
    TEST_ASSERT(sub.channel().endpoint == "https://emr.hospital.local/fhir-notify",
                "channel endpoint");
    TEST_ASSERT(sub.channel().payload.has_value() &&
                *sub.channel().payload == "application/fhir+json",
                "channel payload");
    TEST_ASSERT(sub.channel().header.size() == 1, "channel header count");

    return true;
}

bool test_subscription_resource_type() {
    subscription_resource sub;

    TEST_ASSERT(sub.type() == resource_type::subscription, "resource type enum");
    TEST_ASSERT(sub.type_name() == "Subscription", "resource type name");

    return true;
}

bool test_subscription_resource_validation() {
    subscription_resource valid_sub;
    valid_sub.set_criteria("ImagingStudy?status=available");
    subscription_channel channel;
    channel.endpoint = "https://example.com/notify";
    valid_sub.set_channel(channel);

    TEST_ASSERT(valid_sub.validate(), "valid subscription validates");

    subscription_resource invalid_sub;
    // Missing criteria and endpoint
    TEST_ASSERT(!invalid_sub.validate(), "invalid subscription fails validation");

    return true;
}

bool test_subscription_resource_json_serialization() {
    subscription_resource sub;
    sub.set_id("sub-456");
    sub.set_status(subscription_status::active);
    sub.set_criteria("DiagnosticReport?status=final");
    sub.set_reason("Report notifications");

    subscription_channel channel;
    channel.type = subscription_channel_type::rest_hook;
    channel.endpoint = "https://ris.hospital.local/notify";
    channel.payload = "application/fhir+json";
    sub.set_channel(channel);

    std::string json = sub.to_json();

    TEST_ASSERT(json.find("\"resourceType\": \"Subscription\"") != std::string::npos,
                "JSON contains resourceType");
    TEST_ASSERT(json.find("\"id\": \"sub-456\"") != std::string::npos,
                "JSON contains id");
    TEST_ASSERT(json.find("\"status\": \"active\"") != std::string::npos,
                "JSON contains status");
    TEST_ASSERT(json.find("\"criteria\": \"DiagnosticReport?status=final\"") != std::string::npos,
                "JSON contains criteria");
    TEST_ASSERT(json.find("\"channel\"") != std::string::npos,
                "JSON contains channel");
    TEST_ASSERT(json.find("\"type\": \"rest-hook\"") != std::string::npos,
                "JSON contains channel type");
    TEST_ASSERT(json.find("\"endpoint\"") != std::string::npos,
                "JSON contains endpoint");

    return true;
}

bool test_subscription_resource_json_parsing() {
    std::string json = R"({
        "resourceType": "Subscription",
        "id": "sub-789",
        "status": "active",
        "criteria": "ImagingStudy?status=available",
        "reason": "Study monitoring",
        "channel": {
            "type": "rest-hook",
            "endpoint": "https://notify.example.com",
            "payload": "application/fhir+json"
        }
    })";

    auto sub = subscription_resource::from_json(json);

    TEST_ASSERT(sub != nullptr, "parsing succeeds");
    TEST_ASSERT(sub->id() == "sub-789", "parsed ID");
    TEST_ASSERT(sub->status() == subscription_status::active, "parsed status");
    TEST_ASSERT(sub->criteria() == "ImagingStudy?status=available", "parsed criteria");
    TEST_ASSERT(sub->reason().has_value() && *sub->reason() == "Study monitoring",
                "parsed reason");
    TEST_ASSERT(sub->channel().type == subscription_channel_type::rest_hook,
                "parsed channel type");
    TEST_ASSERT(sub->channel().endpoint == "https://notify.example.com",
                "parsed endpoint");

    return true;
}

// =============================================================================
// Criteria Parsing Tests
// =============================================================================

bool test_criteria_parsing_simple() {
    auto criteria = parse_subscription_criteria("ImagingStudy");

    TEST_ASSERT(criteria.has_value(), "parsing simple criteria succeeds");
    TEST_ASSERT(criteria->resource_type == "ImagingStudy", "resource type extracted");
    TEST_ASSERT(criteria->params.empty(), "no parameters");

    return true;
}

bool test_criteria_parsing_with_params() {
    auto criteria = parse_subscription_criteria("ImagingStudy?status=available");

    TEST_ASSERT(criteria.has_value(), "parsing criteria with params succeeds");
    TEST_ASSERT(criteria->resource_type == "ImagingStudy", "resource type extracted");
    TEST_ASSERT(criteria->params.size() == 1, "one parameter");
    TEST_ASSERT(criteria->params.count("status") == 1, "status param exists");
    TEST_ASSERT(criteria->params.at("status") == "available", "status param value");

    return true;
}

bool test_criteria_parsing_multiple_params() {
    auto criteria = parse_subscription_criteria(
        "DiagnosticReport?status=final&patient=Patient/123");

    TEST_ASSERT(criteria.has_value(), "parsing multiple params succeeds");
    TEST_ASSERT(criteria->resource_type == "DiagnosticReport", "resource type");
    TEST_ASSERT(criteria->params.size() == 2, "two parameters");
    TEST_ASSERT(criteria->params.at("status") == "final", "status param");
    TEST_ASSERT(criteria->params.at("patient") == "Patient/123", "patient param");

    return true;
}

bool test_criteria_parsing_empty() {
    auto criteria = parse_subscription_criteria("");

    TEST_ASSERT(!criteria.has_value(), "empty criteria returns nullopt");

    return true;
}

// =============================================================================
// Criteria Matching Tests
// =============================================================================

bool test_criteria_matching_type_only() {
    imaging_study_resource study;
    study.set_id("study-123");
    study.set_status(imaging_study_status::available);

    auto criteria = parse_subscription_criteria("ImagingStudy");
    TEST_ASSERT(criteria.has_value(), "criteria parsed");

    TEST_ASSERT(matches_criteria(study, *criteria),
                "study matches type-only criteria");

    return true;
}

bool test_criteria_matching_with_status() {
    imaging_study_resource study;
    study.set_id("study-456");
    study.set_status(imaging_study_status::available);

    auto match_criteria = parse_subscription_criteria("ImagingStudy?status=available");
    TEST_ASSERT(match_criteria.has_value(), "match criteria parsed");

    TEST_ASSERT(matches_criteria(study, *match_criteria),
                "study matches status=available criteria");

    auto no_match_criteria = parse_subscription_criteria("ImagingStudy?status=cancelled");
    TEST_ASSERT(no_match_criteria.has_value(), "no-match criteria parsed");

    TEST_ASSERT(!matches_criteria(study, *no_match_criteria),
                "study does not match status=cancelled criteria");

    return true;
}

bool test_criteria_matching_type_mismatch() {
    imaging_study_resource study;
    study.set_id("study-789");

    auto criteria = parse_subscription_criteria("DiagnosticReport");
    TEST_ASSERT(criteria.has_value(), "criteria parsed");

    TEST_ASSERT(!matches_criteria(study, *criteria),
                "ImagingStudy does not match DiagnosticReport criteria");

    return true;
}

// =============================================================================
// Storage Tests
// =============================================================================

bool test_in_memory_storage_crud() {
    in_memory_subscription_storage storage;

    // Create subscription
    subscription_resource sub;
    sub.set_id("sub-storage-1");
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy?status=available");
    subscription_channel channel;
    channel.endpoint = "https://example.com/notify";
    sub.set_channel(channel);

    // Store
    TEST_ASSERT(storage.store("sub-storage-1", sub), "store succeeds");

    // Get
    auto retrieved = storage.get("sub-storage-1");
    TEST_ASSERT(retrieved != nullptr, "retrieval succeeds");
    TEST_ASSERT(retrieved->id() == "sub-storage-1", "retrieved ID matches");
    TEST_ASSERT(retrieved->status() == subscription_status::active,
                "retrieved status matches");

    // Update
    sub.set_status(subscription_status::off);
    TEST_ASSERT(storage.update("sub-storage-1", sub), "update succeeds");

    auto updated = storage.get("sub-storage-1");
    TEST_ASSERT(updated != nullptr, "updated retrieval succeeds");
    TEST_ASSERT(updated->status() == subscription_status::off,
                "updated status matches");

    // Remove
    TEST_ASSERT(storage.remove("sub-storage-1"), "remove succeeds");
    TEST_ASSERT(storage.get("sub-storage-1") == nullptr,
                "removed subscription not found");

    return true;
}

bool test_in_memory_storage_get_active() {
    in_memory_subscription_storage storage;

    // Create multiple subscriptions
    subscription_resource sub1;
    sub1.set_id("sub-active-1");
    sub1.set_status(subscription_status::active);
    sub1.set_criteria("ImagingStudy");
    subscription_channel channel1;
    channel1.endpoint = "https://example.com/1";
    sub1.set_channel(channel1);
    storage.store("sub-active-1", sub1);

    subscription_resource sub2;
    sub2.set_id("sub-off-1");
    sub2.set_status(subscription_status::off);
    sub2.set_criteria("ImagingStudy");
    subscription_channel channel2;
    channel2.endpoint = "https://example.com/2";
    sub2.set_channel(channel2);
    storage.store("sub-off-1", sub2);

    subscription_resource sub3;
    sub3.set_id("sub-active-2");
    sub3.set_status(subscription_status::active);
    sub3.set_criteria("DiagnosticReport");
    subscription_channel channel3;
    channel3.endpoint = "https://example.com/3";
    sub3.set_channel(channel3);
    storage.store("sub-active-2", sub3);

    // Get active subscriptions
    auto active = storage.get_active();
    TEST_ASSERT(active.size() == 2, "two active subscriptions");

    return true;
}

bool test_in_memory_storage_get_by_resource_type() {
    in_memory_subscription_storage storage;

    subscription_resource sub1;
    sub1.set_id("sub-imaging-1");
    sub1.set_status(subscription_status::active);
    sub1.set_criteria("ImagingStudy?status=available");
    subscription_channel channel1;
    channel1.endpoint = "https://example.com/1";
    sub1.set_channel(channel1);
    storage.store("sub-imaging-1", sub1);

    subscription_resource sub2;
    sub2.set_id("sub-report-1");
    sub2.set_status(subscription_status::active);
    sub2.set_criteria("DiagnosticReport?status=final");
    subscription_channel channel2;
    channel2.endpoint = "https://example.com/2";
    sub2.set_channel(channel2);
    storage.store("sub-report-1", sub2);

    // Get by resource type
    auto imaging_subs = storage.get_by_resource_type("ImagingStudy");
    TEST_ASSERT(imaging_subs.size() == 1, "one ImagingStudy subscription");
    TEST_ASSERT(imaging_subs[0]->id() == "sub-imaging-1", "correct subscription");

    auto report_subs = storage.get_by_resource_type("DiagnosticReport");
    TEST_ASSERT(report_subs.size() == 1, "one DiagnosticReport subscription");

    auto patient_subs = storage.get_by_resource_type("Patient");
    TEST_ASSERT(patient_subs.empty(), "no Patient subscriptions");

    return true;
}

// =============================================================================
// Manager Tests
// =============================================================================

bool test_manager_create_subscription() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = false;  // Disable delivery for testing
    subscription_manager manager(storage, config);

    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy?status=available");
    subscription_channel channel;
    channel.endpoint = "https://example.com/notify";
    sub.set_channel(channel);

    auto result = manager.create_subscription(sub);

    TEST_ASSERT(is_success(result), "create succeeds");

    const auto& created = get_resource(result);
    TEST_ASSERT(!created->id().empty(), "ID assigned");
    TEST_ASSERT(created->status() == subscription_status::active, "status preserved");
    TEST_ASSERT(created->criteria() == "ImagingStudy?status=available",
                "criteria preserved");

    return true;
}

bool test_manager_get_subscription() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = false;
    subscription_manager manager(storage, config);

    // Create subscription
    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy");
    subscription_channel channel;
    channel.endpoint = "https://example.com";
    sub.set_channel(channel);

    auto create_result = manager.create_subscription(sub);
    TEST_ASSERT(is_success(create_result), "create succeeds");

    std::string id = get_resource(create_result)->id();

    // Get subscription
    auto get_result = manager.get_subscription(id);
    TEST_ASSERT(is_success(get_result), "get succeeds");
    TEST_ASSERT(get_resource(get_result)->id() == id, "ID matches");

    // Get non-existent
    auto not_found = manager.get_subscription("non-existent");
    TEST_ASSERT(!is_success(not_found), "get non-existent fails");

    return true;
}

bool test_manager_update_subscription() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = false;
    subscription_manager manager(storage, config);

    // Create subscription
    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy");
    subscription_channel channel;
    channel.endpoint = "https://example.com";
    sub.set_channel(channel);

    auto create_result = manager.create_subscription(sub);
    TEST_ASSERT(is_success(create_result), "create succeeds");

    std::string id = get_resource(create_result)->id();

    // Update subscription
    subscription_resource updated_sub;
    updated_sub.set_status(subscription_status::off);
    updated_sub.set_criteria("ImagingStudy");
    updated_sub.set_channel(channel);

    auto update_result = manager.update_subscription(id, updated_sub);
    TEST_ASSERT(is_success(update_result), "update succeeds");
    TEST_ASSERT(get_resource(update_result)->status() == subscription_status::off,
                "status updated");
    TEST_ASSERT(get_resource(update_result)->version_id() == "2",
                "version incremented");

    return true;
}

bool test_manager_delete_subscription() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = false;
    subscription_manager manager(storage, config);

    // Create subscription
    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy");
    subscription_channel channel;
    channel.endpoint = "https://example.com";
    sub.set_channel(channel);

    auto create_result = manager.create_subscription(sub);
    TEST_ASSERT(is_success(create_result), "create succeeds");

    std::string id = get_resource(create_result)->id();

    // Delete subscription
    auto delete_result = manager.delete_subscription(id);
    TEST_ASSERT(is_success(delete_result), "delete succeeds");

    // Verify deleted
    auto get_result = manager.get_subscription(id);
    TEST_ASSERT(!is_success(get_result), "get after delete fails");

    return true;
}

bool test_manager_statistics() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = false;
    subscription_manager manager(storage, config);

    // Create active subscription
    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy");
    subscription_channel channel;
    channel.endpoint = "https://example.com";
    sub.set_channel(channel);

    auto result = manager.create_subscription(sub);
    TEST_ASSERT(is_success(result), "create succeeds");

    auto stats = manager.get_statistics();
    TEST_ASSERT(stats.active_subscriptions == 1, "one active subscription");

    return true;
}

// =============================================================================
// Handler Tests
// =============================================================================

bool test_handler_type_info() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    auto manager = std::make_shared<subscription_manager>(storage);
    subscription_handler handler(manager);

    TEST_ASSERT(handler.handled_type() == resource_type::subscription,
                "handled type is subscription");
    TEST_ASSERT(handler.type_name() == "Subscription", "type name is Subscription");

    return true;
}

bool test_handler_supported_interactions() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    auto manager = std::make_shared<subscription_manager>(storage);
    subscription_handler handler(manager);

    TEST_ASSERT(handler.supports_interaction(interaction_type::read),
                "supports read");
    TEST_ASSERT(handler.supports_interaction(interaction_type::create),
                "supports create");
    TEST_ASSERT(handler.supports_interaction(interaction_type::update),
                "supports update");
    TEST_ASSERT(handler.supports_interaction(interaction_type::delete_resource),
                "supports delete");
    TEST_ASSERT(handler.supports_interaction(interaction_type::search),
                "supports search");
    TEST_ASSERT(!handler.supports_interaction(interaction_type::vread),
                "does not support vread");

    return true;
}

bool test_handler_search() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    auto manager = std::make_shared<subscription_manager>(storage);
    subscription_handler handler(manager);

    // Create subscriptions
    subscription_resource sub1;
    sub1.set_status(subscription_status::active);
    sub1.set_criteria("ImagingStudy");
    subscription_channel channel;
    channel.endpoint = "https://example.com";
    sub1.set_channel(channel);
    manager->create_subscription(sub1);

    subscription_resource sub2;
    sub2.set_status(subscription_status::off);
    sub2.set_criteria("DiagnosticReport");
    sub2.set_channel(channel);
    manager->create_subscription(sub2);

    // Search all
    std::map<std::string, std::string> empty_params;
    pagination_params pagination;
    auto all_result = handler.search(empty_params, pagination);

    TEST_ASSERT(is_success(all_result), "search all succeeds");
    TEST_ASSERT(get_resource(all_result).total == 2, "found 2 subscriptions");

    // Search by status
    std::map<std::string, std::string> status_params = {{"status", "active"}};
    auto active_result = handler.search(status_params, pagination);

    TEST_ASSERT(is_success(active_result), "search by status succeeds");
    TEST_ASSERT(get_resource(active_result).total == 1, "found 1 active subscription");

    return true;
}

// =============================================================================
// Delivery & HTTP Client Test Helpers
// =============================================================================

namespace {

#ifdef _WIN32
using test_socket_t = SOCKET;
constexpr test_socket_t kInvalidTestSocket = INVALID_SOCKET;
#else
using test_socket_t = int;
constexpr test_socket_t kInvalidTestSocket = -1;
#endif

void close_test_socket(test_socket_t sock) noexcept {
    if (sock != kInvalidTestSocket) {
#ifdef _WIN32
        ::closesocket(sock);
#else
        ::close(sock);
#endif
    }
}

void ensure_test_networking() {
#ifdef _WIN32
    static std::once_flag flag;
    std::call_once(flag, []() {
        WSADATA wsa_data{};
        (void)WSAStartup(MAKEWORD(2, 2), &wsa_data);
    });
#endif
}

bool send_all_test(test_socket_t sock, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
#ifdef _WIN32
        int n = ::send(sock, data.data() + offset,
                       static_cast<int>(data.size() - offset), 0);
#else
        ssize_t n = ::send(sock, data.data() + offset, data.size() - offset, 0);
#endif
        if (n <= 0) {
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    return true;
}

size_t recv_some_test(test_socket_t sock, char* buf, size_t len) {
#ifdef _WIN32
    int n = ::recv(sock, buf, static_cast<int>(len), 0);
#else
    ssize_t n = ::recv(sock, buf, len, 0);
#endif
    return n > 0 ? static_cast<size_t>(n) : 0;
}

std::string read_http_request_from_socket(test_socket_t client_sock) {
    std::string raw;
    char buf[4096];
    size_t header_end = std::string::npos;

    while (header_end == std::string::npos) {
        size_t n = recv_some_test(client_sock, buf, sizeof(buf));
        if (n == 0) {
            return raw;
        }
        raw.append(buf, n);
        header_end = raw.find("\r\n\r\n");
    }

    size_t content_length = 0;
    std::string header_part = raw.substr(0, header_end);
    std::string lower_headers = header_part;
    for (char& ch : lower_headers) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    auto cl_pos = lower_headers.find("content-length:");
    if (cl_pos != std::string::npos) {
        size_t val_start = cl_pos + std::strlen("content-length:");
        auto val_end = lower_headers.find("\r\n", val_start);
        std::string cl_str = lower_headers.substr(
            val_start,
            val_end == std::string::npos ? std::string::npos : val_end - val_start);
        size_t start = cl_str.find_first_not_of(" \t");
        if (start != std::string::npos) {
            content_length = std::stoull(cl_str.substr(start));
        }
    }

    size_t total_expected = header_end + 4 + content_length;
    while (raw.size() < total_expected) {
        size_t n = recv_some_test(client_sock, buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        raw.append(buf, n);
    }

    return raw;
}

uint16_t reserve_closed_loopback_port() {
    ensure_test_networking();
    test_socket_t sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == kInvalidTestSocket) {
        return 0;
    }

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (::bind(sock, reinterpret_cast<struct sockaddr*>(&addr),
               sizeof(addr)) != 0) {
        close_test_socket(sock);
        return 0;
    }

#ifdef _WIN32
    int addr_len = static_cast<int>(sizeof(addr));
#else
    socklen_t addr_len = static_cast<socklen_t>(sizeof(addr));
#endif
    if (::getsockname(sock, reinterpret_cast<struct sockaddr*>(&addr),
                      &addr_len) != 0) {
        close_test_socket(sock);
        return 0;
    }

    uint16_t port = ntohs(addr.sin_port);
    close_test_socket(sock);
    return port;
}

class loopback_http_server {
public:
    loopback_http_server(size_t expected_requests, std::string http_response)
        : expected_requests_(expected_requests),
          http_response_(std::move(http_response)) {}

    ~loopback_http_server() { stop(); }

    bool start() {
        ensure_test_networking();
        listen_sock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_sock_ == kInvalidTestSocket) {
            return false;
        }

        int reuse = 1;
#ifdef _WIN32
        (void)::setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
                           reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#else
        (void)::setsockopt(listen_sock_, SOL_SOCKET, SO_REUSEADDR,
                           &reuse, sizeof(reuse));
#endif

        struct sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

        if (::bind(listen_sock_, reinterpret_cast<struct sockaddr*>(&addr),
                   sizeof(addr)) != 0) {
            close_test_socket(listen_sock_);
            listen_sock_ = kInvalidTestSocket;
            return false;
        }

#ifdef _WIN32
        int addr_len = static_cast<int>(sizeof(addr));
#else
        socklen_t addr_len = static_cast<socklen_t>(sizeof(addr));
#endif
        if (::getsockname(listen_sock_, reinterpret_cast<struct sockaddr*>(&addr),
                          &addr_len) != 0) {
            close_test_socket(listen_sock_);
            listen_sock_ = kInvalidTestSocket;
            return false;
        }
        port_ = ntohs(addr.sin_port);

        if (::listen(listen_sock_, 8) != 0) {
            close_test_socket(listen_sock_);
            listen_sock_ = kInvalidTestSocket;
            return false;
        }

        thread_ = std::thread([this]() { run(); });
        return true;
    }

    void stop() {
        if (listen_sock_ != kInvalidTestSocket) {
            close_test_socket(listen_sock_);
            listen_sock_ = kInvalidTestSocket;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    uint16_t port() const noexcept { return port_; }

    std::vector<std::string> received_requests() const {
        std::lock_guard lock(mutex_);
        return received_;
    }

private:
    void run() {
        for (size_t i = 0; i < expected_requests_; ++i) {
            test_socket_t client_sock =
                ::accept(listen_sock_, nullptr, nullptr);
            if (client_sock == kInvalidTestSocket) {
                break;
            }
            std::string req = read_http_request_from_socket(client_sock);
            {
                std::lock_guard lock(mutex_);
                received_.push_back(std::move(req));
            }
            (void)send_all_test(client_sock, http_response_);
            close_test_socket(client_sock);
        }
    }

    size_t expected_requests_;
    std::string http_response_;
    test_socket_t listen_sock_ = kInvalidTestSocket;
    uint16_t port_ = 0;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<std::string> received_;
};

class recording_http_client final : public http_client {
public:
    explicit recording_http_client(int status_code) : status_code_(status_code) {}

    response post(const std::string& url,
                  const std::string& body,
                  const std::map<std::string, std::string>& headers,
                  std::chrono::milliseconds timeout) override {
        (void)timeout;
        std::lock_guard lock(mutex_);
        last_url_ = url;
        last_body_ = body;
        last_headers_ = headers;
        ++call_count_;

        response resp;
        resp.status_code = status_code_;
        resp.body = "{}";
        return resp;
    }

    size_t call_count() const {
        std::lock_guard lock(mutex_);
        return call_count_;
    }

    std::string last_url() const {
        std::lock_guard lock(mutex_);
        return last_url_;
    }

private:
    int status_code_;
    mutable std::mutex mutex_;
    size_t call_count_ = 0;
    std::string last_url_;
    std::string last_body_;
    std::map<std::string, std::string> last_headers_;
};

}  // namespace

// =============================================================================
// Delivery & HTTP Client Tests (Issue #426)
// =============================================================================

bool test_default_http_client_rejects_invalid_and_unreachable_urls() {
    auto client = create_http_client();
    TEST_ASSERT(client != nullptr, "create_http_client returns non-null");

    const std::map<std::string, std::string> headers = {
        {"Content-Type", "application/fhir+json"}};

    // Empty URL
    auto empty_resp =
        client->post("", "{}", headers, std::chrono::milliseconds(1000));
    TEST_ASSERT(empty_resp.status_code == 0, "empty URL does not return 200");
    TEST_ASSERT(empty_resp.error.has_value(), "empty URL sets error");

    // Malformed URL
    auto malformed_resp = client->post("not-a-valid-url", "{}", headers,
                                       std::chrono::milliseconds(1000));
    TEST_ASSERT(malformed_resp.status_code == 0,
                "malformed URL does not return 200");
    TEST_ASSERT(malformed_resp.error.has_value(), "malformed URL sets error");

    // Unsupported scheme
    auto ftp_resp = client->post("ftp://127.0.0.1/hook", "{}", headers,
                                 std::chrono::milliseconds(1000));
    TEST_ASSERT(ftp_resp.status_code == 0,
                "unsupported scheme does not return 200");
    TEST_ASSERT(ftp_resp.error.has_value(), "unsupported scheme sets error");

    // CRLF header injection rejected
    std::map<std::string, std::string> bad_headers = {
        {"X-Test", "value\r\nInjected: bad"}};
    auto crlf_resp = client->post("http://127.0.0.1:80/hook", "{}", bad_headers,
                                  std::chrono::milliseconds(1000));
    TEST_ASSERT(crlf_resp.status_code == 0,
                "CRLF header injection does not return 200");
    TEST_ASSERT(crlf_resp.error.has_value(), "CRLF header sets error");

    // Unreachable local loopback port must fail (never report HTTP 200)
    uint16_t closed_port = reserve_closed_loopback_port();
    TEST_ASSERT(closed_port != 0, "reserved ephemeral closed port");

    std::string closed_http_url =
        "http://127.0.0.1:" + std::to_string(closed_port) + "/fhir-notify";
    auto conn_refused = client->post(closed_http_url, "{}", headers,
                                     std::chrono::milliseconds(2000));
    TEST_ASSERT(conn_refused.status_code == 0,
                "unreachable HTTP endpoint does not return 200");
    TEST_ASSERT(conn_refused.error.has_value(),
                "unreachable HTTP endpoint reports error");

    // HTTPS to closed port must also fail (TLS error or OpenSSL unavailable)
    std::string closed_https_url =
        "https://127.0.0.1:" + std::to_string(closed_port) + "/fhir-notify";
    auto https_failed = client->post(closed_https_url, "{}", headers,
                                     std::chrono::milliseconds(2000));
    TEST_ASSERT(https_failed.status_code == 0,
                "unreachable HTTPS endpoint does not return 200");
    TEST_ASSERT(https_failed.error.has_value(),
                "unreachable HTTPS endpoint reports error");

    return true;
}

bool test_default_manager_delivers_rest_hook_http_post() {
    const std::string ok_response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/fhir+json\r\n"
        "Content-Length: 2\r\n"
        "Connection: close\r\n"
        "\r\n"
        "{}";

    loopback_http_server server(1, ok_response);
    TEST_ASSERT(server.start(), "loopback HTTP server starts");

    auto storage = std::make_shared<in_memory_subscription_storage>();
    delivery_config config;
    config.enabled = true;
    config.max_retries = 1;
    config.request_timeout = std::chrono::milliseconds(3000);

    // Default constructor uses create_http_client()
    subscription_manager manager(storage, config);

    std::mutex cb_mutex;
    std::condition_variable cb_cv;
    bool callback_fired = false;
    delivery_status callback_status = delivery_status::pending;
    std::optional<std::string> callback_error;
    std::string callback_resource_type;
    std::string callback_resource_id;

    manager.set_event_callback(
        [&](const std::string&, const fhir_resource& res,
            delivery_status status, const std::optional<std::string>& error) {
            std::lock_guard lock(cb_mutex);
            callback_fired = true;
            callback_status = status;
            callback_error = error;
            callback_resource_type = res.type_name();
            callback_resource_id = res.id();
            cb_cv.notify_all();
        });

    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy?status=available");
    subscription_channel channel;
    channel.type = subscription_channel_type::rest_hook;
    channel.endpoint = "http://127.0.0.1:" + std::to_string(server.port()) +
                       "/fhir-notify";
    channel.payload = "application/fhir+json";
    channel.header.push_back("Authorization: Bearer token-426");
    sub.set_channel(channel);

    auto created = manager.create_subscription(sub);
    TEST_ASSERT(is_success(created), "subscription created");

    TEST_ASSERT(manager.start(), "manager starts");

    imaging_study_resource study;
    study.set_id("study-notify-1");
    study.set_status(imaging_study_status::available);

    manager.notify(study);
    manager.stop(true);
    server.stop();

    {
        std::unique_lock lock(cb_mutex);
        TEST_ASSERT(callback_fired, "event callback fired on delivery");
        TEST_ASSERT(callback_status == delivery_status::completed,
                    "callback status is completed");
        TEST_ASSERT(!callback_error.has_value(), "callback has no error");
        TEST_ASSERT(callback_resource_type == "ImagingStudy",
                    "callback receives ImagingStudy resource");
        TEST_ASSERT(callback_resource_id == "study-notify-1",
                    "callback preserves resource ID");
    }

    auto stats = manager.get_statistics();
    TEST_ASSERT(stats.total_notifications_sent == 1, "1 notification sent");
    TEST_ASSERT(stats.successful_deliveries == 1, "1 successful delivery");
    TEST_ASSERT(stats.failed_deliveries == 0, "0 failed deliveries");

    auto requests = server.received_requests();
    TEST_ASSERT(requests.size() == 1, "server received 1 HTTP POST request");
    TEST_ASSERT(requests[0].find("POST /fhir-notify HTTP/1.1\r\n") == 0,
                "request line is POST /fhir-notify HTTP/1.1");
    TEST_ASSERT(requests[0].find("Content-Type: application/fhir+json\r\n") !=
                    std::string::npos,
                "Content-Type header delivered");
    TEST_ASSERT(requests[0].find("Authorization: Bearer token-426\r\n") !=
                    std::string::npos,
                "custom Authorization header delivered");
    TEST_ASSERT(requests[0].find("\"resourceType\": \"ImagingStudy\"") !=
                    std::string::npos,
                "ImagingStudy payload delivered");
    TEST_ASSERT(requests[0].find("\"study-notify-1\"") != std::string::npos,
                "study ID present in POST body");

    return true;
}

bool test_default_manager_handles_delivery_failure_and_retries() {
    // Case A: Unreachable endpoint must fail and mark subscription in error state
    {
        uint16_t closed_port = reserve_closed_loopback_port();
        TEST_ASSERT(closed_port != 0, "reserved ephemeral closed port");

        auto storage = std::make_shared<in_memory_subscription_storage>();
        delivery_config config;
        config.enabled = true;
        config.max_retries = 1;
        config.request_timeout = std::chrono::milliseconds(2000);

        subscription_manager manager(storage, config);

        std::mutex cb_mutex;
        bool callback_fired = false;
        delivery_status callback_status = delivery_status::pending;
        std::optional<std::string> callback_error;

        manager.set_event_callback(
            [&](const std::string&, const fhir_resource&,
                delivery_status status, const std::optional<std::string>& error) {
                std::lock_guard lock(cb_mutex);
                callback_fired = true;
                callback_status = status;
                callback_error = error;
            });

        subscription_resource sub;
        sub.set_status(subscription_status::active);
        sub.set_criteria("ImagingStudy?status=available");
        subscription_channel channel;
        channel.type = subscription_channel_type::rest_hook;
        channel.endpoint =
            "http://127.0.0.1:" + std::to_string(closed_port) + "/notify";
        sub.set_channel(channel);

        auto created = manager.create_subscription(sub);
        TEST_ASSERT(is_success(created), "case A subscription created");
        std::string sub_id = get_resource(created)->id();

        TEST_ASSERT(manager.start(), "case A manager starts");

        imaging_study_resource study;
        study.set_id("study-fail-1");
        study.set_status(imaging_study_status::available);
        manager.notify(study);

        manager.stop(true);

        auto stats = manager.get_statistics();
        TEST_ASSERT(stats.total_notifications_sent == 1,
                    "case A attempted 1 delivery");
        TEST_ASSERT(stats.successful_deliveries == 0,
                    "case A reported 0 successful deliveries");
        TEST_ASSERT(stats.failed_deliveries == 1,
                    "case A reported 1 failed delivery");

        {
            std::lock_guard lock(cb_mutex);
            TEST_ASSERT(callback_fired, "case A callback fired");
            TEST_ASSERT(callback_status == delivery_status::abandoned,
                        "case A callback status is abandoned");
            TEST_ASSERT(callback_error.has_value(),
                        "case A callback error populated");
        }

        auto updated_sub = manager.get_subscription(sub_id);
        TEST_ASSERT(is_success(updated_sub), "case A subscription still stored");
        TEST_ASSERT(get_resource(updated_sub)->status() ==
                        subscription_status::error,
                    "case A subscription transitioned to error status");
        TEST_ASSERT(get_resource(updated_sub)->error().has_value(),
                    "case A subscription error message populated");
    }

    // Case B: HTTP 503 triggers retry and abandons after max_retries
    {
        const std::string err_response =
            "HTTP/1.1 503 Service Unavailable\r\n"
            "Content-Length: 0\r\n"
            "Connection: close\r\n"
            "\r\n";

        loopback_http_server server(2, err_response);
        TEST_ASSERT(server.start(), "case B loopback 503 server starts");

        auto storage = std::make_shared<in_memory_subscription_storage>();
        delivery_config config;
        config.enabled = true;
        config.max_retries = 2;
        config.initial_retry_delay = std::chrono::seconds(0);
        config.max_retry_delay = std::chrono::seconds(1);
        config.request_timeout = std::chrono::milliseconds(3000);

        subscription_manager manager(storage, config);

        std::mutex cb_mutex;
        std::condition_variable cb_cv;
        bool callback_fired = false;
        delivery_status callback_status = delivery_status::pending;
        std::optional<std::string> callback_error;

        manager.set_event_callback(
            [&](const std::string&, const fhir_resource&,
                delivery_status status, const std::optional<std::string>& error) {
                std::lock_guard lock(cb_mutex);
                callback_fired = true;
                callback_status = status;
                callback_error = error;
                cb_cv.notify_all();
            });

        subscription_resource sub;
        sub.set_status(subscription_status::active);
        sub.set_criteria("ImagingStudy?status=available");
        subscription_channel channel;
        channel.type = subscription_channel_type::rest_hook;
        channel.endpoint = "http://127.0.0.1:" + std::to_string(server.port()) +
                           "/retry-hook";
        sub.set_channel(channel);

        auto created = manager.create_subscription(sub);
        TEST_ASSERT(is_success(created), "case B subscription created");
        std::string sub_id = get_resource(created)->id();

        TEST_ASSERT(manager.start(), "case B manager starts");

        imaging_study_resource study;
        study.set_id("study-retry-1");
        study.set_status(imaging_study_status::available);
        manager.notify(study);

        {
            std::unique_lock lock(cb_mutex);
            bool completed = cb_cv.wait_for(
                lock, std::chrono::seconds(5), [&]() { return callback_fired; });
            TEST_ASSERT(completed, "case B abandoned callback arrived after retries");
            TEST_ASSERT(callback_status == delivery_status::abandoned,
                        "case B callback status is abandoned");
            TEST_ASSERT(callback_error.has_value() &&
                            callback_error->find("503") != std::string::npos,
                        "case B error reports HTTP 503");
        }

        manager.stop(true);
        server.stop();

        auto stats = manager.get_statistics();
        TEST_ASSERT(stats.total_notifications_sent == 2,
                    "case B performed 2 attempts (initial + 1 retry)");
        TEST_ASSERT(stats.successful_deliveries == 0,
                    "case B had 0 successful deliveries");
        TEST_ASSERT(stats.failed_deliveries == 1,
                    "case B had 1 failed delivery");

        auto requests = server.received_requests();
        TEST_ASSERT(requests.size() == 2, "case B server saw 2 POST attempts");

        auto updated_sub = manager.get_subscription(sub_id);
        TEST_ASSERT(is_success(updated_sub), "case B subscription still stored");
        TEST_ASSERT(get_resource(updated_sub)->status() ==
                        subscription_status::error,
                    "case B subscription transitioned to error status");
    }

    return true;
}

bool test_manager_custom_http_client_injection() {
    auto storage = std::make_shared<in_memory_subscription_storage>();
    auto client = std::make_unique<recording_http_client>(202);
    auto* client_ptr = client.get();

    delivery_config config;
    config.enabled = true;
    config.max_retries = 1;

    subscription_manager manager(storage, std::move(client), config);

    subscription_resource sub;
    sub.set_status(subscription_status::active);
    sub.set_criteria("ImagingStudy?status=available");
    subscription_channel channel;
    channel.type = subscription_channel_type::rest_hook;
    channel.endpoint = "https://mock.hospital.local/hook";
    sub.set_channel(channel);

    auto created = manager.create_subscription(sub);
    TEST_ASSERT(is_success(created), "custom client subscription created");

    TEST_ASSERT(manager.start(), "custom client manager starts");

    imaging_study_resource study;
    study.set_id("study-custom-1");
    study.set_status(imaging_study_status::available);
    manager.notify(study);

    manager.stop(true);

    auto stats = manager.get_statistics();
    TEST_ASSERT(client_ptr->call_count() == 1, "injected HTTP client invoked once");
    TEST_ASSERT(client_ptr->last_url() == "https://mock.hospital.local/hook",
                "injected HTTP client received endpoint URL");
    TEST_ASSERT(stats.successful_deliveries == 1,
                "injected 202 response counted as delivered");
    TEST_ASSERT(stats.failed_deliveries == 0, "0 failed deliveries");

    return true;
}

}  // namespace pacs::bridge::fhir::test

// =============================================================================
// Main
// =============================================================================

int main() {
    using namespace pacs::bridge::fhir::test;

    int passed = 0;
    int failed = 0;

    std::cout << "=== FHIR Subscription Tests ===" << std::endl;
    std::cout << std::endl;

    std::cout << "--- Status Tests ---" << std::endl;
    RUN_TEST(test_subscription_status_to_string);
    RUN_TEST(test_subscription_status_parsing);
    std::cout << std::endl;

    std::cout << "--- Channel Type Tests ---" << std::endl;
    RUN_TEST(test_channel_type_to_string);
    RUN_TEST(test_channel_type_parsing);
    std::cout << std::endl;

    std::cout << "--- Subscription Resource Tests ---" << std::endl;
    RUN_TEST(test_subscription_resource_creation);
    RUN_TEST(test_subscription_resource_type);
    RUN_TEST(test_subscription_resource_validation);
    RUN_TEST(test_subscription_resource_json_serialization);
    RUN_TEST(test_subscription_resource_json_parsing);
    std::cout << std::endl;

    std::cout << "--- Criteria Parsing Tests ---" << std::endl;
    RUN_TEST(test_criteria_parsing_simple);
    RUN_TEST(test_criteria_parsing_with_params);
    RUN_TEST(test_criteria_parsing_multiple_params);
    RUN_TEST(test_criteria_parsing_empty);
    std::cout << std::endl;

    std::cout << "--- Criteria Matching Tests ---" << std::endl;
    RUN_TEST(test_criteria_matching_type_only);
    RUN_TEST(test_criteria_matching_with_status);
    RUN_TEST(test_criteria_matching_type_mismatch);
    std::cout << std::endl;

    std::cout << "--- Storage Tests ---" << std::endl;
    RUN_TEST(test_in_memory_storage_crud);
    RUN_TEST(test_in_memory_storage_get_active);
    RUN_TEST(test_in_memory_storage_get_by_resource_type);
    std::cout << std::endl;

    std::cout << "--- Manager Tests ---" << std::endl;
    RUN_TEST(test_manager_create_subscription);
    RUN_TEST(test_manager_get_subscription);
    RUN_TEST(test_manager_update_subscription);
    RUN_TEST(test_manager_delete_subscription);
    RUN_TEST(test_manager_statistics);
    std::cout << std::endl;

    std::cout << "--- Handler Tests ---" << std::endl;
    RUN_TEST(test_handler_type_info);
    RUN_TEST(test_handler_supported_interactions);
    RUN_TEST(test_handler_search);
    std::cout << std::endl;

    std::cout << "--- Delivery & HTTP Client Tests ---" << std::endl;
    RUN_TEST(test_default_http_client_rejects_invalid_and_unreachable_urls);
    RUN_TEST(test_default_manager_delivers_rest_hook_http_post);
    RUN_TEST(test_default_manager_handles_delivery_failure_and_retries);
    RUN_TEST(test_manager_custom_http_client_injection);
    std::cout << std::endl;

    std::cout << "================================" << std::endl;
    std::cout << "Results: " << passed << " passed, " << failed << " failed"
              << std::endl;

    return failed > 0 ? 1 : 0;
}
