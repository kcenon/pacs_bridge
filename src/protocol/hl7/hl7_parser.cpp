/**
 * @file hl7_parser.cpp
 * @brief HL7 message parser implementation
 */

#include "pacs/bridge/protocol/hl7/hl7_parser.h"

#include "pacs/bridge/performance/zero_copy_parser.h"
#include "pacs/bridge/tracing/trace_manager.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <sstream>

namespace pacs::bridge::hl7 {

namespace {

[[nodiscard]] constexpr bool is_limit_error(hl7_error error) noexcept {
    return error == hl7_error::message_too_large ||
           error == hl7_error::segment_too_long ||
           error == hl7_error::validation_failed;
}

[[nodiscard]] size_t find_segment_terminator(std::string_view data,
                                             bool allow_lf) noexcept {
    return allow_lf ? data.find_first_of("\r\n")
                    : data.find(HL7_SEGMENT_TERMINATOR);
}

[[nodiscard]] Result<hl7_message_header> extract_header_bounded(
    std::string_view data, size_t max_segment_length) {
    auto encoding_result = hl7_parser::extract_encoding(data);
    if (!encoding_result.is_ok()) {
        return encoding_result.error();
    }

    size_t msh_end = data.find_first_of("\r\n");
    if (msh_end == std::string_view::npos) {
        msh_end = data.length();
    }
    if (msh_end > max_segment_length) {
        return to_error_info(hl7_error::segment_too_long);
    }

    const auto& enc = encoding_result.value();
    const std::string_view msh_line = data.substr(0, msh_end);

    // Extract only MSH-1..MSH-12 directly without allocating a full field vector
    std::array<std::string_view, 12> fields{};
    fields[0] = msh_line.substr(3, 1);

    size_t field_idx = 1;
    size_t pos = 4;
    while (pos < msh_line.size() && field_idx < fields.size()) {
        const size_t sep = msh_line.find(enc.field_separator, pos);
        if (sep == std::string_view::npos) {
            fields[field_idx++] = msh_line.substr(pos);
            break;
        }
        fields[field_idx++] = msh_line.substr(pos, sep - pos);
        pos = sep + 1;
    }

    hl7_message_header header;
    header.encoding = enc;
    header.sending_application = std::string(fields[2]);
    header.sending_facility = std::string(fields[3]);
    header.receiving_application = std::string(fields[4]);
    header.receiving_facility = std::string(fields[5]);

    if (auto ts = hl7_timestamp::parse(fields[6])) {
        header.timestamp = *ts;
    }

    header.security = std::string(fields[7]);

    const std::string_view msh9 = fields[8];
    if (!msh9.empty()) {
        const size_t c1 = msh9.find(enc.component_separator);
        if (c1 == std::string_view::npos) {
            header.type_string = std::string(msh9);
        } else {
            header.type_string = std::string(msh9.substr(0, c1));
            const size_t c2 = msh9.find(enc.component_separator, c1 + 1);
            if (c2 == std::string_view::npos) {
                header.trigger_event = std::string(msh9.substr(c1 + 1));
            } else {
                header.trigger_event =
                    std::string(msh9.substr(c1 + 1, c2 - (c1 + 1)));
                const size_t c3 = msh9.find(enc.component_separator, c2 + 1);
                header.message_structure = std::string(
                    (c3 == std::string_view::npos)
                        ? msh9.substr(c2 + 1)
                        : msh9.substr(c2 + 1, c3 - (c2 + 1)));
            }
        }
        header.type = parse_message_type(header.type_string);
    }

    header.message_control_id = std::string(fields[9]);
    header.processing_id = std::string(fields[10]);
    header.version_id = std::string(fields[11]);

    return header;
}

}  // namespace

// =============================================================================
// hl7_parser::impl
// =============================================================================

class hl7_parser::impl {
public:
    parser_options options_;

