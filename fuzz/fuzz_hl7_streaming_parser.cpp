/**
 * @file fuzz_hl7_streaming_parser.cpp
 * @brief Fuzz target for pacs::bridge::hl7::hl7_streaming_parser.
 *
 * Splits the fuzz input into variable-sized chunks driven by the first byte
 * to exercise incremental segment buffering, boundary splits, and reset().
 */

#include "pacs/bridge/protocol/hl7/hl7_parser.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

using namespace pacs::bridge::hl7;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2 || size > 512 * 1024) {
        return 0;
    }

    // Use first byte to pick chunk size (1..64 bytes) and stop behavior
    const size_t chunk_size = static_cast<size_t>((data[0] & 0x3F) + 1);
    const bool early_stop = (data[0] & 0x40) != 0;
    const std::string_view payload(reinterpret_cast<const char*>(data + 1),
                                   size - 1);

    parser_options opts;
    opts.lenient_mode = (data[0] & 0x80) != 0;
    hl7_streaming_parser parser(opts);

    size_t seen_segments = 0;
    parser.set_segment_callback(
        [&](const hl7_segment& seg, size_t /*index*/) -> bool {
            (void)seg.segment_id();
            ++seen_segments;
            if (early_stop && seen_segments >= 4) {
                return false;
            }
            return true;
        });

    size_t offset = 0;
    while (offset < payload.size()) {
        const size_t n = std::min(chunk_size, payload.size() - offset);
        auto res = parser.feed(payload.substr(offset, n));
        if (res.is_err()) {
            break;
        }
        offset += n;
    }

    (void)parser.encoding();
    (void)parser.header();
    auto finished = parser.finish();
    if (finished.is_ok() && finished.value().has_value()) {
        (void)finished.value()->segment_count();
    }

    // Exercise reset and a second feed with the full payload
    parser.reset();
    (void)parser.feed(payload);
    (void)parser.finish();

    return 0;
}
