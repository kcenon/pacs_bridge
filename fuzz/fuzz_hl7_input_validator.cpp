/**
 * @file fuzz_hl7_input_validator.cpp
 * @brief Fuzz target for pacs::bridge::security::input_validator.
 *
 * Exercises structural validation, MSH validation, SQL/command injection
 * detection, null-byte stripping, and line-ending normalization.
 */

#include "pacs/bridge/security/input_validator.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

using namespace pacs::bridge::security;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // Keep input bounded to catch regex/backtracking issues without OOM
    if (size > 64 * 1024) {
        return 0;
    }

    const std::string_view sv(reinterpret_cast<const char*>(data), size);

    static const input_validator validator;

    (void)validator.check_size(sv);
    (void)validator.validate(sv);
    auto [res, sanitized] = validator.validate_and_sanitize(sv);
    (void)res;
    (void)sanitized;
    (void)validator.validate_msh(sv);
    (void)validator.detect_sql_injection(sv);
    (void)validator.detect_command_injection(sv);
    (void)input_validator::strip_nulls(sv);
    (void)input_validator::normalize_endings(sv);

    return 0;
}
