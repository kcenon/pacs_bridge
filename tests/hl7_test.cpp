/**
 * @file hl7_test.cpp
 * @brief Comprehensive unit tests for HL7 v2.x message handling module
 *
 * Tests for HL7 message parsing, building, types, and utilities.
 * Uses Google Test (gtest) framework.
 * Target coverage: >= 85%
 *
 * @see https://github.com/kcenon/pacs_bridge/issues/6
 * @see https://github.com/kcenon/pacs_bridge/issues/8
 * @see https://github.com/kcenon/pacs_bridge/issues/21
 */

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "pacs/bridge/protocol/hl7/hl7_builder.h"
#include "pacs/bridge/protocol/hl7/hl7_message.h"
#include "pacs/bridge/protocol/hl7/hl7_parser.h"
#include "pacs/bridge/protocol/hl7/hl7_types.h"
#include "pacs/bridge/protocol/hl7/hl7_validator.h"

#include "test_helpers.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#include <unistd.h>
#endif

namespace pacs::bridge::hl7 {
namespace {

using namespace ::testing;
using namespace pacs::bridge::test;

// =============================================================================
// HL7 Types Tests
// =============================================================================

class HL7TypesTest : public pacs_bridge_test {};

TEST_F(HL7TypesTest, EncodingCharactersDefault) {
    hl7_encoding_characters enc;

    EXPECT_EQ(enc.field_separator, '|');
    EXPECT_EQ(enc.component_separator, '^');
    EXPECT_EQ(enc.repetition_separator, '~');
    EXPECT_EQ(enc.escape_character, '\\');
    EXPECT_EQ(enc.subcomponent_separator, '&');
}

TEST_F(HL7TypesTest, EncodingCharactersToMsh2) {
    hl7_encoding_characters enc;
    EXPECT_EQ(enc.to_msh2(), "^~\\&");

    enc.component_separator = '#';
    EXPECT_EQ(enc.to_msh2(), "#~\\&");
}

TEST_F(HL7TypesTest, EncodingCharactersFromMsh2) {
    auto enc = hl7_encoding_characters::from_msh2("^~\\&");
    EXPECT_EQ(enc.component_separator, '^');
    EXPECT_EQ(enc.repetition_separator, '~');
    EXPECT_EQ(enc.escape_character, '\\');
    EXPECT_EQ(enc.subcomponent_separator, '&');

    // Custom encoding
    auto enc2 = hl7_encoding_characters::from_msh2("#*!@");
    EXPECT_EQ(enc2.component_separator, '#');
    EXPECT_EQ(enc2.repetition_separator, '*');
}

TEST_F(HL7TypesTest, EncodingIsDefault) {
    hl7_encoding_characters enc;
    EXPECT_TRUE(enc.is_default());

    enc.component_separator = '#';
    EXPECT_FALSE(enc.is_default());
}

TEST_F(HL7TypesTest, ErrorCodes) {
    EXPECT_EQ(to_error_code(hl7_error::empty_message), -950);
    EXPECT_EQ(to_error_code(hl7_error::missing_msh), -951);
    EXPECT_EQ(to_error_code(hl7_error::invalid_msh), -952);
    EXPECT_EQ(to_error_code(hl7_error::invalid_segment), -953);
    EXPECT_EQ(to_error_code(hl7_error::parse_error), -966);

    EXPECT_STREQ(to_string(hl7_error::invalid_segment), "Invalid segment structure");
    EXPECT_STREQ(to_string(hl7_error::missing_msh), "Missing required MSH segment");
}

TEST_F(HL7TypesTest, MessageTypeEnum) {
    // to_string tests
    EXPECT_STREQ(to_string(message_type::ADT), "ADT");
    EXPECT_STREQ(to_string(message_type::ORM), "ORM");
    EXPECT_STREQ(to_string(message_type::ORU), "ORU");
    EXPECT_STREQ(to_string(message_type::ACK), "ACK");
    EXPECT_STREQ(to_string(message_type::UNKNOWN), "UNKNOWN");

    // parse_message_type tests
    EXPECT_EQ(parse_message_type("ADT"), message_type::ADT);
    EXPECT_EQ(parse_message_type("ORM"), message_type::ORM);
    EXPECT_EQ(parse_message_type("ORU"), message_type::ORU);
    EXPECT_EQ(parse_message_type("ACK"), message_type::ACK);
    EXPECT_EQ(parse_message_type("INVALID"), message_type::UNKNOWN);
    EXPECT_EQ(parse_message_type("SIU"), message_type::SIU);
}

TEST_F(HL7TypesTest, AckCodeEnum) {
    // to_string tests
    EXPECT_STREQ(to_string(ack_code::AA), "AA");
    EXPECT_STREQ(to_string(ack_code::AE), "AE");
    EXPECT_STREQ(to_string(ack_code::AR), "AR");
    EXPECT_STREQ(to_string(ack_code::CA), "CA");
    EXPECT_STREQ(to_string(ack_code::CE), "CE");
    EXPECT_STREQ(to_string(ack_code::CR), "CR");

    // parse_ack_code tests
    EXPECT_EQ(parse_ack_code("AA"), ack_code::AA);
    EXPECT_EQ(parse_ack_code("AE"), ack_code::AE);
    EXPECT_EQ(parse_ack_code("AR"), ack_code::AR);
    EXPECT_EQ(parse_ack_code("CA"), ack_code::CA);
    EXPECT_EQ(parse_ack_code("INVALID"), ack_code::AA);

    // is_ack_success tests
    EXPECT_TRUE(is_ack_success(ack_code::AA));
    EXPECT_TRUE(is_ack_success(ack_code::CA));
    EXPECT_FALSE(is_ack_success(ack_code::AE));
    EXPECT_FALSE(is_ack_success(ack_code::AR));
}

TEST_F(HL7TypesTest, HL7Timestamp) {
    // Parse full timestamp
    auto ts = hl7_timestamp::parse("20240115103045");
    ASSERT_TRUE(ts.has_value());
    EXPECT_EQ(ts->year, 2024);
    EXPECT_EQ(ts->month, 1);
    EXPECT_EQ(ts->day, 15);
    EXPECT_EQ(ts->hour, 10);
    EXPECT_EQ(ts->minute, 30);
    EXPECT_EQ(ts->second, 45);

    // Format timestamp
    std::string formatted = ts->to_string();
    EXPECT_THAT(formatted.substr(0, 8), Eq("20240115"));

    // Now timestamp
    auto now = hl7_timestamp::now();
    EXPECT_GE(now.year, 2024);

    // Date-only parsing
    auto date_only = hl7_timestamp::parse("20240515");
    ASSERT_TRUE(date_only.has_value());
    EXPECT_EQ(date_only->year, 2024);
    EXPECT_EQ(date_only->month, 5);
    EXPECT_EQ(date_only->day, 15);

    // Invalid timestamp
    auto invalid = hl7_timestamp::parse("invalid");
    EXPECT_FALSE(invalid.has_value());
}

TEST_F(HL7TypesTest, HL7PersonName) {
    hl7_person_name name;
    name.family_name = "DOE";
    name.given_name = "JOHN";
    name.middle_name = "WILLIAM";
    name.suffix = "JR";
    name.prefix = "DR";

    EXPECT_FALSE(name.empty());

    std::string display = name.display_name();
    EXPECT_THAT(display, HasSubstr("JOHN"));
    EXPECT_THAT(display, HasSubstr("DOE"));

    std::string formatted = name.formatted_name();
    EXPECT_FALSE(formatted.empty());

    // Empty name
    hl7_person_name empty_name;
    EXPECT_TRUE(empty_name.empty());
}

TEST_F(HL7TypesTest, HL7Address) {
    hl7_address addr;
    addr.street1 = "123 MAIN ST";
    addr.city = "SPRINGFIELD";
    addr.state = "IL";
    addr.postal_code = "62701";
    addr.country = "USA";

    EXPECT_FALSE(addr.empty());

    std::string formatted = addr.formatted();
    EXPECT_THAT(formatted, HasSubstr("123 MAIN ST"));
    EXPECT_THAT(formatted, HasSubstr("SPRINGFIELD"));

    // Empty address
    hl7_address empty_addr;
    EXPECT_TRUE(empty_addr.empty());
}

TEST_F(HL7TypesTest, HL7PatientId) {
    hl7_patient_id pid;
    pid.id = "12345";
    pid.assigning_authority = "HOSPITAL";
    pid.id_type = "MR";

    EXPECT_FALSE(pid.empty());

    // Equality
    hl7_patient_id pid2;
    pid2.id = "12345";
    pid2.assigning_authority = "HOSPITAL";
    pid2.id_type = "MRN";
    EXPECT_EQ(pid, pid2);

    // Empty patient id
    hl7_patient_id empty_pid;
    EXPECT_TRUE(empty_pid.empty());
}

TEST_F(HL7TypesTest, HL7MessageHeader) {
    hl7_message_header header;
    header.sending_application = "HIS";
    header.sending_facility = "HOSPITAL";
    header.receiving_application = "PACS";
    header.receiving_facility = "RADIOLOGY";
    header.type = message_type::ADT;
    header.type_string = "ADT";
    header.trigger_event = "A01";
    header.message_control_id = "MSG001";
    header.processing_id = "P";
    header.version_id = "2.4";

    EXPECT_EQ(header.sending_application, "HIS");
    EXPECT_EQ(header.type, message_type::ADT);
    EXPECT_EQ(header.trigger_event, "A01");
    EXPECT_FALSE(header.is_ack());
    EXPECT_EQ(header.full_message_type(), "ADT^A01");
}

TEST_F(HL7TypesTest, ValidationResult) {
    validation_result result;
    EXPECT_TRUE(result.valid);
    EXPECT_FALSE(result.has_errors());
    EXPECT_EQ(result.error_count(), 0u);

    // Add error
    result.add_error(hl7_error::missing_required_field, "MSH.9", "Message type is required");
    EXPECT_FALSE(result.valid);
    EXPECT_TRUE(result.has_errors());
    EXPECT_EQ(result.error_count(), 1u);

    // Add warning
    result.add_warning(hl7_error::validation_failed, "PID.5", "Patient name is empty");
    EXPECT_EQ(result.warning_count(), 1u);
    EXPECT_EQ(result.error_count(), 1u);
}

// =============================================================================
// HL7 Message Tests
// =============================================================================

class HL7MessageTest : public pacs_bridge_test {};

TEST_F(HL7MessageTest, Subcomponent) {
    hl7_subcomponent sub("test value");
    EXPECT_EQ(sub.value(), "test value");
    EXPECT_FALSE(sub.empty());

    hl7_subcomponent empty_sub;
    EXPECT_TRUE(empty_sub.empty());

    sub.set_value("new value");
    EXPECT_EQ(sub.value(), "new value");

    // Comparison
    hl7_subcomponent sub2("new value");
    EXPECT_EQ(sub, sub2);
    EXPECT_EQ(sub, "new value");
}

TEST_F(HL7MessageTest, Component) {
    hl7_component comp("component value");
    EXPECT_EQ(comp.value(), "component value");
    EXPECT_GE(comp.subcomponent_count(), 1u);
    EXPECT_FALSE(comp.empty());

    // Access subcomponent (1-based indexing)
    const auto& sub = comp.subcomponent(1);
    EXPECT_EQ(sub.value(), "component value");

    // Mutable subcomponent access
    comp.subcomponent(2).set_value("sub2");
    EXPECT_GE(comp.subcomponent_count(), 2u);

    // Empty component
    hl7_component empty_comp;
    EXPECT_TRUE(empty_comp.empty());
}

TEST_F(HL7MessageTest, Field) {
    hl7_field field("field value");
    EXPECT_EQ(field.value(), "field value");
    EXPECT_FALSE(field.empty());

    // Access component (1-based indexing)
    const auto& comp = field.component(1);
    EXPECT_EQ(comp.value(), "field value");

    // Mutable component access
    field.component(2).set_value("comp2");
    EXPECT_GE(field.component_count(), 2u);

    // Repetitions
    EXPECT_GE(field.repetition_count(), 1u);
    field.add_repetition();
    EXPECT_GE(field.repetition_count(), 2u);

    // Empty field
    hl7_field empty_field;
    EXPECT_TRUE(empty_field.empty());
}

TEST_F(HL7MessageTest, Segment) {
    hl7_segment seg("PID");
    EXPECT_EQ(seg.segment_id(), "PID");
    EXPECT_EQ(seg.field_count(), 0u);
    EXPECT_FALSE(seg.is_msh());

    // Add fields (1-based indexing)
    seg.set_field(1, "1");
    seg.set_field(3, "12345");
    seg.set_field(5, "DOE^JOHN");

    EXPECT_GE(seg.field_count(), 5u);

    // Get field
    const auto& f3 = seg.field(3);
    EXPECT_EQ(f3.value(), "12345");

    // Get field value helper
    EXPECT_EQ(seg.field_value(3), "12345");
    EXPECT_EQ(seg.field_value(5), "DOE^JOHN");

    // Path-based access
    EXPECT_EQ(seg.get_value("3"), "12345");

    // MSH segment
    hl7_segment msh("MSH");
    EXPECT_TRUE(msh.is_msh());
}

TEST_F(HL7MessageTest, MessageCreation) {
    hl7_message msg;
    EXPECT_TRUE(msg.empty());
    EXPECT_EQ(msg.segment_count(), 0u);

    // Add MSH segment
    auto& msh = msg.add_segment("MSH");
    msh.set_field(1, "|");
    msh.set_field(2, "^~\\&");
    msh.set_field(3, "HIS");
    msh.set_field(4, "HOSPITAL");
    msh.set_field(9, "ADT^A01");
    msh.set_field(10, "MSG001");
    msh.set_field(11, "P");
    msh.set_field(12, "2.4");

    EXPECT_EQ(msg.segment_count(), 1u);
    EXPECT_TRUE(msg.has_segment("MSH"));
    EXPECT_FALSE(msg.empty());

    // Get segment
    auto* msh_ptr = msg.segment("MSH");
    EXPECT_NE(msh_ptr, nullptr);
}

TEST_F(HL7MessageTest, MessageParsing) {
    // Parse using hl7_message::parse directly
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    auto& msg = *result;

    // Verify segment count
    EXPECT_EQ(msg.segment_count(), 4u);
    EXPECT_TRUE(msg.has_segment("MSH"));
    EXPECT_TRUE(msg.has_segment("EVN"));
    EXPECT_TRUE(msg.has_segment("PID"));
    EXPECT_TRUE(msg.has_segment("PV1"));

    // Path-based access
    EXPECT_EQ(msg.get_value("MSH.3"), "HIS");
    EXPECT_EQ(msg.get_value("MSH.4"), "HOSPITAL");
    EXPECT_EQ(msg.get_value("PID.5.1"), "DOE");
    EXPECT_EQ(msg.get_value("PID.5.2"), "JOHN");
    EXPECT_EQ(msg.get_value("PID.8"), "M");

    // Non-existent path
    EXPECT_TRUE(msg.get_value("ZZZ.1").empty());
    EXPECT_TRUE(msg.get_value("PID.999").empty());
}

TEST_F(HL7MessageTest, MessageParsedHeader) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    auto header = result->header();
    EXPECT_EQ(header.sending_application, "HIS");
    EXPECT_EQ(header.sending_facility, "HOSPITAL");
    EXPECT_EQ(header.receiving_application, "PACS");
    EXPECT_EQ(header.receiving_facility, "RADIOLOGY");
    EXPECT_EQ(header.type_string, "ADT");
    EXPECT_EQ(header.trigger_event, "A01");
    EXPECT_EQ(header.message_control_id, "MSG001");
    EXPECT_EQ(header.processing_id, "P");
    EXPECT_EQ(header.version_id, "2.4");
}

TEST_F(HL7MessageTest, MessageSerialization) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    // Serialize back
    std::string serialized = result->serialize();
    EXPECT_FALSE(serialized.empty());
    EXPECT_THAT(serialized, StartsWith("MSH|"));
    EXPECT_THAT(serialized, HasSubstr("HIS"));
    EXPECT_THAT(serialized, HasSubstr("DOE^JOHN"));