    explicit impl(const parser_options& options) : options_(options) {}
};

// =============================================================================
// hl7_parser Implementation
// =============================================================================

hl7_parser::hl7_parser() : pimpl_(std::make_unique<impl>(parser_options{})) {}

hl7_parser::hl7_parser(const parser_options& options)
    : pimpl_(std::make_unique<impl>(options)) {}

hl7_parser::~hl7_parser() = default;

hl7_parser::hl7_parser(hl7_parser&&) noexcept = default;
hl7_parser& hl7_parser::operator=(hl7_parser&&) noexcept = default;

Result<hl7_message> hl7_parser::parse(
    std::string_view data, parse_details* details) const {
    // Start tracing span
    auto span = tracing::trace_manager::instance().start_span(
        "hl7_parse", tracing::span_kind::internal);
    span.set_attribute("hl7.message_size", static_cast<int64_t>(data.size()));

    auto start = std::chrono::steady_clock::now();

    // Size check before preprocessing to prevent stripping bombs
    if (data.size() > pimpl_->options_.max_message_size) {
        span.set_error("HL7 parsing failed");
        return to_error_info(hl7_error::message_too_large);
    }

    // Preprocessing
    std::string_view processed = data;

    // Strip trailing whitespace if enabled while guarding against padding floods
    if (pimpl_->options_.strip_trailing_whitespace) {
        size_t stripped_bytes = 0;
        size_t stripped_terminators = 0;
        while (!processed.empty() &&
               (processed.back() == '\r' || processed.back() == '\n' ||
                processed.back() == ' ')) {
            if (processed.back() == '\n') {
                if (processed.size() >= 2 &&
                    processed[processed.size() - 2] == '\r') {
                    processed.remove_suffix(2);
                    stripped_bytes += 2;
                } else {
                    processed.remove_suffix(1);
                    stripped_bytes += 1;
                }
                ++stripped_terminators;
            } else if (processed.back() == '\r') {
                processed.remove_suffix(1);
                stripped_bytes += 1;
                ++stripped_terminators;
            } else {
                processed.remove_suffix(1);
                stripped_bytes += 1;
            }

            if (stripped_terminators > pimpl_->options_.max_segments) {
                span.set_error("HL7 parsing failed");
                return to_error_info(hl7_error::message_too_large);
            }
            if (stripped_bytes > pimpl_->options_.max_segment_length) {
                span.set_error("HL7 parsing failed");
                return to_error_info(hl7_error::segment_too_long);
            }
        }
    }

    // Empty check after trimming
    if (processed.empty()) {
        return to_error_info(hl7_error::empty_message);
    }

    // Extract encoding characters
    auto encoding_result = extract_encoding(processed);
    if (!encoding_result.is_ok()) {
        return encoding_result.error();
    }

    auto result = parse(processed, encoding_result.value(), details);

    if (details) {
        auto end = std::chrono::steady_clock::now();
        details->parse_time_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                     end - start)
                                     .count();
        details->original_size = data.size();

        // Add tracing attributes
        span.set_attribute("hl7.parse_time_us", static_cast<int64_t>(details->parse_time_us));
        span.set_attribute("hl7.segment_count", static_cast<int64_t>(details->segment_count));
        span.set_attribute("hl7.field_count", static_cast<int64_t>(details->field_count));
        if (!details->detected_message_type.empty()) {
            span.set_attribute("hl7.message_type", details->detected_message_type);
        }
        if (!details->detected_version.empty()) {
            span.set_attribute("hl7.version", details->detected_version);
        }
    }

    if (!result.is_ok()) {
        span.set_error("HL7 parsing failed");
    }

    return result;
}

Result<hl7_message> hl7_parser::parse(
    std::span<const uint8_t> data, parse_details* details) const {
    std::string_view sv(reinterpret_cast<const char*>(data.data()), data.size());
    return parse(sv, details);
}

