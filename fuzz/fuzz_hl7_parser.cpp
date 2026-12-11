/**
 * @file fuzz_hl7_parser.cpp
 * @brief Fuzz target for pacs::bridge::hl7::hl7_parser.
 *
 * Exercises lenient and strict HL7 v2.x parsing, header/encoding extraction,
 * escape/unescape routines, segment splitting, and message re-serialization.
 */

#include "pacs/bridge/protocol/hl7/hl7_parser.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

using namespace pacs::bridge::hl7;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // Cap input size to avoid OOM in pathological inputs beyond HL7 limits
    if (size > 1024 * 1024) {
        return 0;
    }

    const std::string_view sv(reinterpret_cast<const char*>(data), size);
    const std::span<const uint8_t> bytes(data, size);

    // Quick utility entrypoints
    (void)hl7_parser::looks_like_hl7(sv);
    auto enc = hl7_parser::extract_encoding(sv);
    (void)hl7_parser::extract_header(sv);
    auto segs = hl7_parser::split_segments(sv);

    const hl7_encoding_characters encoding =
        enc.is_ok() ? enc.value() : hl7_encoding_characters{};

    if (size <= 64 * 1024) {
        auto unescaped = hl7_parser::unescape(sv, encoding);
        (void)hl7_parser::escape(unescaped, encoding);
    }

    if (!segs.empty()) {
        (void)hl7_parser::parse_segment(segs.front(), encoding);
    }

    // Lenient parse
    {
        parser_options lenient_opts;
        lenient_opts.lenient_mode = true;
        lenient_opts.validate_structure = false;
        hl7_parser parser(lenient_opts);
        parse_details details;
        auto msg = parser.parse(bytes, &details);
        if (msg.is_ok()) {
            const auto& m = msg.value();
            (void)m.header();
            (void)m.get_value("MSH.9");
            (void)m.get_value("PID.3");
            (void)m.get_value("PID.5.1");
            (void)m.serialize();
        }
    }

    // Strict parse with structure validation
    {
        parser_options strict_opts;
        strict_opts.lenient_mode = false;
        strict_opts.validate_structure = true;
        hl7_parser parser(strict_opts);
        auto msg = parser.parse(sv);
        if (msg.is_ok()) {
            (void)msg.value().segment_count();
        }
    }

    return 0;
}