    // Re-parse the serialized message
    auto reparsed = hl7_message::parse(serialized);
    ASSERT_TRUE(reparsed.has_value());
    EXPECT_EQ(reparsed->get_value("PID.5.1"), "DOE");
}

TEST_F(HL7MessageTest, MessageModification) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    auto& msg = *result;

    // Modify via set_value
    msg.set_value("PID.5.1", "SMITH");
    EXPECT_EQ(msg.get_value("PID.5.1"), "SMITH");

    // Add new segment
    auto& obx = msg.add_segment("OBX");
    obx.set_field(1, "1");
    obx.set_field(2, "TX");
    EXPECT_TRUE(msg.has_segment("OBX"));
    EXPECT_EQ(msg.segment_count(), 5u);
}

TEST_F(HL7MessageTest, MessageValidation) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    auto validation = result->validate();
    EXPECT_TRUE(validation.valid);
    EXPECT_FALSE(validation.has_errors());

    // Test is_valid helper
    EXPECT_TRUE(result->is_valid());
}

TEST_F(HL7MessageTest, MessageAckCreation) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    // Create ACK
    auto ack = result->create_ack(ack_code::AA, "Message accepted");
    EXPECT_TRUE(ack.has_segment("MSH"));
    EXPECT_TRUE(ack.has_segment("MSA"));

    auto header = ack.header();
    EXPECT_EQ(header.type_string, "ACK");

    // Sender/receiver should be swapped
    EXPECT_EQ(header.sending_application, "PACS");
    EXPECT_EQ(header.receiving_application, "HIS");

    // Check MSA segment
    EXPECT_EQ(ack.get_value("MSA.1"), "AA");
    EXPECT_EQ(ack.get_value("MSA.2"), "MSG001");
}