Result<hl7_message> hl7_parser::parse(
    std::string_view data, const hl7_encoding_characters& encoding,
    parse_details* details) const {
    if (data.empty()) {
        return to_error_info(hl7_error::empty_message);
    }

    if (data.size() > pimpl_->options_.max_message_size) {
        return to_error_info(hl7_error::message_too_large);
    }

    auto result =
        hl7_message::parse(data, encoding, pimpl_->options_.to_limits());

    if (result && details) {
        details->segment_count = result->segment_count();

        // Count total fields
        size_t field_count = 0;
        for (size_t i = 0; i < result->segment_count(); ++i) {
            field_count += result->segment_at(i).field_count();
        }
        details->field_count = field_count;

        // Extract header info
        auto header = result->header();
        details->detected_version = header.version_id;
        details->detected_message_type = header.full_message_type();
    }

    // Validate if requested
    if (result && pimpl_->options_.validate_structure) {
        auto validation = result->validate();
        if (!validation.valid) {
            // Add warnings to details
            if (details) {
                for (const auto& issue : validation.issues) {
                    details->warnings.push_back(issue.message);
                }
            }

            // In strict mode, fail on validation errors
            if (!pimpl_->options_.lenient_mode) {
                return to_error_info(hl7_error::validation_failed);
            }
        }
    }

    // Convert std::expected to Result
    if (result) {
        return std::move(*result);
    }
    return to_error_info(result.error());
}

Result<hl7_encoding_characters> hl7_parser::extract_encoding(
    std::string_view data) {
    if (data.length() < 8) {
        return to_error_info(hl7_error::invalid_msh);
    }

    if (data.substr(0, 3) != "MSH") {
        return to_error_info(hl7_error::missing_msh);
    }

    hl7_encoding_characters encoding;
    encoding.field_separator = data[3];

    if (data.length() >= 8) {
        encoding.component_separator = data[4];
        encoding.repetition_separator = data[5];
        encoding.escape_character = data[6];
        encoding.subcomponent_separator = data[7];
    }

    return encoding;
}

Result<hl7_message_header> hl7_parser::extract_header(
    std::string_view data) {
    return extract_header_bounded(data, HL7_MAX_SEGMENT_LENGTH);
}

bool hl7_parser::looks_like_hl7(std::string_view data) noexcept {
    if (data.length() < 8) {
        return false;
    }

    // Check for MSH segment
    if (data.substr(0, 3) != "MSH") {
        return false;
    }

    // Check for typical field separator
    char fs = data[3];
    if (fs != '|' && !std::ispunct(static_cast<unsigned char>(fs))) {
        return false;
    }

    return true;
}

std::string hl7_parser::unescape(std::string_view data,
                                  const hl7_encoding_characters& encoding) {
    std::string result;
    result.reserve(data.length());

    for (size_t i = 0; i < data.length(); ++i) {
        if (data[i] == encoding.escape_character && i + 2 < data.length()) {
            size_t end_escape = data.find(encoding.escape_character, i + 1);

            if (end_escape != std::string_view::npos) {
                std::string_view escape_seq = data.substr(i + 1, end_escape - i - 1);

                if (escape_seq == "F") {
                    result += encoding.field_separator;
                    i = end_escape;
                    continue;
                } else if (escape_seq == "S") {
                    result += encoding.component_separator;
                    i = end_escape;
                    continue;
                } else if (escape_seq == "T") {
                    result += encoding.subcomponent_separator;
                    i = end_escape;
                    continue;
                } else if (escape_seq == "R") {
                    result += encoding.repetition_separator;
                    i = end_escape;
                    continue;
                } else if (escape_seq == "E") {
                    result += encoding.escape_character;
                    i = end_escape;
                    continue;
                } else if (escape_seq == ".br") {
                    result += '\n';
                    i = end_escape;
                    continue;
                } else if (escape_seq.length() >= 2 && escape_seq[0] == 'X') {
                    // Hex encoding: \Xhh\ format (e.g., \X0D\ for CR)
                    std::string_view hex_sv = escape_seq.substr(1);
                    int value = 0;
                    auto [ptr, ec] = std::from_chars(
                        hex_sv.data(), hex_sv.data() + hex_sv.size(), value, 16);
                    if (ec == std::errc{} && ptr != hex_sv.data()) {
                        result += static_cast<char>(value);
                        i = end_escape;
                        continue;
                    }
                }
            }
        }
        result += data[i];
    }

    return result;
}

