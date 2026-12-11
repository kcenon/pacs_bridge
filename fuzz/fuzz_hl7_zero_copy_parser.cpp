/**
 * @file fuzz_hl7_zero_copy_parser.cpp
 * @brief Fuzz target for pacs::bridge::performance::zero_copy_parser.
 *
 * Exercises zero-copy string_view indexing, lazy field/component/subcomponent
 * access, and MSH quick accessors against untrusted byte buffers.
 */

#include "pacs/bridge/performance/zero_copy_parser.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

using namespace pacs::bridge::performance;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 1024 * 1024) {
        return 0;
    }

    const std::string_view sv(reinterpret_cast<const char*>(data), size);
    const std::span<const uint8_t> bytes(data, size);

    auto parsed = zero_copy_parser::parse(bytes);
    if (!parsed.has_value()) {
        // Also exercise encoding-chars helper directly on short prefixes
        if (size >= 4) {
            (void)hl7_encoding_chars::from_msh2(sv.substr(0, 4));
        }
        return 0;
    }

    (void)parsed->valid();
    (void)parsed->message_type();
    (void)parsed->message_control_id();
    (void)parsed->sending_application();
    (void)parsed->sending_facility();
    (void)parsed->receiving_application();
    (void)parsed->receiving_facility();
    (void)parsed->message_datetime();
    (void)parsed->version_id();

    const size_t seg_count = parsed->segment_count();
    for (size_t i = 0; i < seg_count && i < 64; ++i) {
        auto seg = parsed->segment(i);
        if (!seg.has_value()) {
            continue;
        }
        (void)seg->segment_id();
        (void)seg->is_msh();
        (void)seg->raw();
        const size_t fc = seg->field_count();
        for (size_t f = 1; f <= fc && f <= 16; ++f) {
            (void)seg->field(f);
            (void)seg->component(f, 1);
            (void)seg->component(f, 2);
            (void)seg->subcomponent(f, 1, 1);
        }
    }

    for (std::string_view id : {"MSH", "PID", "PV1", "OBR", "OBX", "ORC"}) {
        if (parsed->has_segment(id)) {
            auto seg = parsed->segment(id);
            if (seg.has_value()) {
                (void)seg->field(3);
                (void)seg->component(5, 1);
            }
            (void)parsed->segments(id);
        }
    }

    return 0;
}