// =============================================================================
// HL7 Parser Tests
// =============================================================================

class HL7ParserTest : public pacs_bridge_test {};

TEST_F(HL7ParserTest, BasicParsing) {
    hl7_parser parser;

    auto result = parser.parse(hl7_samples::ADT_A01);
    ASSERT_RESULT_OK(result);
    EXPECT_EQ(result.value().segment_count(), 4u);

    auto result2 = parser.parse(hl7_samples::ORM_O01);
    ASSERT_RESULT_OK(result2);
    EXPECT_EQ(result2.value().segment_count(), 5u);
}

TEST_F(HL7ParserTest, ErrorHandling) {
    hl7_parser parser;

    // Empty message
    auto result = parser.parse("");
    ASSERT_RESULT_ERROR(result);
    EXPECT_EQ(result.error().code, to_error_code(hl7_error::empty_message));

    // Missing MSH
    auto result2 = parser.parse("PID|1||12345\r");
    ASSERT_RESULT_ERROR(result2);
    EXPECT_EQ(result2.error().code, to_error_code(hl7_error::missing_msh));

    // Invalid MSH
    auto result3 = parser.parse("MSH\r");
    ASSERT_RESULT_ERROR(result3);
}

TEST_F(HL7ParserTest, EncodingDetection) {
    hl7_parser parser;

    auto result = parser.parse(hl7_samples::ADT_A01);
    ASSERT_RESULT_OK(result);

    auto enc = result.value().encoding();
    EXPECT_EQ(enc.field_separator, '|');
    EXPECT_EQ(enc.component_separator, '^');
    EXPECT_EQ(enc.repetition_separator, '~');
    EXPECT_EQ(enc.escape_character, '\\');
    EXPECT_EQ(enc.subcomponent_separator, '&');
}

TEST_F(HL7ParserTest, WithOptions) {
    parser_options opts;
    opts.lenient_mode = false;
    opts.validate_structure = true;

    hl7_parser parser(opts);

    auto result = parser.parse(hl7_samples::ADT_A01);
    EXPECT_RESULT_OK(result);
}

TEST_F(HL7ParserTest, WithDetails) {
    hl7_parser parser;
    parse_details details;

    auto result = parser.parse(hl7_samples::ADT_A01, &details);
    ASSERT_RESULT_OK(result);
    EXPECT_EQ(details.segment_count, 4u);
    EXPECT_GT(details.original_size, 0u);
}

TEST_F(HL7ParserTest, ExtractEncoding) {
    auto enc_result = hl7_parser::extract_encoding(hl7_samples::ADT_A01);
    ASSERT_RESULT_OK(enc_result);
    EXPECT_EQ(enc_result.value().field_separator, '|');
    EXPECT_EQ(enc_result.value().component_separator, '^');
}

TEST_F(HL7ParserTest, ExtractHeader) {
    auto header_result = hl7_parser::extract_header(hl7_samples::ADT_A01);
    ASSERT_RESULT_OK(header_result);
    EXPECT_EQ(header_result.value().sending_application, "HIS");
    EXPECT_EQ(header_result.value().type_string, "ADT");
}

TEST_F(HL7ParserTest, LooksLikeHL7) {
    EXPECT_TRUE(hl7_parser::looks_like_hl7(hl7_samples::ADT_A01));
    EXPECT_TRUE(hl7_parser::looks_like_hl7(hl7_samples::ORM_O01));
    EXPECT_FALSE(hl7_parser::looks_like_hl7("Hello World"));
    EXPECT_FALSE(hl7_parser::looks_like_hl7(""));
}

TEST_F(HL7ParserTest, SegmentIteration) {
    hl7_parser parser;
    auto result = parser.parse(hl7_samples::ADT_A01);
    ASSERT_RESULT_OK(result);

    // Get all segments of a type
    auto pid_segments = result.value().segments("PID");
    EXPECT_EQ(pid_segments.size(), 1u);

    auto pv1_segments = result.value().segments("PV1");
    EXPECT_EQ(pv1_segments.size(), 1u);

    auto zxx_segments = result.value().segments("ZXX");
    EXPECT_TRUE(zxx_segments.empty());
}