std::string hl7_parser::escape(std::string_view data,
                                const hl7_encoding_characters& encoding) {
    std::string result;
    result.reserve(data.length() * 2);

    for (char c : data) {
        if (c == encoding.field_separator) {
            result += encoding.escape_character;
            result += 'F';
            result += encoding.escape_character;
        } else if (c == encoding.component_separator) {
            result += encoding.escape_character;
            result += 'S';
            result += encoding.escape_character;
        } else if (c == encoding.subcomponent_separator) {
            result += encoding.escape_character;
            result += 'T';
            result += encoding.escape_character;
        } else if (c == encoding.repetition_separator) {
            result += encoding.escape_character;
            result += 'R';
            result += encoding.escape_character;
        } else if (c == encoding.escape_character) {
            result += encoding.escape_character;
            result += 'E';
            result += encoding.escape_character;
        } else if (c == '\n') {
            result += encoding.escape_character;
            result += ".br";
            result += encoding.escape_character;
        } else {
            result += c;
        }
    }

    return result;
}

const parser_options& hl7_parser::options() const noexcept {
    return pimpl_->options_;
}

void hl7_parser::set_options(const parser_options& options) {
    pimpl_->options_ = options;
}

Result<hl7_segment> hl7_parser::parse_segment(
    std::string_view segment_data, const hl7_encoding_characters& encoding) {
    return parse_segment(segment_data, encoding, hl7_parse_limits{});
}

Result<hl7_segment> hl7_parser::parse_segment(
    std::string_view segment_data, const hl7_encoding_characters& encoding,
    const hl7_parse_limits& limits) {
    auto result = hl7_segment::parse(segment_data, encoding, limits);
    if (result) {
        return std::move(*result);
    }
    return to_error_info(result.error());
}

std::vector<std::string_view> hl7_parser::split_segments(std::string_view data) {
    auto res = split_segments(data, hl7_parse_limits{});
    if (res.is_ok()) {
        return std::move(res.value());
    }
    return {};
}

Result<std::vector<std::string_view>> hl7_parser::split_segments(
    std::string_view data, const hl7_parse_limits& limits) {
    if (data.size() > limits.max_message_size) {
        return to_error_info(hl7_error::message_too_large);
    }

    std::vector<std::string_view> segments;

    size_t start = 0;
    size_t line_terminators = 0;
    const size_t len = data.length();

    for (size_t pos = 0; pos <= len; ++pos) {
        const bool is_end = (pos == len);
        const bool is_cr = (!is_end && data[pos] == HL7_SEGMENT_TERMINATOR);
        const bool is_lf =
            (!is_end && limits.allow_lf_terminator && data[pos] == HL7_LINE_FEED);

        if (!is_end && !is_cr && !is_lf) {
            if (pos - start >= limits.max_segment_length) {
                return to_error_info(hl7_error::segment_too_long);
            }
            continue;
        }

        if (!is_end) {
            ++line_terminators;
            if (line_terminators > limits.max_segments) {
                return to_error_info(hl7_error::message_too_large);
            }
        }

        if (pos > start) {
            std::string_view seg = data.substr(start, pos - start);
            if (seg.length() > limits.max_segment_length) {
                return to_error_info(hl7_error::segment_too_long);
            }

            // Trim trailing CR/LF
            while (!seg.empty() &&
                   (seg.back() == '\r' || seg.back() == '\n')) {
                seg = seg.substr(0, seg.length() - 1);
            }

            if (!seg.empty()) {
                if (segments.size() >= limits.max_segments) {
                    return to_error_info(hl7_error::message_too_large);
                }
                segments.push_back(seg);
            }
        }

        if (is_cr && pos + 1 < len && limits.allow_lf_terminator &&
            data[pos + 1] == HL7_LINE_FEED) {
            ++pos;
        }
        start = pos + 1;
    }

    return segments;
}

// =============================================================================
// hl7_streaming_parser::impl
// =============================================================================

class hl7_streaming_parser::impl {
public:
    parser_options options_;
    segment_callback callback_;
    std::string buffer_;
    std::optional<hl7_encoding_characters> encoding_;
    std::optional<hl7_message_header> header_;
    std::vector<hl7_segment> segments_;
    size_t segment_index_ = 0;
    size_t total_bytes_ = 0;
    size_t line_terminators_ = 0;
    bool prev_was_cr_ = false;
    bool stopped_ = false;

    explicit impl(const parser_options& options) : options_(options) {}

