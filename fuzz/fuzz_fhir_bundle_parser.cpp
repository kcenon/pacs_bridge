/**
 * @file fuzz_fhir_bundle_parser.cpp
 * @brief Fuzz target for pacs::bridge::emr::fhir_bundle::parse.
 *
 * Exercises FHIR R4 Bundle JSON parsing, link/entry inspection, and
 * re-serialization on untrusted JSON payloads.
 */

#include "pacs/bridge/emr/fhir_bundle.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

using namespace pacs::bridge::emr;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size > 512 * 1024) {
        return 0;
    }

    const std::string_view sv(reinterpret_cast<const char*>(data), size);

    auto bundle = fhir_bundle::parse(sv);
    if (bundle.has_value()) {
        (void)bundle->empty();
        (void)bundle->get_link(link_relation::self);
        (void)bundle->get_link(link_relation::next);
        (void)bundle->get_link(link_relation::previous);
        (void)bundle->to_json();
    }

    return 0;
}