TEST_F(HL7ParserTest, EscapeSequences) {
    hl7_encoding_characters enc;  // Default encoding

    // Test unescape: \F\ -> |
    std::string escaped_f = "test\\F\\value";
    std::string unescaped_f = hl7_parser::unescape(escaped_f, enc);
    EXPECT_EQ(unescaped_f, "test|value");

    // Test unescape: \S\ -> ^
    std::string escaped_s = "test\\S\\value";
    std::string unescaped_s = hl7_parser::unescape(escaped_s, enc);
    EXPECT_EQ(unescaped_s, "test^value");

    // Test unescape: \T\ -> &
    std::string escaped_t = "test\\T\\value";
    std::string unescaped_t = hl7_parser::unescape(escaped_t, enc);
    EXPECT_EQ(unescaped_t, "test&value");

    // Test unescape: \R\ -> ~
    std::string escaped_r = "test\\R\\value";
    std::string unescaped_r = hl7_parser::unescape(escaped_r, enc);
    EXPECT_EQ(unescaped_r, "test~value");

    // Test unescape: \E\ -> backslash
    std::string escaped_e = "test\\E\\value";
    std::string unescaped_e = hl7_parser::unescape(escaped_e, enc);
    EXPECT_EQ(unescaped_e, "test\\value");

    // Test unescape: \.br\ -> newline
    std::string escaped_br = "test\\.br\\value";
    std::string unescaped_br = hl7_parser::unescape(escaped_br, enc);
    EXPECT_EQ(unescaped_br, "test\nvalue");

    // Test escape: pipe character to escaped form
    std::string raw_pipe = "test|value";
    std::string esc_pipe = hl7_parser::escape(raw_pipe, enc);
    EXPECT_EQ(esc_pipe, "test\\F\\value");

    // Test escape: caret to escaped form
    std::string raw_caret = "test^value";
    std::string esc_caret = hl7_parser::escape(raw_caret, enc);
    EXPECT_EQ(esc_caret, "test\\S\\value");

    // Test escape roundtrip
    std::string original = "test|with^special&chars~and\\backslash";
    std::string escaped = hl7_parser::escape(original, enc);
    std::string roundtrip = hl7_parser::unescape(escaped, enc);
    EXPECT_EQ(roundtrip, original);
}

TEST_F(HL7ParserTest, ZSegment) {
    hl7_parser parser;
    auto result = parser.parse(hl7_samples::MSG_WITH_ZDS);
    ASSERT_RESULT_OK(result);

    // Check ZDS segment exists
    EXPECT_TRUE(result.value().has_segment("ZDS"));

    // Get ZDS segment
    const auto* zds = result.value().segment("ZDS");
    ASSERT_NE(zds, nullptr);

    // Check ZDS field values
    EXPECT_EQ(zds->field_value(1), "1.2.840.10008.5.1.4.1.1.2.1.12345");
    EXPECT_EQ(zds->field_value(3), "Custom Z-segment data");
}

TEST_F(HL7ParserTest, NonStandardDelimiters) {
    hl7_parser parser;
    auto result = parser.parse(hl7_samples::CUSTOM_DELIM_MSG);
    ASSERT_RESULT_OK(result);

    auto enc = result.value().encoding();
    EXPECT_EQ(enc.field_separator, '#');
    EXPECT_EQ(enc.component_separator, '*');

    // Verify field extraction works with custom delimiters
    EXPECT_EQ(result.value().get_value("MSH.3"), "SENDER");
}

TEST_F(HL7ParserTest, Performance) {
    hl7_parser parser;
    parse_details details;

    // Parse message and capture timing
    auto result = parser.parse(hl7_samples::ADT_A01, &details);
    ASSERT_RESULT_OK(result);

    // Verify parse time < 10ms (with margin for first parse)
    EXPECT_LT(details.parse_time_us, 10000);

    // Run multiple parses to get better average
    const int iterations = 100;
    int64_t avg_time = benchmark(iterations, [&parser]() {
        auto r = parser.parse(hl7_samples::ADT_A01);
        EXPECT_RESULT_OK(r);
    });

    // Average should be < 1ms (1000 microseconds)
    EXPECT_LT(avg_time, 1000);
}

// =============================================================================
// HL7 Builder Tests
// =============================================================================

class HL7BuilderTest : public pacs_bridge_test {};

TEST_F(HL7BuilderTest, BasicBuilder) {
    auto result = hl7_builder::create()
                      .sending_app("TEST_APP")
                      .sending_facility("TEST_FAC")
                      .receiving_app("DEST_APP")
                      .receiving_facility("DEST_FAC")
                      .message_type("ADT", "A01")
                      .control_id("MSG12345")
                      .processing_id("P")
                      .version("2.4")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_TRUE(result.value().has_segment("MSH"));

    auto header = result.value().header();
    EXPECT_EQ(header.sending_application, "TEST_APP");
    EXPECT_EQ(header.receiving_application, "DEST_APP");
    EXPECT_EQ(header.type_string, "ADT");
    EXPECT_EQ(header.trigger_event, "A01");
    EXPECT_EQ(header.message_control_id, "MSG12345");
}

TEST_F(HL7BuilderTest, BuilderWithPatient) {
    auto result = hl7_builder::create()
                      .sending_app("APP")
                      .sending_facility("FAC")
                      .receiving_app("DEST")
                      .receiving_facility("DFAC")
                      .message_type("ADT", "A01")
                      .control_id("MSG1")
                      .processing_id("P")
                      .version("2.4")
                      .patient_id("12345", "HOSPITAL", "MR")
                      .patient_name("DOE", "JOHN", "M")
                      .patient_sex("M")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_TRUE(result.value().has_segment("MSH"));
    EXPECT_TRUE(result.value().has_segment("PID"));
}

TEST_F(HL7BuilderTest, CreateAck) {
    // First create a message to acknowledge
    auto original_result = hl7_builder::create()
                               .sending_app("HIS")
                               .sending_facility("HOSPITAL")
                               .receiving_app("PACS")
                               .receiving_facility("RADIOLOGY")
                               .message_type("ORM", "O01")
                               .control_id("ORM001")
                               .processing_id("P")
                               .version("2.4")
                               .build();

    ASSERT_RESULT_OK(original_result);

    // Build ACK
    auto ack = hl7_builder::create_ack(original_result.value(), ack_code::AA, "Message accepted");

    EXPECT_TRUE(ack.has_segment("MSH"));
    EXPECT_TRUE(ack.has_segment("MSA"));

    auto header = ack.header();
    EXPECT_EQ(header.type_string, "ACK");
    EXPECT_EQ(header.sending_application, "PACS");
    EXPECT_EQ(header.receiving_application, "HIS");

    EXPECT_EQ(ack.get_value("MSA.1"), "AA");
    EXPECT_EQ(ack.get_value("MSA.2"), "ORM001");
}

TEST_F(HL7BuilderTest, SetField) {
    auto result = hl7_builder::create()
                      .sending_app("APP")
                      .sending_facility("FAC")
                      .receiving_app("DEST")
                      .receiving_facility("DFAC")
                      .message_type("ADT", "A01")
                      .control_id("MSG1")
                      .processing_id("P")
                      .version("2.4")
                      .set_field("PID.3", "67890")
                      .set_field("PID.5.1", "SMITH")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_EQ(result.value().get_value("PID.3"), "67890");
    EXPECT_EQ(result.value().get_value("PID.5.1"), "SMITH");
}

TEST_F(HL7BuilderTest, ADTBuilder) {
    auto builder = adt_builder::admit();
    auto result = builder
                      .sending_app("HIS")
                      .sending_facility("HOSPITAL")
                      .receiving_app("PACS")
                      .receiving_facility("RADIOLOGY")
                      .control_id("ADT001")
                      .patient_id("67890", "HOSPITAL", "MR")
                      .patient_name("SMITH", "JANE")
                      .patient_sex("F")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_TRUE(result.value().has_segment("MSH"));

    auto header = result.value().header();
    EXPECT_EQ(header.type_string, "ADT");
    EXPECT_EQ(header.trigger_event, "A01");
}