    VoidResult process_segment(std::string_view segment_data,
                               bool& stop_requested) {
        // Trim trailing CR/LF
        while (!segment_data.empty() &&
               (segment_data.back() == '\r' || segment_data.back() == '\n')) {
            segment_data.remove_suffix(1);
        }

        if (segment_data.empty()) {
            return kcenon::common::ok();
        }

        if (segment_data.length() > options_.max_segment_length) {
            return to_error_info(hl7_error::segment_too_long);
        }

        if (segments_.size() >= options_.max_segments) {
            return to_error_info(hl7_error::message_too_large);
        }

        if (!encoding_) {
            auto enc_result = hl7_parser::extract_encoding(segment_data);
            if (!enc_result.is_ok()) {
                return enc_result.error();
            }
            encoding_ = enc_result.value();

            auto header_result = extract_header_bounded(
                segment_data, options_.max_segment_length);
            if (header_result.is_ok()) {
                header_ = header_result.value();
            }
        }

        auto seg_result = hl7_segment::parse(
            segment_data, *encoding_, options_.to_limits());
        if (!seg_result) {
            if (is_limit_error(seg_result.error()) || !options_.lenient_mode) {
                return to_error_info(seg_result.error());
            }
            return kcenon::common::ok();
        }

        if (callback_) {
            if (!callback_(*seg_result, segment_index_)) {
                stop_requested = true;
                return kcenon::common::ok();
            }
        }

        segments_.push_back(std::move(*seg_result));
        ++segment_index_;
        return kcenon::common::ok();
    }
};

// =============================================================================
// hl7_streaming_parser Implementation
// =============================================================================

hl7_streaming_parser::hl7_streaming_parser(const parser_options& options)
    : pimpl_(std::make_unique<impl>(options)) {}

hl7_streaming_parser::~hl7_streaming_parser() = default;

VoidResult hl7_streaming_parser::feed(std::string_view data) {
    if (pimpl_->stopped_ || data.empty()) {
        return kcenon::common::ok();
    }

    if (data.size() > pimpl_->options_.max_message_size ||
        pimpl_->total_bytes_ >
            pimpl_->options_.max_message_size - data.size()) {
        pimpl_->buffer_.clear();
        return to_error_info(hl7_error::message_too_large);
    }
    pimpl_->total_bytes_ += data.size();

    if (pimpl_->options_.allow_lf_terminator && pimpl_->prev_was_cr_) {
        pimpl_->prev_was_cr_ = false;
        if (data.front() == HL7_LINE_FEED) {
            data.remove_prefix(1);
            if (data.empty()) {
                return kcenon::common::ok();
            }
        }
    }

    size_t offset = 0;
    bool stop_requested = false;
    while (offset < data.size()) {
        const size_t term = find_segment_terminator(
            data.substr(offset), pimpl_->options_.allow_lf_terminator);
        if (term == std::string_view::npos) {
            const std::string_view tail = data.substr(offset);
            if (tail.size() > pimpl_->options_.max_segment_length ||
                pimpl_->buffer_.size() >
                    pimpl_->options_.max_segment_length - tail.size()) {
                pimpl_->buffer_.clear();
                return to_error_info(hl7_error::segment_too_long);
            }
            pimpl_->buffer_.append(tail);
            break;
        }

        if (term > pimpl_->options_.max_segment_length ||
            pimpl_->buffer_.size() >
                pimpl_->options_.max_segment_length - term) {
            pimpl_->buffer_.clear();
            return to_error_info(hl7_error::segment_too_long);
        }

        ++pimpl_->line_terminators_;
        if (pimpl_->line_terminators_ > pimpl_->options_.max_segments) {
            pimpl_->buffer_.clear();
            return to_error_info(hl7_error::message_too_large);
        }

        std::string_view segment_view;
        if (!pimpl_->buffer_.empty()) {
            pimpl_->buffer_.append(data.substr(offset, term));
            segment_view = pimpl_->buffer_;
        } else {
            segment_view = data.substr(offset, term);
        }

        auto seg_res = pimpl_->process_segment(segment_view, stop_requested);
        pimpl_->buffer_.clear();
        if (!seg_res.is_ok()) {
            return seg_res;
        }

        if (stop_requested) {
            pimpl_->stopped_ = true;
            break;
        }

        const char term_char = data[offset + term];
        offset += term + 1;
        if (term_char == HL7_SEGMENT_TERMINATOR &&
            pimpl_->options_.allow_lf_terminator) {
            if (offset < data.size()) {
                if (data[offset] == HL7_LINE_FEED) {
                    ++offset;
                }
            } else {
                pimpl_->prev_was_cr_ = true;
            }
        }
    }

    return kcenon::common::ok();
}