TEST_F(HL7BuilderTest, ORMBuilder) {
    auto builder = orm_builder::new_order();
    auto result = builder
                      .sending_app("HIS")
                      .sending_facility("HOSPITAL")
                      .receiving_app("PACS")
                      .receiving_facility("RADIOLOGY")
                      .control_id("ORM001")
                      .patient_id("12345", "HOSPITAL", "MR")
                      .patient_name("DOE", "JOHN")
                      .order_control("NW")
                      .placer_order_number("ORD001")
                      .procedure_code("71020", "CHEST XRAY", "CPT")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_TRUE(result.value().has_segment("MSH"));

    auto header = result.value().header();
    EXPECT_EQ(header.type_string, "ORM");
    EXPECT_EQ(header.trigger_event, "O01");
}

TEST_F(HL7BuilderTest, ORUBuilder) {
    auto builder = oru_builder::result();
    auto result = builder
                      .sending_app("PACS")
                      .sending_facility("RADIOLOGY")
                      .receiving_app("HIS")
                      .receiving_facility("HOSPITAL")
                      .control_id("ORU001")
                      .patient_id("12345", "HOSPITAL", "MR")
                      .patient_name("DOE", "JOHN")
                      .result_status("F")
                      .build();

    ASSERT_RESULT_OK(result);
    EXPECT_TRUE(result.value().has_segment("MSH"));

    auto header = result.value().header();
    EXPECT_EQ(header.type_string, "ORU");
    EXPECT_EQ(header.trigger_event, "R01");
}

TEST_F(HL7BuilderTest, MessageIdGenerator) {
    auto id1 = message_id_generator::generate();
    EXPECT_FALSE(id1.empty());

    auto id2 = message_id_generator::generate();
    EXPECT_FALSE(id2.empty());

    auto uuid = message_id_generator::generate_uuid();
    EXPECT_FALSE(uuid.empty());
    EXPECT_GE(uuid.length(), 32u);

    auto prefixed = message_id_generator::generate_with_prefix("TEST");
    EXPECT_THAT(prefixed, StartsWith("TEST"));
}

// =============================================================================
// HL7 Validator Tests
// =============================================================================

class HL7ValidatorTest : public pacs_bridge_test {};

TEST_F(HL7ValidatorTest, ValidateADT_A01) {
    auto result = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate(*result);
    EXPECT_TRUE(validation.valid);
    EXPECT_EQ(validation.type, message_type::ADT);
    EXPECT_EQ(validation.trigger_event, "A01");
    EXPECT_EQ(validation.error_count(), 0u);
}

TEST_F(HL7ValidatorTest, ValidateADT_A08) {
    auto result = hl7_message::parse(hl7_samples::ADT_A08);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate(*result);
    EXPECT_TRUE(validation.valid);
    EXPECT_EQ(validation.type, message_type::ADT);
    EXPECT_EQ(validation.trigger_event, "A08");
}

TEST_F(HL7ValidatorTest, ValidateORM_O01) {
    auto result = hl7_message::parse(hl7_samples::ORM_O01);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate(*result);
    EXPECT_TRUE(validation.valid);
    EXPECT_EQ(validation.type, message_type::ORM);
    EXPECT_EQ(validation.trigger_event, "O01");
}

TEST_F(HL7ValidatorTest, ValidateORU_R01) {
    auto result = hl7_message::parse(hl7_samples::ORU_R01);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate(*result);
    // Note: Sample ORU_R01 might not have OBR-25
    EXPECT_EQ(validation.type, message_type::ORU);
    EXPECT_EQ(validation.trigger_event, "R01");
}

TEST_F(HL7ValidatorTest, ValidateACK) {
    auto result = hl7_message::parse(hl7_samples::ACK_AA);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate(*result);
    EXPECT_TRUE(validation.valid);
    EXPECT_EQ(validation.type, message_type::ACK);
}

TEST_F(HL7ValidatorTest, MissingRequiredSegment_EVN) {
    // ADT without EVN segment
    const char* adt_no_evn =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115103000||ADT^A01|MSG001|P|2.4\r"
        "PID|1||12345^^^HOSPITAL^MR||DOE^JOHN\r";

    auto result = hl7_message::parse(adt_no_evn);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_adt(*result);
    EXPECT_FALSE(validation.valid);
    EXPECT_GT(validation.error_count(), 0u);

    // Check for EVN segment error
    bool found_evn_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("EVN") != std::string::npos &&
            issue.severity == validation_severity::error) {
            found_evn_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_evn_error);
}

TEST_F(HL7ValidatorTest, MissingRequiredField_PatientID) {
    // ADT without PID-3 (Patient ID)
    const char* adt_no_pid3 =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115103000||ADT^A01|MSG001|P|2.4\r"
        "EVN|A01|20240115103000\r"
        "PID|1||||DOE^JOHN\r";

    auto result = hl7_message::parse(adt_no_pid3);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_adt(*result);
    EXPECT_FALSE(validation.valid);

    // Check for PID.3 error
    bool found_pid3_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("PID.3") != std::string::npos) {
            found_pid3_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_pid3_error);
}

TEST_F(HL7ValidatorTest, MissingRequiredField_PatientName) {
    // ADT without PID-5 (Patient Name)
    const char* adt_no_name =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115103000||ADT^A01|MSG001|P|2.4\r"
        "EVN|A01|20240115103000\r"
        "PID|1||12345^^^HOSPITAL^MR\r";

    auto result = hl7_message::parse(adt_no_name);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_adt(*result);
    EXPECT_FALSE(validation.valid);

    // Check for PID.5 error
    bool found_pid5_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("PID.5") != std::string::npos) {
            found_pid5_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_pid5_error);
}

TEST_F(HL7ValidatorTest, ORM_MissingORC) {
    // ORM without ORC segment
    const char* orm_no_orc =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115110000||ORM^O01|MSG003|P|2.4\r"
        "PID|1||12345^^^HOSPITAL^MR||DOE^JOHN\r"
        "OBR|1|ORD001^HIS|ACC001^PACS|71020^CHEST XRAY^CPT\r";

    auto result = hl7_message::parse(orm_no_orc);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_orm(*result);
    EXPECT_FALSE(validation.valid);

    // Check for ORC segment error
    bool found_orc_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("ORC") != std::string::npos &&
            issue.type == validation_issue_type::missing_segment) {
            found_orc_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_orc_error);
}

TEST_F(HL7ValidatorTest, ORM_MissingOrderControl) {
    // ORM with empty ORC-1
    const char* orm_no_orc1 =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115110000||ORM^O01|MSG003|P|2.4\r"
        "PID|1||12345^^^HOSPITAL^MR||DOE^JOHN\r"
        "ORC||ORD001^HIS|ACC001^PACS\r"
        "OBR|1|ORD001^HIS|ACC001^PACS|71020^CHEST XRAY^CPT\r";

    auto result = hl7_message::parse(orm_no_orc1);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_orm(*result);
    EXPECT_FALSE(validation.valid);

    // Check for ORC.1 error
    bool found_orc1_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("ORC.1") != std::string::npos) {
            found_orc1_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_orc1_error);
}