void hl7_streaming_parser::set_segment_callback(segment_callback callback) {
    pimpl_->callback_ = std::move(callback);
}

Result<std::optional<hl7_message>> hl7_streaming_parser::finish() {
    if (!pimpl_->stopped_ && !pimpl_->buffer_.empty()) {
        if (pimpl_->buffer_.size() > pimpl_->options_.max_segment_length) {
            pimpl_->buffer_.clear();
            return to_error_info(hl7_error::segment_too_long);
        }

        // Final segment without terminator
        std::string_view segment_data = pimpl_->buffer_;

        // Trim trailing whitespace
        while (!segment_data.empty() &&
               (segment_data.back() == '\r' || segment_data.back() == '\n' ||
                segment_data.back() == ' ')) {
            segment_data.remove_suffix(1);
        }

        if (!segment_data.empty()) {
            if (!pimpl_->encoding_) {
                auto enc_result = hl7_parser::extract_encoding(segment_data);
                if (enc_result.is_ok()) {
                    pimpl_->encoding_ = enc_result.value();
                    auto header_result = extract_header_bounded(
                        segment_data, pimpl_->options_.max_segment_length);
                    if (header_result.is_ok()) {
                        pimpl_->header_ = header_result.value();
                    }
                } else if (!pimpl_->options_.lenient_mode) {
                    pimpl_->buffer_.clear();
                    return enc_result.error();
                }
            }

            if (pimpl_->encoding_) {
                if (pimpl_->segments_.size() >= pimpl_->options_.max_segments) {
                    pimpl_->buffer_.clear();
                    return to_error_info(hl7_error::message_too_large);
                }

                auto seg_result = hl7_segment::parse(
                    segment_data, *pimpl_->encoding_,
                    pimpl_->options_.to_limits());
                if (!seg_result) {
                    if (is_limit_error(seg_result.error()) ||
                        !pimpl_->options_.lenient_mode) {
                        pimpl_->buffer_.clear();
                        return to_error_info(seg_result.error());
                    }
                } else {
                    bool allow_push = true;
                    if (pimpl_->callback_) {
                        allow_push =
                            pimpl_->callback_(*seg_result, pimpl_->segment_index_);
                    }
                    if (allow_push) {
                        pimpl_->segments_.push_back(std::move(*seg_result));
                    }
                }
            }
        }
    }

    pimpl_->buffer_.clear();
    pimpl_->total_bytes_ = 0;
    pimpl_->line_terminators_ = 0;
    pimpl_->prev_was_cr_ = false;
    pimpl_->stopped_ = false;

    if (pimpl_->segments_.empty()) {
        pimpl_->segment_index_ = 0;
        return Result<std::optional<hl7_message>>::ok(std::nullopt);
    }

    // Build message from collected segments
    hl7_message msg;
    msg.set_encoding(*pimpl_->encoding_);

    for (auto& seg : pimpl_->segments_) {
        msg.insert_segment(msg.segment_count(), std::move(seg));
    }

    pimpl_->segments_.clear();
    pimpl_->segment_index_ = 0;

    return Result<std::optional<hl7_message>>::ok(std::move(msg));
}

void hl7_streaming_parser::reset() {
    pimpl_->buffer_.clear();
    pimpl_->encoding_.reset();
    pimpl_->header_.reset();
    pimpl_->segments_.clear();
    pimpl_->segment_index_ = 0;
    pimpl_->total_bytes_ = 0;
    pimpl_->line_terminators_ = 0;
    pimpl_->prev_was_cr_ = false;
    pimpl_->stopped_ = false;
}

std::optional<hl7_encoding_characters> hl7_streaming_parser::encoding() const {
    return pimpl_->encoding_;
}

std::optional<hl7_message_header> hl7_streaming_parser::header() const {
    return pimpl_->header_;
}

}  // namespace pacs::bridge::hl7