TEST_F(HL7ValidatorTest, ACK_InvalidAckCode) {
    // ACK with invalid ack code
    const char* ack_invalid =
        "MSH|^~\\&|PACS|RADIOLOGY|HIS|HOSPITAL|20240115103001||ACK|ACK001|P|2.4\r"
        "MSA|XX|MSG001|Invalid code\r";

    auto result = hl7_message::parse(ack_invalid);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_ack(*result);
    EXPECT_FALSE(validation.valid);

    // Check for MSA.1 invalid value error
    bool found_msa1_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("MSA.1") != std::string::npos &&
            issue.type == validation_issue_type::invalid_field_value) {
            found_msa1_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_msa1_error);
}

TEST_F(HL7ValidatorTest, ACK_MissingMSA) {
    // ACK without MSA segment
    const char* ack_no_msa =
        "MSH|^~\\&|PACS|RADIOLOGY|HIS|HOSPITAL|20240115103001||ACK|ACK001|P|2.4\r";

    auto result = hl7_message::parse(ack_no_msa);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_ack(*result);
    EXPECT_FALSE(validation.valid);

    // Check for MSA segment error
    bool found_msa_error = false;
    for (const auto& issue : validation.issues) {
        if (issue.location.find("MSA") != std::string::npos &&
            issue.type == validation_issue_type::missing_segment) {
            found_msa_error = true;
            break;
        }
    }
    EXPECT_TRUE(found_msa_error);
}

TEST_F(HL7ValidatorTest, MissingMSH) {
    // Message without MSH - should fail at parse level
    const char* no_msh =
        "PID|1||12345^^^HOSPITAL^MR||DOE^JOHN\r";

    auto result = hl7_message::parse(no_msh);
    EXPECT_FALSE(result.has_value());
}

TEST_F(HL7ValidatorTest, ValidationSummary) {
    // ADT without EVN and PID-5
    const char* incomplete_adt =
        "MSH|^~\\&|HIS|HOSPITAL|PACS|RADIOLOGY|20240115103000||ADT^A01|MSG001|P|2.4\r"
        "PID|1||12345^^^HOSPITAL^MR\r";

    auto result = hl7_message::parse(incomplete_adt);
    ASSERT_TRUE(result.has_value());

    auto validation = hl7_validator::validate_adt(*result);
    EXPECT_FALSE(validation.valid);

    std::string summary = validation.summary();
    EXPECT_THAT(summary, HasSubstr("error"));
    EXPECT_THAT(summary, HasSubstr("EVN"));
}

TEST_F(HL7ValidatorTest, AutoDetectMessageType) {
    // Test auto-detection for different message types
    auto adt = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(adt.has_value());
    EXPECT_EQ(hl7_validator::validate(*adt).type, message_type::ADT);

    auto orm = hl7_message::parse(hl7_samples::ORM_O01);
    ASSERT_TRUE(orm.has_value());
    EXPECT_EQ(hl7_validator::validate(*orm).type, message_type::ORM);

    auto ack = hl7_message::parse(hl7_samples::ACK_AA);
    ASSERT_TRUE(ack.has_value());
    EXPECT_EQ(hl7_validator::validate(*ack).type, message_type::ACK);
}

TEST_F(HL7ValidatorTest, CheckSegmentHelper) {
    auto msg = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(msg.has_value());

    validator_result result;
    result.type = message_type::ADT;

    // Existing segment - should pass
    EXPECT_TRUE(hl7_validator::check_segment(*msg, "PID", result, true));
    EXPECT_TRUE(result.valid);

    // Non-existing required segment - should fail
    EXPECT_FALSE(hl7_validator::check_segment(*msg, "ZZZ", result, true));
    EXPECT_FALSE(result.valid);
}

TEST_F(HL7ValidatorTest, CheckFieldHelper) {
    auto msg = hl7_message::parse(hl7_samples::ADT_A01);
    ASSERT_TRUE(msg.has_value());

    validator_result result;
    result.type = message_type::ADT;
    result.valid = true;

    // Existing field - should pass
    EXPECT_TRUE(hl7_validator::check_field(*msg, "PID.3", result, true));
    EXPECT_TRUE(result.valid);

    // Non-existing required field - should fail
    result.valid = true;
    result.issues.clear();
    EXPECT_FALSE(hl7_validator::check_field(*msg, "PID.99", result, true));
    EXPECT_FALSE(result.valid);
}

TEST(HL7ParserRegressionTest, ExtractHeaderAndMoveParsing) {
    hl7_parser parser;
    const std::string_view raw =
        "MSH|^~\\&|SEND_APP|SEND_FAC|RECV_APP|RECV_FAC|20260101120000||ADT^A04^ADT_A01|CTL9876|P|2.5.1\r"
        "PID|1||PAT999^^^FAC^MR||DOE^JANE\r";

    auto header_res = parser.extract_header(raw);
    ASSERT_TRUE(header_res.is_ok());
    EXPECT_EQ(header_res.value().sending_application, "SEND_APP");
    EXPECT_EQ(header_res.value().sending_facility, "SEND_FAC");
    EXPECT_EQ(header_res.value().receiving_application, "RECV_APP");
    EXPECT_EQ(header_res.value().receiving_facility, "RECV_FAC");
    EXPECT_EQ(header_res.value().type_string, "ADT");
    EXPECT_EQ(header_res.value().trigger_event, "A04");
    EXPECT_EQ(header_res.value().message_control_id, "CTL9876");
    EXPECT_EQ(header_res.value().version_id, "2.5.1");

    auto parsed_res = parser.parse(raw);
    ASSERT_TRUE(parsed_res.is_ok());
    EXPECT_EQ(parsed_res.value().control_id(), "CTL9876");
    EXPECT_EQ(parsed_res.value().get_value("PID.5.1"), "DOE");
    EXPECT_EQ(parsed_res.value().get_value("PID.5.2"), "JANE");

    auto seg_res = hl7_parser::parse_segment(
        "OBX|1|NM|8302-2^Body height||175|cm", hl7_encoding_characters{});
    ASSERT_TRUE(seg_res.is_ok());
    EXPECT_EQ(seg_res.value().segment_id(), "OBX");
    EXPECT_EQ(seg_res.value().field_value(5), "175");
}

// =============================================================================
// DoS Limit Regression Tests (Issue #430)
// =============================================================================

size_t get_process_rss_bytes() {
#if defined(__APPLE__)
    struct mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS) {
        return 0;
    }
    return info.resident_size;
#elif defined(__linux__)
    std::ifstream statm("/proc/self/statm");
    if (!statm.is_open()) {
        return 0;
    }
    size_t total_pages = 0;
    size_t resident_pages = 0;
    statm >> total_pages >> resident_pages;
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        return 0;
    }
    return resident_pages * static_cast<size_t>(page_size);
#else
    return 0;
#endif
}

std::string make_msh_prefix() {
    return "MSH|^~\\&|HIS|HOSPITAL|PACS|RAD|20260101120000||ADT^A01|MSG001|P|2.4\r";
}

class HL7ParserDoSLimitsTest : public pacs_bridge_test {};

TEST_F(HL7ParserDoSLimitsTest, RejectsTenMegabyteSeparatorBombsWithBoundedMemory) {
    hl7_parser parser;
    constexpr size_t kTargetSize = 9 * 1024 * 1024;  // < 10 MiB total message limit
    const std::string msh = make_msh_prefix();
    constexpr size_t kMaxRssDelta = 16ULL * 1024ULL * 1024ULL;
    constexpr auto kMaxElapsed = std::chrono::milliseconds{500};

    // 1. Single-segment separator bombs for '|', '^', '~', '&'
    for (char sep : {'|', '^', '~', '&'}) {
        std::string payload = msh + "PID|";
        payload.append(kTargetSize, sep);
        payload.push_back('\r');

        const size_t rss_before = get_process_rss_bytes();
        const auto t0 = std::chrono::steady_clock::now();
        auto res = parser.parse(payload);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0);
        const size_t rss_after = get_process_rss_bytes();

        ASSERT_TRUE(res.is_err()) << "Expected rejection for 9MB '" << sep << "' bomb";
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::segment_too_long));
        EXPECT_LT(elapsed.count(), kMaxElapsed.count());
        if (rss_before > 0 && rss_after > 0) {
            EXPECT_LE(rss_after, rss_before + kMaxRssDelta);
        }
    }

    // 2. Bare '\r' and '\n' separator bombs (~10 MB)
    for (char term : {'\r', '\n'}) {
        std::string bare_bomb = msh;
        bare_bomb.append(kTargetSize, term);

        const size_t rss_before = get_process_rss_bytes();
        const auto t0 = std::chrono::steady_clock::now();
        auto res = parser.parse(bare_bomb);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0);
        const size_t rss_after = get_process_rss_bytes();

        ASSERT_TRUE(res.is_err()) << "Expected rejection for bare '" << int(term) << "' bomb";
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::message_too_large));
        EXPECT_LT(elapsed.count(), kMaxElapsed.count());
        if (rss_before > 0 && rss_after > 0) {
            EXPECT_LE(rss_after, rss_before + kMaxRssDelta);
        }

        // Populated segments exceeding max_segments (~100k segments)
        std::string multi_seg_bomb = msh;
        multi_seg_bomb.reserve(kTargetSize);
        std::string unit = std::string("OBX|1") + term;
        while (multi_seg_bomb.size() + unit.size() <= kTargetSize) {
            multi_seg_bomb += unit;
        }

        const size_t rss_before_multi = get_process_rss_bytes();
        const auto t0_multi = std::chrono::steady_clock::now();
        auto res_multi = parser.parse(multi_seg_bomb);
        const auto elapsed_multi =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0_multi);
        const size_t rss_after_multi = get_process_rss_bytes();

        ASSERT_TRUE(res_multi.is_err());
        EXPECT_EQ(res_multi.error().code, to_error_code(hl7_error::message_too_large));
        EXPECT_LT(elapsed_multi.count(), kMaxElapsed.count());
        if (rss_before_multi > 0 && rss_after_multi > 0) {
            EXPECT_LE(rss_after_multi, rss_before_multi + kMaxRssDelta);
        }
    }

    // 3. Trailing space flood must not bypass segment length guard during stripping
    {
        std::string space_bomb = msh;
        space_bomb.append(200000, ' ');
        auto res = parser.parse(space_bomb);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::segment_too_long));
    }
}

TEST_F(HL7ParserDoSLimitsTest, EnforcesAllStructuralCountLimitsWithinSegment) {
    hl7_parser parser;
    const std::string msh = make_msh_prefix();

    // Fields per segment: 512 total (MSH has MSH-1..MSH-512, PID has 512 fields after "PID|")
    {
        std::string ok_pid = msh + "PID" + std::string(HL7_MAX_FIELDS_PER_SEGMENT, '|') + "\r";
        EXPECT_TRUE(parser.parse(ok_pid).is_ok());

        std::string bad_pid = msh + "PID" + std::string(HL7_MAX_FIELDS_PER_SEGMENT + 1, '|') + "\r";
        auto res = parser.parse(bad_pid);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::validation_failed));
    }

    // Repetitions per field: 256 passes, 257 fails
    {
        std::string ok_rep = msh + "PID|1||" + std::string(HL7_MAX_REPETITIONS_PER_FIELD - 1, '~') + "\r";
        EXPECT_TRUE(parser.parse(ok_rep).is_ok());

        std::string bad_rep = msh + "PID|1||" + std::string(HL7_MAX_REPETITIONS_PER_FIELD, '~') + "\r";
        auto res = parser.parse(bad_rep);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::validation_failed));
    }

    // Components per field repetition: 256 passes, 257 fails
    {
        std::string ok_comp = msh + "PID|1||" + std::string(HL7_MAX_COMPONENTS_PER_FIELD - 1, '^') + "\r";
        EXPECT_TRUE(parser.parse(ok_comp).is_ok());

        std::string bad_comp = msh + "PID|1||" + std::string(HL7_MAX_COMPONENTS_PER_FIELD, '^') + "\r";
        auto res = parser.parse(bad_comp);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::validation_failed));
    }

    // Subcomponents per component: 64 passes, 65 fails
    {
        std::string ok_sub = msh + "PID|1||" + std::string(HL7_MAX_SUBCOMPONENTS_PER_COMPONENT - 1, '&') + "\r";
        EXPECT_TRUE(parser.parse(ok_sub).is_ok());

        std::string bad_sub = msh + "PID|1||" + std::string(HL7_MAX_SUBCOMPONENTS_PER_COMPONENT, '&') + "\r";
        auto res = parser.parse(bad_sub);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::validation_failed));
    }

    // Segments per message: custom low limit test and default 10000 boundary
    {
        parser_options custom_opts;
        custom_opts.max_segments = 5;
        hl7_parser small_parser(custom_opts);

        std::string five_segs = msh;
        for (int i = 0; i < 4; ++i) {
            five_segs += "OBX|1|TX|ID||OK\r";
        }
        EXPECT_TRUE(small_parser.parse(five_segs).is_ok());

        std::string six_segs = five_segs + "OBX|2|TX|ID||EXTRA\r";
        auto res = small_parser.parse(six_segs);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::message_too_large));
    }
}

TEST_F(HL7ParserDoSLimitsTest, RejectsSingleSegmentExceeding64KiB) {
    hl7_parser parser;
    const std::string msh = make_msh_prefix();
    const std::string seg_prefix = "OBX|1|ED|DOC||";
    const size_t value_len = HL7_MAX_SEGMENT_LENGTH + 1 - seg_prefix.size();
    const std::string long_obx = seg_prefix + std::string(value_len, 'A');
    const std::string full_msg = msh + long_obx + "\r";

    auto parser_res = parser.parse(full_msg);
    ASSERT_TRUE(parser_res.is_err());
    EXPECT_EQ(parser_res.error().code, to_error_code(hl7_error::segment_too_long));

    auto msg_res = hl7_message::parse(full_msg);
    ASSERT_FALSE(msg_res.has_value());
    EXPECT_EQ(msg_res.error(), hl7_error::segment_too_long);

    auto seg_res = hl7_segment::parse(long_obx, hl7_encoding_characters{});
    ASSERT_FALSE(seg_res.has_value());
    EXPECT_EQ(seg_res.error(), hl7_error::segment_too_long);

    auto static_seg_res = hl7_parser::parse_segment(long_obx, hl7_encoding_characters{});
    ASSERT_TRUE(static_seg_res.is_err());
    EXPECT_EQ(static_seg_res.error().code, to_error_code(hl7_error::segment_too_long));

    auto split_res = hl7_parser::split_segments(full_msg, hl7_parse_limits{});
    ASSERT_TRUE(split_res.is_err());
    EXPECT_EQ(split_res.error().code, to_error_code(hl7_error::segment_too_long));

    // MSH > 64 KiB rejected by extract_header
    std::string oversized_msh = "MSH|^~\\&|HIS|HOSP|PACS|RAD|20260101||ADT^A01|1|P|2.4|" +
                                std::string(HL7_MAX_SEGMENT_LENGTH, 'X') + "\r";
    auto hdr_res = hl7_parser::extract_header(oversized_msh);
    ASSERT_TRUE(hdr_res.is_err());
    EXPECT_EQ(hdr_res.error().code, to_error_code(hl7_error::segment_too_long));
}

TEST_F(HL7ParserDoSLimitsTest, AcceptsLargeValidObxBase64Payload) {
    const std::string msh = make_msh_prefix();

    // Base64 payload fitting within default 64 KiB segment limit
    const std::string b64_60k(60 * 1024, 'Q');
    const std::string valid_msg = msh + "OBX|1|ED|PDF||^Application^PDF^Base64^" + b64_60k + "||||||F\r";

    hl7_parser default_parser;
    auto parsed = default_parser.parse(valid_msg);
    ASSERT_TRUE(parsed.is_ok());
    EXPECT_EQ(parsed.value().segment("OBX")->field(5).component(5).value(), b64_60k);

    auto direct_parsed = hl7_message::parse(valid_msg);
    ASSERT_TRUE(direct_parsed.has_value());

    // 128 KiB OBX base64 payload: rejected by default, accepted with opt-in option
    const std::string b64_128k(128 * 1024, 'Q');
    const std::string large_msg = msh + "OBX|1|ED|PDF||^Application^PDF^Base64^" + b64_128k + "||||||F\r";

    auto default_rejected = default_parser.parse(large_msg);
    ASSERT_TRUE(default_rejected.is_err());
    EXPECT_EQ(default_rejected.error().code, to_error_code(hl7_error::segment_too_long));

    parser_options large_opts;
    large_opts.max_segment_length = 256 * 1024;
    hl7_parser opt_in_parser(large_opts);
    auto opt_in_parsed = opt_in_parser.parse(large_msg);
    ASSERT_TRUE(opt_in_parsed.is_ok());
    EXPECT_EQ(opt_in_parsed.value().segment("OBX")->field(5).component(5).value(), b64_128k);
}

TEST_F(HL7ParserDoSLimitsTest, DirectLowLevelParseApisEnforceLimits) {
    const std::string msh = make_msh_prefix();

    // hl7_message::parse direct call (protects outbound_router and direct callers)
    for (char sep : {'|', '^', '~', '&'}) {
        std::string seg_bomb = msh + "OBX|" + std::string(600, sep) + "\r";
        auto res = hl7_message::parse(seg_bomb);
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), hl7_error::validation_failed);
    }

    // Bounded component and field overloads
    hl7_encoding_characters enc;
    hl7_parse_limits limits;
    limits.max_subcomponents_per_component = 8;
    limits.max_components_per_field = 8;
    limits.max_repetitions_per_field = 4;

    auto comp_res = hl7_component::parse("a&b&c&d&e&f&g&h&i", enc, limits);
    ASSERT_FALSE(comp_res.has_value());
    EXPECT_EQ(comp_res.error(), hl7_error::validation_failed);

    auto field_comp_res = hl7_field::parse("1^2^3^4^5^6^7^8^9", enc, limits);
    ASSERT_FALSE(field_comp_res.has_value());
    EXPECT_EQ(field_comp_res.error(), hl7_error::validation_failed);

    auto field_rep_res = hl7_field::parse("1~2~3~4~5", enc, limits);
    ASSERT_FALSE(field_rep_res.has_value());
    EXPECT_EQ(field_rep_res.error(), hl7_error::validation_failed);
}

TEST_F(HL7ParserDoSLimitsTest, StreamingParserRejectsFloodsAndRespectsLimits) {
    const std::string msh = make_msh_prefix();

    // 1. Unterminated > 64 KiB segment flood in single chunk
    {
        hl7_streaming_parser sp;
        ASSERT_TRUE(sp.feed(msh).is_ok());

        std::string chunk(HL7_MAX_SEGMENT_LENGTH + 100, 'A');
        auto res = sp.feed(chunk);
        ASSERT_TRUE(res.is_err());
        EXPECT_EQ(res.error().code, to_error_code(hl7_error::segment_too_long));
    }

    // 2. Unterminated > 64 KiB segment flood in small 1 KiB chunks
    {
        hl7_streaming_parser sp;
        ASSERT_TRUE(sp.feed(msh).is_ok());

        const std::string kChunk(1024, 'B');
        bool got_segment_too_long = false;
        const size_t rss_before = get_process_rss_bytes();
        for (int i = 0; i < 128; ++i) {
            auto res = sp.feed(kChunk);
            if (res.is_err()) {
                EXPECT_EQ(res.error().code, to_error_code(hl7_error::segment_too_long));
                got_segment_too_long = true;
                break;
            }
        }
        const size_t rss_after = get_process_rss_bytes();
        EXPECT_TRUE(got_segment_too_long);
        if (rss_before > 0 && rss_after > 0) {
            EXPECT_LE(rss_after, rss_before + 16ULL * 1024ULL * 1024ULL);
        }
    }

    // 3. Segment count flood even when lenient_mode is enabled
    {
        parser_options opts;
        opts.lenient_mode = true;
        opts.max_segments = 10;
        hl7_streaming_parser sp(opts);
        ASSERT_TRUE(sp.feed(msh).is_ok());

        bool got_too_large = false;
        for (int i = 0; i < 20; ++i) {
            auto res = sp.feed("OBX|1|TX|ID||OK\r");
            if (res.is_err()) {
                EXPECT_EQ(res.error().code, to_error_code(hl7_error::message_too_large));
                got_too_large = true;
                break;
            }
        }
        EXPECT_TRUE(got_too_large);
    }

    // 4. Total message size flood across chunks
    {
        parser_options opts;
        opts.max_message_size = 2048;
        hl7_streaming_parser sp(opts);
        ASSERT_TRUE(sp.feed(msh).is_ok());

        const std::string seg = "OBX|1|TX|ID||" + std::string(400, 'X') + "\r";
        bool got_too_large = false;
        for (int i = 0; i < 10; ++i) {
            auto res = sp.feed(seg);
            if (res.is_err()) {
                EXPECT_EQ(res.error().code, to_error_code(hl7_error::message_too_large));
                got_too_large = true;
                break;
            }
        }
        EXPECT_TRUE(got_too_large);
    }

    // 5. finish() enforces field count limits on unterminated trailing segment
    {
        parser_options opts;
        opts.lenient_mode = true;
        opts.max_fields_per_segment = 16;
        hl7_streaming_parser sp(opts);
        ASSERT_TRUE(sp.feed(msh).is_ok());
        ASSERT_TRUE(sp.feed("PID" + std::string(32, '|')).is_ok());

        auto fin_res = sp.finish();
        ASSERT_TRUE(fin_res.is_err());
        EXPECT_EQ(fin_res.error().code, to_error_code(hl7_error::validation_failed));
    }

    // 6. Split CRLF across chunk boundary counts as one segment boundary
    {
        parser_options opts;
        opts.max_segments = 2;
        hl7_streaming_parser sp(opts);
        std::string msh_cr = msh;  // ends with '\r'
        ASSERT_TRUE(sp.feed(msh_cr).is_ok());
        ASSERT_TRUE(sp.feed("\nPID|1||12345\r").is_ok());
        auto fin_res = sp.finish();
        ASSERT_TRUE(fin_res.is_ok());
        ASSERT_TRUE(fin_res.value().has_value());
        EXPECT_EQ(fin_res.value()->segment_count(), 2u);
    }
}

}  // namespace
}  // namespace pacs::bridge::hl7
