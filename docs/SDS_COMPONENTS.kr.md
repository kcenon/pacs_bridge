---
doc_id: "PBR-GUID-036"
doc_title: "SDS - 컴포넌트 설계"
doc_version: "1.0.0"
doc_date: "2026-12-21"
doc_status: "Released"
project: "pacs_bridge"
category: "GUID"
---

# SDS - 컴포넌트 설계

> **버전:** 0.2.0.0
> **상위 문서:** [SDS.kr.md](SDS.kr.md)
> **최종 수정일:** 2026-02-08

---

## 목차

- [1. HL7 게이트웨이 모듈](#1-hl7-게이트웨이-모듈)
- [2. MLLP 전송 모듈](#2-mllp-전송-모듈)
- [3. FHIR 게이트웨이 모듈](#3-fhir-게이트웨이-모듈)
- [4. 변환 계층 모듈](#4-변환-계층-모듈)
- [5. 메시지 라우팅 모듈](#5-메시지-라우팅-모듈)
- [6. pacs_system 어댑터 모듈](#6-pacs_system-어댑터-모듈)
- [7. 설정 모듈](#7-설정-모듈)
- [8. 통합 모듈](#8-통합-모듈)
- [9. 모니터링 모듈](#9-모니터링-모듈)
- [10. 보안 모듈](#10-보안-모듈)
  - [10.1 모듈 개요](#101-모듈-개요)
  - [10.2 TLS 통합 지점](#102-tls-통합-지점)
  - [10.3 보안 강화 컴포넌트](#103-보안-강화-컴포넌트)
  - [10.4 보안 파이프라인 통합](#104-보안-파이프라인-통합)
- [11. 테스트 모듈](#11-테스트-모듈)
- [12. 성능 모듈](#12-성능-모듈)
- [13. 브릿지 서버 모듈](#13-브릿지-서버-모듈)

---

## 1. HL7 게이트웨이 모듈

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/diagrams/component-architecture-dark.svg">
  <img src="assets/diagrams/component-architecture.svg" alt="PACS Bridge 모듈 및 네임스페이스 아키텍처">
</picture>

### 1.1 모듈 개요

**네임스페이스:** `pacs::bridge::hl7`
**목적:** HL7 v2.x 메시지 파싱, 검증, 생성

```
┌────────────────────────────────────────────────────────────────────────────┐
│                           HL7 게이트웨이 모듈                               │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌─────────────────────────────────────────────────────────────────────┐  │
│   │                         hl7_message                                  │  │
│   │                                                                      │  │
│   │  ┌──────────────┐  ┌──────────────┐  ┌──────────────────────────┐   │  │
│   │  │   segment    │  │    field     │  │      component           │   │  │
│   │  │  (MSH, PID)  │  │   (PID-3)    │  │    (PID-5.1)             │   │  │
│   │  └──────────────┘  └──────────────┘  └──────────────────────────┘   │  │
│   └─────────────────────────────────────────────────────────────────────┘  │
│                                      ▲                                      │
│                                      │                                      │
│         ┌────────────────────────────┼────────────────────────────┐        │
│         │                            │                            │        │
│   ┌─────┴─────────┐           ┌──────┴──────┐           ┌─────────┴─────┐  │
│   │  hl7_parser   │           │hl7_validator│           │  hl7_builder  │  │
│   │               │           │             │           │               │  │
│   │ parse(raw)    │           │ validate()  │           │ build()       │  │
│   │ → hl7_message │           │ → Result<>  │           │ → string      │  │
│   └───────────────┘           └─────────────┘           └───────────────┘  │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### DES-HL7-001: hl7_message

**추적 대상:** FR-1.1.1, FR-1.1.2, FR-1.1.3

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief HL7 v2.x 메시지 표현
 *
 * 메시지 내용에 대한 계층적 접근 제공:
 *   메시지 → 세그먼트 → 필드 → 컴포넌트 → 서브컴포넌트
 */
class hl7_message {
public:
    // ═══════════════════════════════════════════════════════════════════
    // 메시지 헤더 접근
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 메시지 타입 조회 (예: "ADT^A01")
     */
    [[nodiscard]] std::string message_type() const;

    /**
     * @brief 메시지 제어 ID 조회 (MSH-10)
     */
    [[nodiscard]] std::string control_id() const;

    /**
     * @brief HL7 버전 조회 (예: "2.5.1")
     */
    [[nodiscard]] std::string version() const;

    /**
     * @brief 송신 애플리케이션 조회 (MSH-3)
     */
    [[nodiscard]] std::string sending_application() const;

    /**
     * @brief 송신 기관 조회 (MSH-4)
     */
    [[nodiscard]] std::string sending_facility() const;

    // ═══════════════════════════════════════════════════════════════════
    // 세그먼트 접근
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 이름으로 세그먼트 조회
     * @param name 세그먼트 식별자 (예: "PID", "OBR")
     * @return 세그먼트 포인터 또는 찾지 못한 경우 nullptr
     */
    [[nodiscard]] const hl7_segment* segment(std::string_view name) const;

    /**
     * @brief 지정된 이름의 모든 세그먼트 조회
     * @param name 세그먼트 식별자
     * @return 일치하는 세그먼트 벡터 (반복 세그먼트용)
     */
    [[nodiscard]] std::vector<const hl7_segment*>
        segments(std::string_view name) const;

    /**
     * @brief 세그먼트 존재 여부 확인
     */
    [[nodiscard]] bool has_segment(std::string_view name) const;

    // ═══════════════════════════════════════════════════════════════════
    // 필드 접근 (편의 기능)
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 경로로 필드 값 조회
     * @param path 필드 경로 (예: "PID-3", "OBR-4.1")
     * @return 필드 값 또는 찾지 못한 경우 빈 문자열
     *
     * 경로 형식: 세그먼트-필드[.컴포넌트[.서브컴포넌트]]
     */
    [[nodiscard]] std::string get_field(std::string_view path) const;

    /**
     * @brief 반복 필드 값 조회
     * @param path 필드 경로 (예: "PID-3")
     * @return 반복 필드의 값 벡터
     */
    [[nodiscard]] std::vector<std::string>
        get_repeating_field(std::string_view path) const;

    // ═══════════════════════════════════════════════════════════════════
    // 반복자
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 모든 세그먼트 반복
     */
    [[nodiscard]] auto begin() const;
    [[nodiscard]] auto end() const;

    /**
     * @brief 세그먼트 개수 조회
     */
    [[nodiscard]] size_t segment_count() const noexcept;

private:
    std::vector<hl7_segment> segments_;
    hl7_delimiters delimiters_;
};

/**
 * @brief HL7 세그먼트 표현
 */
class hl7_segment {
public:
    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] const hl7_field& field(size_t index) const;
    [[nodiscard]] size_t field_count() const noexcept;

    // 편의 접근
    [[nodiscard]] std::string get_value(size_t field_index,
                                         size_t component = 0,
                                         size_t subcomponent = 0) const;
};

/**
 * @brief HL7 필드 표현 (반복 지원)
 */
class hl7_field {
public:
    [[nodiscard]] bool is_repeating() const noexcept;
    [[nodiscard]] size_t repetition_count() const noexcept;

    [[nodiscard]] std::string_view value() const;
    [[nodiscard]] std::string_view value(size_t repetition) const;

    [[nodiscard]] const hl7_component& component(size_t index,
                                                  size_t repetition = 0) const;
};

/**
 * @brief HL7 구분자 설정
 */
struct hl7_delimiters {
    char field_separator = '|';      // MSH-1
    char component_separator = '^';  // MSH-2[0]
    char repetition_separator = '~'; // MSH-2[1]
    char escape_character = '\\';    // MSH-2[2]
    char subcomponent_separator = '&'; // MSH-2[3]
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-002: hl7_parser

**추적 대상:** FR-1.1.1, FR-1.1.2, FR-1.1.3, FR-1.1.5

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief HL7 v2.x 메시지 파서
 *
 * 세그먼트별 검증을 통한 스트리밍 파서.
 * 스레드 안전: 상태 없는 연산.
 */
class hl7_parser {
public:
    /**
     * @brief 원시 HL7 메시지 파싱
     * @param raw 원시 메시지 바이트 (MLLP 프레이밍 제거됨)
     * @return 파싱된 메시지 또는 오류
     *
     * 오류:
     *   -900: INVALID_HL7_MESSAGE (유효하지 않은 HL7 메시지)
     *   -901: MISSING_MSH_SEGMENT (MSH 세그먼트 누락)
     *   -902: INVALID_SEGMENT_STRUCTURE (유효하지 않은 세그먼트 구조)
     *   -903: MISSING_REQUIRED_FIELD (필수 필드 누락)
     */
    [[nodiscard]] static Result<hl7_message> parse(std::string_view raw);

    /**
     * @brief 특정 버전 검증을 통한 파싱
     * @param raw 원시 메시지
     * @param expected_version 예상 HL7 버전 (예: "2.5.1")
     */
    [[nodiscard]] static Result<hl7_message> parse(
        std::string_view raw,
        std::string_view expected_version);

    /**
     * @brief MSH 세그먼트만 파싱 (라우팅 결정용)
     * @param raw 원시 메시지
     * @return MSH 세그먼트 또는 오류
     */
    [[nodiscard]] static Result<hl7_segment> parse_msh(std::string_view raw);

private:
    static Result<hl7_delimiters> parse_delimiters(std::string_view msh);
    static Result<hl7_segment> parse_segment(
        std::string_view raw,
        const hl7_delimiters& delimiters);
    static std::string unescape(
        std::string_view value,
        const hl7_delimiters& delimiters);
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-003: hl7_builder

**추적 대상:** FR-1.2.3, FR-1.2.5

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief HL7 메시지 빌더 (플루언트 인터페이스)
 *
 * 적절한 포맷팅과 이스케이프를 통한 HL7 메시지 생성.
 */
class hl7_builder {
public:
    /**
     * @brief ACK 메시지 빌드 시작
     * @param original 응답할 원본 메시지
     * @param ack_code 확인 코드 (AA, AE, AR)
     * @return 체이닝을 위한 빌더
     */
    static hl7_builder ack(const hl7_message& original,
                           std::string_view ack_code);

    /**
     * @brief ORU^R01 메시지 빌드 시작
     * @return 체이닝을 위한 빌더
     */
    static hl7_builder oru_r01();

    /**
     * @brief ORM^O01 메시지 빌드 시작
     * @return 체이닝을 위한 빌더
     */
    static hl7_builder orm_o01();

    // ═══════════════════════════════════════════════════════════════════
    // 세그먼트 빌딩
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief MSH 세그먼트 추가
     */
    hl7_builder& msh(std::string_view sending_app,
                     std::string_view sending_facility,
                     std::string_view receiving_app,
                     std::string_view receiving_facility,
                     std::string_view message_type,
                     std::string_view version = "2.5.1");

    /**
     * @brief PID 세그먼트 추가
     */
    hl7_builder& pid(std::string_view patient_id,
                     std::string_view patient_name,
                     std::string_view birth_date = "",
                     std::string_view sex = "");

    /**
     * @brief ORC 세그먼트 추가
     */
    hl7_builder& orc(std::string_view order_control,
                     std::string_view placer_order,
                     std::string_view filler_order = "",
                     std::string_view order_status = "");

    /**
     * @brief OBR 세그먼트 추가
     */
    hl7_builder& obr(int set_id,
                     std::string_view placer_order,
                     std::string_view filler_order,
                     std::string_view procedure_code);

    /**
     * @brief OBX 세그먼트 추가
     */
    hl7_builder& obx(int set_id,
                     std::string_view value_type,
                     std::string_view observation_id,
                     std::string_view value,
                     std::string_view units = "");

    /**
     * @brief MSA 세그먼트 추가 (ACK용)
     */
    hl7_builder& msa(std::string_view ack_code,
                     std::string_view control_id,
                     std::string_view text_message = "");

    /**
     * @brief 사용자 정의 세그먼트 추가
     */
    hl7_builder& segment(std::string_view name,
                         const std::vector<std::string>& fields);

    // ═══════════════════════════════════════════════════════════════════
    // 출력
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 최종 메시지 문자열 빌드
     * @return HL7 메시지 (MLLP 프레이밍 없음)
     */
    [[nodiscard]] std::string build() const;

    /**
     * @brief hl7_message 객체로 빌드
     */
    [[nodiscard]] Result<hl7_message> build_message() const;

private:
    std::vector<std::string> segments_;
    hl7_delimiters delimiters_;
    std::string escape(std::string_view value) const;
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-003a: oru_generator

**추적 대상:** FR-2.3.1, FR-2.3.2

**상태:** 구현 완료 (Issue #25)

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief Report status codes (OBR-25, OBX-11)
 */
enum class report_status : char {
    preliminary = 'P',     ///< Preliminary - Draft report
    final_report = 'F',    ///< Final - Complete report
    corrected = 'C',       ///< Corrected - Amended report
    cancelled = 'X'        ///< Cancelled - Report cancelled
};

/**
 * @brief Study information for ORU message generation
 */
struct oru_study_info {
    std::string patient_id;
    std::string patient_id_authority;
    std::string patient_family_name;
    std::string patient_given_name;
    std::string patient_birth_date;
    std::string patient_sex;
    std::string placer_order_number;
    std::string accession_number;
    std::string procedure_code;
    std::string procedure_description;
    std::string procedure_coding_system;
    std::optional<hl7_timestamp> observation_datetime;
    std::string referring_physician_id;
    std::string referring_physician_family_name;
    std::string referring_physician_given_name;
    std::string radiologist_id;
    std::string radiologist_family_name;
    std::string radiologist_given_name;
    std::optional<std::string> study_instance_uid;

    [[nodiscard]] bool is_valid() const noexcept;
};

/**
 * @brief Configuration options for ORU message generation
 */
struct oru_generator_config {
    std::string sending_application = "PACS";
    std::string sending_facility = "RADIOLOGY";
    std::string receiving_application = "RIS";
    std::string receiving_facility = "HOSPITAL";
    std::string version = "2.5.1";
    std::string processing_id = "P";
    bool use_loinc_codes = true;
    std::string loinc_report_code = "18782-3";
    std::string loinc_report_description = "Radiology Study observation";
    std::string loinc_coding_system = "LN";
};

/**
 * @brief ORU^R01 message generator for radiology reports
 *
 * Generates ORU^R01 messages for radiology report notifications
 * with support for preliminary, final, corrected, and cancelled statuses.
 */
class oru_generator {
public:
    explicit oru_generator(const oru_generator_config& config = {});

    /**
     * @brief Generate ORU^R01 message with specified status
     */
    [[nodiscard]] std::expected<hl7_message, hl7_error> generate(
        const oru_study_info& study,
        std::string_view report_text,
        report_status status) const;

    /**
     * @brief Generate preliminary report ORU^R01 message
     */
    [[nodiscard]] std::expected<hl7_message, hl7_error> generate_preliminary(
        const oru_study_info& study,
        std::string_view report_text) const;

    /**
     * @brief Generate final report ORU^R01 message
     */
    [[nodiscard]] std::expected<hl7_message, hl7_error> generate_final(
        const oru_study_info& study,
        std::string_view report_text) const;

    /**
     * @brief Generate corrected report ORU^R01 message
     */
    [[nodiscard]] std::expected<hl7_message, hl7_error> generate_corrected(
        const oru_study_info& study,
        std::string_view report_text) const;

    /**
     * @brief Generate cancelled report ORU^R01 message
     */
    [[nodiscard]] std::expected<hl7_message, hl7_error> generate_cancelled(
        const oru_study_info& study,
        std::string_view cancellation_reason = "") const;

    /**
     * @brief Encode text for HL7 OBX segment (handles special chars and newlines)
     */
    [[nodiscard]] static std::string encode_report_text(
        std::string_view text,
        const hl7_encoding_characters& encoding = {});

    /**
     * @brief Decode HL7-encoded text back to plain text
     */
    [[nodiscard]] static std::string decode_report_text(
        std::string_view encoded_text,
        const hl7_encoding_characters& encoding = {});
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-004: hl7_validator

**추적 대상:** FR-1.1.4, FR-1.2

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief 메시지 타입별 검증
 */
class hl7_validator {
public:
    /**
     * @brief 메시지 구조 검증
     * @param message 파싱된 HL7 메시지
     * @return 상세 정보가 포함된 검증 결과
     */
    [[nodiscard]] static Result<void> validate(const hl7_message& message);

    /**
     * @brief ADT 메시지 검증
     */
    [[nodiscard]] static Result<void> validate_adt(const hl7_message& message);

    /**
     * @brief ORM 메시지 검증
     */
    [[nodiscard]] static Result<void> validate_orm(const hl7_message& message);

    /**
     * @brief ORU 메시지 검증
     */
    [[nodiscard]] static Result<void> validate_oru(const hl7_message& message);

    /**
     * @brief SIU 메시지 검증
     */
    [[nodiscard]] static Result<void> validate_siu(const hl7_message& message);

private:
    static Result<void> check_required_segments(
        const hl7_message& message,
        const std::vector<std::string>& required);

    static Result<void> check_required_fields(
        const hl7_segment& segment,
        const std::vector<int>& required_fields);
};

/**
 * @brief 메시지 타입별 검증 규칙
 */
struct validation_rules {
    std::vector<std::string> required_segments;
    std::map<std::string, std::vector<int>> required_fields;
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-005: adt_handler

**추적 대상:** FR-1.1.2, FR-1.1.3, FR-2.1

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief ADT 핸들러 전용 오류 코드
 *
 * 할당 범위: -850 ~ -859
 */
enum class adt_error : int {
    not_adt_message = -850,         // ADT 메시지가 아님
    unsupported_trigger_event = -851, // 지원하지 않는 트리거 이벤트
    missing_patient_id = -852,       // 환자 ID 누락
    patient_not_found = -853,        // 환자를 찾을 수 없음
    merge_failed = -854,             // 병합 실패
    cache_operation_failed = -855,   // 캐시 작업 실패
    invalid_patient_data = -856,     // 잘못된 환자 데이터
    duplicate_patient = -857,        // 중복 환자
    handler_not_registered = -858,   // 핸들러 미등록
    processing_failed = -859         // 처리 실패
};

/**
 * @brief 지원되는 ADT 트리거 이벤트
 */
enum class adt_trigger_event {
    A01,  // 입원/방문 통지
    A04,  // 환자 등록
    A08,  // 환자 정보 업데이트
    A40,  // 환자 병합 - 환자 식별자 목록
    unknown
};

/**
 * @brief ADT 메시지 처리 결과
 */
struct adt_result {
    bool success = false;
    adt_trigger_event trigger = adt_trigger_event::unknown;
    std::string patient_id;
    std::string merged_patient_id;
    std::string description;
    hl7_message ack_message;
    std::vector<std::string> warnings;
};

/**
 * @brief ADT 핸들러 설정
 */
struct adt_handler_config {
    bool allow_a01_update = true;     // A01에서 기존 환자 업데이트 허용
    bool allow_a08_create = false;    // A08에서 환자 생성 허용
    bool validate_patient_data = true; // 캐싱 전 환자 데이터 검증
    std::vector<std::string> required_fields = {"patient_id", "patient_name"};
    bool detailed_ack = true;          // 상세 ACK 메시지 생성
    bool audit_logging = true;         // 감사 로깅
    std::string ack_sending_application = "PACS_BRIDGE";
    std::string ack_sending_facility = "RADIOLOGY";
};

/**
 * @brief 환자 병합 작업 정보
 */
struct merge_info {
    std::string primary_patient_id;    // 주(생존) 환자 ID
    std::string secondary_patient_id;  // 부(병합) 환자 ID
    std::string primary_issuer;
    std::string secondary_issuer;
    std::string merge_datetime;
};

/**
 * @brief 환자 인구통계 캐시용 ADT 메시지 핸들러
 *
 * ADT(Admission, Discharge, Transfer) 메시지를 처리하여
 * 캐시에 환자 인구통계 정보를 유지합니다. A01, A04, A08, A40 이벤트를 지원합니다.
 *
 * 내부 뮤텍스로 스레드 안전성을 보장합니다.
 */
class adt_handler {
public:
    using patient_created_callback =
        std::function<void(const mapping::dicom_patient& patient)>;
    using patient_updated_callback =
        std::function<void(const mapping::dicom_patient& old_patient,
                           const mapping::dicom_patient& new_patient)>;
    using patient_merged_callback =
        std::function<void(const merge_info& merge)>;

    /**
     * @brief 환자 캐시로 핸들러 생성
     */
    explicit adt_handler(std::shared_ptr<cache::patient_cache> cache);

    /**
     * @brief 캐시와 설정으로 핸들러 생성
     */
    adt_handler(std::shared_ptr<cache::patient_cache> cache,
                const adt_handler_config& config);

    /**
     * @brief ADT 메시지 처리
     * @param message HL7 ADT 메시지
     * @return 처리 결과 또는 오류
     */
    [[nodiscard]] std::expected<adt_result, adt_error> handle(
        const hl7_message& message);

    /**
     * @brief 메시지 처리 가능 여부 확인
     */
    [[nodiscard]] bool can_handle(const hl7_message& message) const noexcept;

    /**
     * @brief 지원하는 트리거 이벤트 조회
     */
    [[nodiscard]] std::vector<std::string> supported_triggers() const;

    // 개별 이벤트 핸들러
    [[nodiscard]] std::expected<adt_result, adt_error> handle_admit(
        const hl7_message& message);     // A01
    [[nodiscard]] std::expected<adt_result, adt_error> handle_register(
        const hl7_message& message);     // A04
    [[nodiscard]] std::expected<adt_result, adt_error> handle_update(
        const hl7_message& message);     // A08
    [[nodiscard]] std::expected<adt_result, adt_error> handle_merge(
        const hl7_message& message);     // A40

    // 콜백
    void on_patient_created(patient_created_callback callback);
    void on_patient_updated(patient_updated_callback callback);
    void on_patient_merged(patient_merged_callback callback);

    // 설정
    [[nodiscard]] const adt_handler_config& config() const noexcept;
    void set_config(const adt_handler_config& config);
    [[nodiscard]] std::shared_ptr<cache::patient_cache> cache() const noexcept;

    // 통계
    struct statistics {
        size_t total_processed = 0;    // 총 처리 수
        size_t success_count = 0;       // 성공 수
        size_t failure_count = 0;       // 실패 수
        size_t a01_count = 0;           // A01 처리 수
        size_t a04_count = 0;           // A04 처리 수
        size_t a08_count = 0;           // A08 처리 수
        size_t a40_count = 0;           // A40 처리 수
        size_t patients_created = 0;    // 생성된 환자 수
        size_t patients_updated = 0;    // 업데이트된 환자 수
        size_t patients_merged = 0;     // 병합된 환자 수
    };

    [[nodiscard]] statistics get_statistics() const;
    void reset_statistics();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-006: orm_handler

**추적 대상:** FR-1.2.2, FR-3.1.1 - FR-3.1.6

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief ORM handler specific error codes
 *
 * Allocated range: -860 to -869
 */
enum class orm_error : int {
    not_orm_message = -860,
    unsupported_order_control = -861,
    missing_required_field = -862,
    order_not_found = -863,
    mwl_create_failed = -864,
    mwl_update_failed = -865,
    mwl_cancel_failed = -866,
    duplicate_order = -867,
    invalid_order_data = -868,
    processing_failed = -869
};

/**
 * @brief Supported ORM order control codes (ORC-1)
 */
enum class order_control {
    new_order,        // NW - Create new MWL entry
    change_order,     // XO - Update existing MWL entry
    cancel_order,     // CA - Remove MWL entry
    discontinue_order,// DC - Mark as discontinued
    status_change,    // SC - Update status only
    unknown
};

/**
 * @brief Order status codes (ORC-5)
 */
enum class order_status {
    scheduled,        // SC - Scheduled
    in_progress,      // IP - In Progress
    completed,        // CM - Completed
    cancelled,        // CA - Cancelled
    discontinued,     // DC - Discontinued
    hold,             // HD - Hold
    unknown
};

/**
 * @brief Result of ORM message processing
 */
struct orm_result {
    bool success = false;
    order_control control = order_control::unknown;
    order_status status = order_status::unknown;
    std::string accession_number;
    std::string patient_id;
    std::string placer_order_number;
    std::string filler_order_number;
    std::string study_instance_uid;
    std::string description;
    hl7_message ack_message;
    std::vector<std::string> warnings;
};

/**
 * @brief ORM handler configuration
 */
struct orm_handler_config {
    bool allow_nw_update = false;
    bool allow_xo_create = false;
    bool auto_generate_study_uid = true;
    bool auto_generate_accession = false;
    bool validate_order_data = true;
    std::vector<std::string> required_fields = {
        "patient_id", "patient_name", "accession_number"};
    bool detailed_ack = true;
    bool audit_logging = true;
    std::string ack_sending_application = "PACS_BRIDGE";
    std::string ack_sending_facility = "RADIOLOGY";
    std::string study_uid_root = "1.2.840.10008.5.1.4";
};

/**
 * @brief Extracted order information from ORM message
 */
struct order_info {
    order_control control = order_control::unknown;
    order_status status = order_status::unknown;
    std::string placer_order_number;
    std::string filler_order_number;
    std::string patient_id;
    std::string patient_name;
    std::string scheduled_datetime;
    std::string modality;
    std::string procedure_code;
    std::string procedure_description;
    std::string ordering_provider;
    std::string study_instance_uid;
    std::string message_control_id;
};

/**
 * @brief ORM message handler for Modality Worklist management
 *
 * Processes ORM^O01 (Order Management) messages to create, update, and cancel
 * Modality Worklist entries in pacs_system. Supports NW, XO, CA, DC, SC controls.
 *
 * Thread-safe with internal mutex protection.
 */
class orm_handler {
public:
    using order_created_callback =
        std::function<void(const order_info& order,
                           const mapping::mwl_item& mwl)>;
    using order_updated_callback =
        std::function<void(const order_info& order,
                           const mapping::mwl_item& old_mwl,
                           const mapping::mwl_item& new_mwl)>;
    using order_cancelled_callback =
        std::function<void(const std::string& accession_number,
                           const std::string& reason)>;
    using status_changed_callback =
        std::function<void(const std::string& accession_number,
                           order_status old_status, order_status new_status)>;

    /**
     * @brief Construct handler with MWL client
     */
    explicit orm_handler(std::shared_ptr<pacs_adapter::mwl_client> mwl_client);

    /**
     * @brief Construct handler with MWL client and configuration
     */
    orm_handler(std::shared_ptr<pacs_adapter::mwl_client> mwl_client,
                const orm_handler_config& config);

    /**
     * @brief Handle ORM message
     * @param message HL7 ORM message
     * @return Processing result or error
     */
    [[nodiscard]] std::expected<orm_result, orm_error> handle(
        const hl7_message& message);

    /**
     * @brief Check if message can be handled
     */
    [[nodiscard]] bool can_handle(const hl7_message& message) const noexcept;

    /**
     * @brief Get supported order control codes
     */
    [[nodiscard]] std::vector<std::string> supported_controls() const;

    // Individual control handlers
    [[nodiscard]] std::expected<orm_result, orm_error> handle_new_order(
        const hl7_message& message);
    [[nodiscard]] std::expected<orm_result, orm_error> handle_change_order(
        const hl7_message& message);
    [[nodiscard]] std::expected<orm_result, orm_error> handle_cancel_order(
        const hl7_message& message);
    [[nodiscard]] std::expected<orm_result, orm_error> handle_discontinue_order(
        const hl7_message& message);
    [[nodiscard]] std::expected<orm_result, orm_error> handle_status_change(
        const hl7_message& message);

    // Utility methods
    [[nodiscard]] std::expected<order_info, orm_error> extract_order_info(
        const hl7_message& message) const;
    [[nodiscard]] hl7_message generate_ack(
        const hl7_message& original, bool success,
        std::string_view error_code = "",
        std::string_view error_message = "") const;

    // Callbacks
    void on_order_created(order_created_callback callback);
    void on_order_updated(order_updated_callback callback);
    void on_order_cancelled(order_cancelled_callback callback);
    void on_status_changed(status_changed_callback callback);

    // Configuration
    [[nodiscard]] const orm_handler_config& config() const noexcept;
    void set_config(const orm_handler_config& config);
    [[nodiscard]] std::shared_ptr<pacs_adapter::mwl_client> mwl_client() const noexcept;
    [[nodiscard]] std::shared_ptr<mapping::hl7_dicom_mapper> mapper() const noexcept;

    // Statistics
    struct statistics {
        size_t total_processed = 0;
        size_t success_count = 0;
        size_t failure_count = 0;
        size_t nw_count = 0;
        size_t xo_count = 0;
        size_t ca_count = 0;
        size_t dc_count = 0;
        size_t sc_count = 0;
        size_t entries_created = 0;
        size_t entries_updated = 0;
        size_t entries_cancelled = 0;
        double avg_processing_ms = 0.0;
    };

    [[nodiscard]] statistics get_statistics() const;
    void reset_statistics();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::hl7
```

### DES-HL7-007: siu_handler

**추적 대상:** FR-1.2.4, SRS-HL7-005

```cpp
namespace pacs::bridge::hl7 {

/**
 * @brief SIU handler specific error codes
 *
 * Allocated range: -870 to -879
 */
enum class siu_error : int {
    not_siu_message = -870,
    unsupported_trigger_event = -871,
    missing_required_field = -872,
    appointment_not_found = -873,
    mwl_create_failed = -874,
    mwl_update_failed = -875,
    mwl_cancel_failed = -876,
    duplicate_appointment = -877,
    invalid_appointment_data = -878,
    processing_failed = -879
};

/**
 * @brief SIU trigger events
 */
enum class siu_trigger_event {
    s12_new_appointment,    // Create MWL entry
    s13_rescheduled,        // Update MWL timing
    s14_modification,       // Update MWL details
    s15_cancellation,       // Cancel MWL entry
    unknown
};

/**
 * @brief Appointment status codes (SCH-25)
 */
enum class appointment_status {
    pending, booked, arrived, started, complete, cancelled, no_show, unknown
};

/**
 * @brief SIU handler configuration
 */
struct siu_handler_config {
    bool allow_s12_update = false;
    bool allow_reschedule_create = false;
    bool auto_generate_study_uid = true;
    bool validate_appointment_data = true;
    std::vector<std::string> required_fields = {
        "patient_id", "patient_name", "appointment_id"};
    bool detailed_ack = true;
    bool audit_logging = true;
    std::string ack_sending_application = "PACS_BRIDGE";
    std::string ack_sending_facility = "RADIOLOGY";
    std::string study_uid_root = "1.2.840.10008.5.1.4";
};

/**
 * @brief SIU message handler for appointment-based MWL management
 *
 * Processes SIU (Scheduling Information Unsolicited) messages to create,
 * update, and cancel Modality Worklist entries based on appointment data.
 */
class siu_handler {
public:
    // Callback types
    using appointment_created_callback =
        std::function<void(const appointment_info&, const mapping::mwl_item&)>;
    using appointment_cancelled_callback =
        std::function<void(const std::string&, const std::string&)>;

    // Construction
    explicit siu_handler(std::shared_ptr<pacs_adapter::mwl_client> mwl_client);
    siu_handler(std::shared_ptr<pacs_adapter::mwl_client> mwl_client,
                const siu_handler_config& config);
    siu_handler(std::shared_ptr<pacs_adapter::mwl_client> mwl_client,
                std::shared_ptr<mapping::hl7_dicom_mapper> mapper,
                const siu_handler_config& config);
    ~siu_handler();

    // Message Handling
    [[nodiscard]] std::expected<siu_result, siu_error> handle(
        const hl7_message& message);
    [[nodiscard]] bool can_handle(const hl7_message& message) const noexcept;
    [[nodiscard]] std::vector<std::string> supported_triggers() const;

    // Individual trigger handlers
    [[nodiscard]] std::expected<siu_result, siu_error> handle_s12(
        const hl7_message& message);
    [[nodiscard]] std::expected<siu_result, siu_error> handle_s13(
        const hl7_message& message);
    [[nodiscard]] std::expected<siu_result, siu_error> handle_s14(
        const hl7_message& message);
    [[nodiscard]] std::expected<siu_result, siu_error> handle_s15(
        const hl7_message& message);

    // Utility
    [[nodiscard]] std::expected<appointment_info, siu_error>
    extract_appointment_info(const hl7_message& message) const;
    [[nodiscard]] hl7_message generate_ack(
        const hl7_message& original, bool success,
        std::string_view error_code = "",
        std::string_view error_message = "") const;

    // Configuration
    [[nodiscard]] const siu_handler_config& config() const noexcept;
    void set_config(const siu_handler_config& config);

    // Statistics
    struct statistics {
        size_t total_processed = 0;
        size_t success_count = 0;
        size_t failure_count = 0;
        size_t s12_count = 0;
        size_t s13_count = 0;
        size_t s14_count = 0;
        size_t s15_count = 0;
        size_t entries_created = 0;
        size_t entries_updated = 0;
        size_t entries_cancelled = 0;
        double avg_processing_ms = 0.0;
    };

    [[nodiscard]] statistics get_statistics() const;
    void reset_statistics();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::hl7
```

---

## 2. MLLP 전송 모듈

### 2.1 모듈 개요

**네임스페이스:** `pacs::bridge::mllp`
**목적:** MLLP 프로토콜 프레이밍 및 네트워크 전송 처리

### DES-MLLP-001: mllp_server

**추적 대상:** FR-1.3.1, FR-1.3.3, FR-1.3.4

```cpp
namespace pacs::bridge::mllp {

/**
 * @brief MLLP 서버 설정
 */
struct mllp_server_config {
    uint16_t port = 2575;
    size_t max_connections = 50;
    std::chrono::seconds connection_timeout{60};
    std::chrono::seconds receive_timeout{30};
    bool tls_enabled = false;
    std::string cert_path;
    std::string key_path;
};

/**
 * @brief 메시지 핸들러 콜백 타입
 *
 * @param message 수신된 HL7 메시지 (MLLP 프레임 제거됨)
 * @param connection 응답을 위한 연결 컨텍스트
 * @return 송신할 응답 메시지
 */
using message_handler = std::function<
    std::string(const std::string& message, mllp_connection& connection)>;

/**
 * @brief MLLP 서버 (리스너)
 *
 * MLLP 프레이밍을 사용하여 수신 HL7 연결을 수락.
 */
class mllp_server {
public:
    explicit mllp_server(const mllp_server_config& config);
    ~mllp_server();

    // 복사 불가, 이동 가능
    mllp_server(const mllp_server&) = delete;
    mllp_server& operator=(const mllp_server&) = delete;
    mllp_server(mllp_server&&) noexcept;
    mllp_server& operator=(mllp_server&&) noexcept;

    // ═══════════════════════════════════════════════════════════════════
    // 핸들러 등록
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 메시지 핸들러 설정
     * @param handler 수신된 각 메시지에 대한 콜백
     */
    void set_handler(message_handler handler);

    /**
     * @brief 연결 이벤트 핸들러 설정
     */
    void set_connection_handler(
        std::function<void(const mllp_connection&, bool connected)> handler);

    // ═══════════════════════════════════════════════════════════════════
    // 생명주기
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 연결 수락 시작
     */
    [[nodiscard]] Result<void> start();

    /**
     * @brief 새 연결 수락 중지
     * @param wait_for_active 활성 연결 완료 대기 여부
     */
    void stop(bool wait_for_active = true);

    /**
     * @brief 서버 실행 중 여부 확인
     */
    [[nodiscard]] bool is_running() const noexcept;

    // ═══════════════════════════════════════════════════════════════════
    // 통계
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 서버 통계 조회
     */
    struct statistics {
        size_t active_connections;   // 활성 연결 수
        size_t total_connections;    // 총 연결 수
        size_t messages_received;    // 수신 메시지 수
        size_t messages_sent;        // 송신 메시지 수
        size_t errors;               // 오류 수
    };

    [[nodiscard]] statistics get_statistics() const;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::mllp
```

### DES-MLLP-002: mllp_client

**추적 대상:** FR-1.3.2, FR-1.3.3

```cpp
namespace pacs::bridge::mllp {

/**
 * @brief MLLP 클라이언트 설정
 */
struct mllp_client_config {
    std::string host;
    uint16_t port = 2575;
    std::chrono::seconds connect_timeout{10};
    std::chrono::seconds send_timeout{30};
    std::chrono::seconds receive_timeout{30};
    bool tls_enabled = false;
    std::string ca_cert_path;
    bool keep_alive = true;
    size_t retry_count = 3;
    std::chrono::milliseconds retry_delay{1000};
};

/**
 * @brief MLLP 클라이언트 (송신자)
 *
 * 원격 MLLP 서버로 HL7 메시지 송신.
 */
class mllp_client {
public:
    explicit mllp_client(const mllp_client_config& config);
    ~mllp_client();

    // 복사 불가, 이동 가능
    mllp_client(const mllp_client&) = delete;
    mllp_client& operator=(const mllp_client&) = delete;
    mllp_client(mllp_client&&) noexcept;
    mllp_client& operator=(mllp_client&&) noexcept;

    // ═══════════════════════════════════════════════════════════════════
    // 연결
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 원격 서버 연결
     */
    [[nodiscard]] Result<void> connect();

    /**
     * @brief 서버 연결 해제
     */
    void disconnect();

    /**
     * @brief 연결 상태 확인
     */
    [[nodiscard]] bool is_connected() const noexcept;

    // ═══════════════════════════════════════════════════════════════════
    // 메시징
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 메시지 송신 및 응답 대기
     * @param message HL7 메시지 (MLLP 프레이밍 없음)
     * @return 응답 메시지 또는 오류
     *
     * 오류:
     *   -920: MLLP_CONNECTION_FAILED (MLLP 연결 실패)
     *   -921: MLLP_SEND_FAILED (MLLP 송신 실패)
     *   -922: MLLP_RECEIVE_TIMEOUT (MLLP 수신 타임아웃)
     */
    [[nodiscard]] Result<std::string> send(const std::string& message);

    /**
     * @brief 비동기 메시지 송신
     * @param message HL7 메시지
     * @return 응답이 포함된 Future
     */
    [[nodiscard]] std::future<Result<std::string>>
        send_async(const std::string& message);

    /**
     * @brief 자동 재시도를 통한 송신
     */
    [[nodiscard]] Result<std::string> send_with_retry(
        const std::string& message,
        size_t max_retries = 0); // 0 = 설정 기본값 사용

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::mllp
```

### DES-MLLP-003: mllp_connection

**추적 대상:** FR-1.3.4

```cpp
namespace pacs::bridge::mllp {

/**
 * @brief MLLP 프레이밍 상수
 */
constexpr char MLLP_START = 0x0B;  // VT (Vertical Tab)
constexpr char MLLP_END_1 = 0x1C;  // FS (File Separator)
constexpr char MLLP_END_2 = 0x0D;  // CR (Carriage Return)

/**
 * @brief MLLP 연결 (서버 측)
 */
class mllp_connection {
public:
    /**
     * @brief 원격 엔드포인트 정보 조회
     */
    [[nodiscard]] std::string remote_address() const;
    [[nodiscard]] uint16_t remote_port() const;

    /**
     * @brief 연결 ID 조회
     */
    [[nodiscard]] std::string connection_id() const;

    /**
     * @brief 응답 송신
     * @param message HL7 메시지 (MLLP 프레이밍 자동 추가)
     */
    [[nodiscard]] Result<void> send(const std::string& message);

    /**
     * @brief 연결 종료
     */
    void close();

    /**
     * @brief 연결 열림 상태 확인
     */
    [[nodiscard]] bool is_open() const noexcept;

private:
    friend class mllp_server;
    class impl;
    std::shared_ptr<impl> pimpl_;
};

/**
 * @brief MLLP 프레임 유틸리티
 */
class mllp_frame {
public:
    /**
     * @brief 메시지에 MLLP 프레이밍 추가
     */
    [[nodiscard]] static std::string wrap(const std::string& message);

    /**
     * @brief 메시지에서 MLLP 프레이밍 제거
     * @return 메시지 내용 또는 유효하지 않은 프레임 시 오류
     */
    [[nodiscard]] static Result<std::string> unwrap(const std::string& frame);

    /**
     * @brief 버퍼에 완전한 MLLP 메시지가 있는지 확인
     * @param buffer 입력 버퍼
     * @param message_end 출력: 완전한 메시지 다음 위치 (발견 시)
     * @return 완전한 메시지 발견 시 true
     */
    [[nodiscard]] static bool is_complete(
        std::string_view buffer,
        size_t& message_end);
};

} // namespace pacs::bridge::mllp
```

---

## 3. FHIR 게이트웨이 모듈

### 3.1 모듈 개요

**네임스페이스:** `pacs::bridge::fhir`
**목적:** 현대 EHR 통합을 위한 FHIR R4 REST API 제공

### DES-FHIR-001: fhir_server

**추적 대상:** FR-2.1.1, FR-2.1.2, FR-2.1.3, FR-2.1.4

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief FHIR server configuration
 */
struct fhir_server_config {
    uint16_t port = 8080;
    std::string base_path = "/fhir";
    bool tls_enabled = false;
    std::string cert_path;
    std::string key_path;
    size_t max_connections = 100;
    size_t page_size = 100;
};

/**
 * @brief FHIR R4 REST server
 */
class fhir_server {
public:
    explicit fhir_server(const fhir_server_config& config);
    ~fhir_server();

    // ═══════════════════════════════════════════════════════════════════
    // Resource Handlers
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief Register non-templated polymorphic resource handler
     * @param handler Shared handler instance (replaces existing handler if present)
     * @return true if registered successfully
     */
    bool register_handler(std::shared_ptr<resource_handler> handler);

    // ═══════════════════════════════════════════════════════════════════
    // Lifecycle
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] VoidResult start();
    void stop();
    [[nodiscard]] bool is_running() const noexcept;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

template <typename T>
using resource_result = std::variant<T, operation_outcome>;

/**
 * @brief Non-templated base class for FHIR R4 resource handlers
 */
class resource_handler {
public:
    virtual ~resource_handler() = default;

    [[nodiscard]] virtual resource_type handled_type() const noexcept = 0;
    [[nodiscard]] virtual std::string_view type_name() const noexcept = 0;

    [[nodiscard]] virtual resource_result<std::unique_ptr<fhir_resource>> read(
        const std::string& id);

    [[nodiscard]] virtual resource_result<std::unique_ptr<fhir_resource>> vread(
        const std::string& id, const std::string& version_id);

    [[nodiscard]] virtual resource_result<std::unique_ptr<fhir_resource>> create(
        std::unique_ptr<fhir_resource> resource);

    [[nodiscard]] virtual resource_result<std::unique_ptr<fhir_resource>> update(
        const std::string& id, std::unique_ptr<fhir_resource> resource);

    [[nodiscard]] virtual resource_result<std::monostate> delete_resource(
        const std::string& id);

    [[nodiscard]] virtual resource_result<search_result> search(
        const std::map<std::string, std::string>& params,
        const pagination_params& pagination);

    [[nodiscard]] virtual std::map<std::string, std::string>
        supported_search_params() const;
    [[nodiscard]] virtual bool supports_interaction(
        interaction_type type) const noexcept;
    [[nodiscard]] virtual std::vector<interaction_type>
        supported_interactions() const;
};

} // namespace pacs::bridge::fhir
```

### DES-FHIR-002: fhir_resource

**추적 대상:** FR-2.2.1, FR-2.2.2, FR-2.2.3, FR-2.2.4, FR-2.2.5

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief Base FHIR resource
 */
class fhir_resource {
public:
    virtual ~fhir_resource() = default;

    [[nodiscard]] std::string id() const;
    [[nodiscard]] std::string resource_type() const;

    /**
     * @brief Serialize to JSON
     */
    [[nodiscard]] virtual std::string to_json() const = 0;

    /**
     * @brief Parse from JSON
     */
    [[nodiscard]] static Result<std::unique_ptr<fhir_resource>>
        from_json(const std::string& json);

protected:
    std::string id_;
    std::string resource_type_;
};

/**
 * @brief FHIR Patient resource
 */
class patient_resource : public fhir_resource {
public:
    struct name {
        std::string family;
        std::vector<std::string> given;
    };

    struct identifier {
        std::string system;
        std::string value;
    };

    std::vector<identifier> identifiers;
    std::vector<name> names;
    std::string birth_date;
    std::string gender; // male, female, other, unknown

    [[nodiscard]] std::string to_json() const override;
    [[nodiscard]] static Result<patient_resource> from_json(
        const std::string& json);
};

/**
 * @brief FHIR ServiceRequest resource (imaging order)
 */
class service_request_resource : public fhir_resource {
public:
    std::string status; // draft, active, completed, cancelled
    std::string intent; // order, original-order
    std::string patient_reference;
    std::string requester_reference;

    struct coding {
        std::string system;
        std::string code;
        std::string display;
    };
    std::vector<coding> code_codings;

    std::string scheduled_datetime;
    std::string performer_reference; // AE Title / Location

    [[nodiscard]] std::string to_json() const override;
};

/**
 * @brief FHIR ImagingStudy resource
 */
class imaging_study_resource : public fhir_resource {
public:
    std::string status; // registered, available, cancelled
    std::string patient_reference;
    std::string study_instance_uid;
    std::string started;
    std::string description;
    size_t number_of_series = 0;
    size_t number_of_instances = 0;

    struct series_info {
        std::string uid;
        std::string modality;
        size_t number_of_instances;
    };
    std::vector<series_info> series;

    [[nodiscard]] std::string to_json() const override;
};

/**
 * @brief FHIR Subscription resource for event notifications
 */
class subscription_resource : public fhir_resource {
public:
    subscription_status status = subscription_status::requested;
    std::string criteria;
    std::string reason;
    subscription_channel channel;
    std::optional<std::string> end;
    std::optional<std::string> error;

    [[nodiscard]] std::string to_json() const override;
};

} // namespace pacs::bridge::fhir
```

> **참고:** `fhir_server`는 `Patient`, `ServiceRequest`, `ImagingStudy`, `Subscription` 핸들러를 등록합니다. `diagnostic_report_resource`는 `emr::diagnostic_report_builder`를 통해 생성되어 `emr::fhir_result_poster`로 아웃바운드 전송됩니다.

### DES-FHIR-003: patient_resource_handler

**추적 대상:** FR-2.2.1

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief Handler for FHIR Patient resource operations
 *
 * Implements read and search operations for Patient resources by mapping
 * from the internal patient cache (cache::patient_cache).
 *
 * Supported operations:
 * - read: GET /Patient/{id}
 * - search: GET /Patient?identifier=xxx
 * - search: GET /Patient?name=xxx
 * - search: GET /Patient?birthdate=xxx
 */
class patient_resource_handler : public resource_handler {
public:
    explicit patient_resource_handler(
        std::shared_ptr<cache::patient_cache> cache);

    // Read patient by ID
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> read(
        const std::string& id) override;

    // Search for patients
    // Supported parameters: _id, identifier, name, birthdate
    [[nodiscard]] resource_result<search_result> search(
        const std::map<std::string, std::string>& params,
        const pagination_params& pagination) override;

    // Get supported search parameters
    [[nodiscard]] std::map<std::string, std::string>
    supported_search_params() const override;

    // Check if interaction is supported
    [[nodiscard]] bool supports_interaction(
        interaction_type type) const noexcept override;

private:
    std::shared_ptr<cache::patient_cache> cache_;
};

/**
 * @brief Convert DICOM patient to FHIR Patient resource
 */
[[nodiscard]] std::unique_ptr<patient_resource> dicom_to_fhir_patient(
    const mapping::dicom_patient& dicom_patient,
    const std::optional<std::string>& patient_id = std::nullopt);

/**
 * @brief Convert DICOM name format to FHIR HumanName
 * DICOM PN format: Family^Given^Middle^Prefix^Suffix
 */
[[nodiscard]] fhir_human_name dicom_name_to_fhir(std::string_view dicom_name);

/**
 * @brief Convert DICOM date format to FHIR date format
 * DICOM: YYYYMMDD -> FHIR: YYYY-MM-DD
 */
[[nodiscard]] std::string dicom_date_to_fhir(std::string_view dicom_date);

/**
 * @brief Convert DICOM sex code to FHIR gender
 * DICOM: M, F, O -> FHIR: male, female, other, unknown
 */
[[nodiscard]] administrative_gender dicom_sex_to_fhir_gender(
    std::string_view dicom_sex);

} // namespace pacs::bridge::fhir
```

### DES-FHIR-004: service_request_handler

**추적 대상:** FR-2.2.2, SRS-FHIR-003

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief Handler for FHIR ServiceRequest resource operations
 *
 * Implements CRUD operations for ServiceRequest resources by mapping
 * to DICOM MWL (Modality Worklist) entries.
 *
 * Supported operations:
 * - create: POST /ServiceRequest (creates MWL entry)
 * - read: GET /ServiceRequest/{id}
 * - search: GET /ServiceRequest?patient=xxx
 * - search: GET /ServiceRequest?status=xxx
 * - update: PUT /ServiceRequest/{id}
 *
 * Workflow:
 *   POST /ServiceRequest
 *          │
 *          ▼
 *   Validate resource
 *          │
 *          ▼
 *   Resolve Patient reference
 *          │
 *          ▼
 *   Map to DICOM MWL
 *          │
 *          ▼
 *   Create MWL entry via pacs_system
 *          │
 *          ▼
 *   Return created resource with id
 */
class service_request_handler : public resource_handler {
public:
    service_request_handler(
        std::shared_ptr<cache::patient_cache> patient_cache,
        std::shared_ptr<mapping::fhir_dicom_mapper> mapper,
        std::shared_ptr<mwl_storage> storage);

    // Create new ServiceRequest (creates MWL entry)
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> create(
        std::unique_ptr<fhir_resource> resource) override;

    // Read ServiceRequest by ID
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> read(
        const std::string& id) override;

    // Update existing ServiceRequest
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> update(
        const std::string& id,
        std::unique_ptr<fhir_resource> resource) override;

    // Search for ServiceRequests
    // Supported parameters: _id, patient, status, code
    [[nodiscard]] resource_result<search_result> search(
        const std::map<std::string, std::string>& params,
        const pagination_params& pagination) override;

    // Get supported search parameters
    [[nodiscard]] std::map<std::string, std::string>
    supported_search_params() const override;

private:
    std::shared_ptr<cache::patient_cache> patient_cache_;
    std::shared_ptr<mapping::fhir_dicom_mapper> mapper_;
    std::shared_ptr<mwl_storage> storage_;
};

/**
 * @brief MWL storage interface for ServiceRequest handler
 */
class mwl_storage {
public:
    virtual ~mwl_storage() = default;

    virtual bool store(const std::string& id,
                       const mapping::mwl_item& item) = 0;
    [[nodiscard]] virtual std::optional<mapping::mwl_item> get(
        const std::string& id) const = 0;
    virtual bool update(const std::string& id,
                        const mapping::mwl_item& item) = 0;
    virtual bool remove(const std::string& id) = 0;
    [[nodiscard]] virtual std::vector<std::string> keys() const = 0;
};

/**
 * @brief In-memory MWL storage implementation
 */
class in_memory_mwl_storage : public mwl_storage {
    // Thread-safe implementation using std::shared_mutex
};

} // namespace pacs::bridge::fhir
```

### DES-FHIR-005: imaging_study_handler

**추적 대상:** FR-2.2.3, SRS-FHIR-004

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief Handler for FHIR ImagingStudy resource operations (read and search)
 *
 * Supported search parameters: _id, patient, identifier, status
 */
class imaging_study_handler : public resource_handler {
public:
    imaging_study_handler(
        std::shared_ptr<mapping::fhir_dicom_mapper> mapper,
        std::shared_ptr<study_storage> storage);

    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> read(
        const std::string& id) override;

    [[nodiscard]] resource_result<search_result> search(
        const std::map<std::string, std::string>& params,
        const pagination_params& pagination) override;

    [[nodiscard]] std::map<std::string, std::string>
        supported_search_params() const override;
};

} // namespace pacs::bridge::fhir
```

### DES-FHIR-006: subscription_handler & subscription_manager

**추적 대상:** FR-2.2.5, FR-2.3.1, FR-2.3.2, FR-2.3.3

```cpp
namespace pacs::bridge::fhir {

/**
 * @brief Handler for FHIR Subscription resource CRUD and search operations
 *
 * Supported search parameters: _id, status, criteria
 */
class subscription_handler : public resource_handler {
public:
    explicit subscription_handler(
        std::shared_ptr<subscription_manager> manager);

    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> read(
        const std::string& id) override;
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> create(
        std::unique_ptr<fhir_resource> resource) override;
    [[nodiscard]] resource_result<std::unique_ptr<fhir_resource>> update(
        const std::string& id,
        std::unique_ptr<fhir_resource> resource) override;
    [[nodiscard]] resource_result<std::monostate> delete_resource(
        const std::string& id) override;
    [[nodiscard]] resource_result<search_result> search(
        const std::map<std::string, std::string>& params,
        const pagination_params& pagination) override;
};

} // namespace pacs::bridge::fhir
```

---

## 4. 변환 계층 모듈

### 4.1 모듈 개요

**네임스페이스:** `pacs::bridge::mapping`
**목적:** HL7, FHIR, DICOM 프로토콜 간 변환

### DES-TRANS-001: hl7_dicom_mapper

**추적 대상:** FR-3.1.1, FR-3.1.2, FR-3.1.3, FR-3.1.4, FR-3.1.5

```cpp
namespace pacs::bridge::mapping {

/**
 * @brief HL7에서 DICOM MWL로의 매퍼
 *
 * HL7 ORM^O01 메시지를 DICOM Modality Worklist 항목으로 변환.
 */
class hl7_dicom_mapper {
public:
    explicit hl7_dicom_mapper(const mapping_config& config);

    // ═══════════════════════════════════════════════════════════════════
    // ORM → MWL 매핑
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief ORM 메시지를 MWL 데이터셋으로 변환
     * @param orm HL7 ORM^O01 메시지
     * @return DICOM MWL 데이터셋 또는 오류
     *
     * 매핑:
     *   PID-3 → PatientID (0010,0020)
     *   PID-5 → PatientName (0010,0010)
     *   PID-7 → PatientBirthDate (0010,0030)
     *   PID-8 → PatientSex (0010,0040)
     *   ORC-2 → PlacerOrderNumberImagingServiceRequest
     *   ORC-3 → AccessionNumber (0008,0050)
     *   OBR-4 → RequestedProcedureCodeSequence
     *   OBR-7 → ScheduledProcedureStepStartDate/Time
     *   OBR-24 → Modality (0008,0060)
     *   ZDS-1 → StudyInstanceUID (0020,000D)
     */
    [[nodiscard]] Result<pacs::core::dicom_dataset>
        orm_to_mwl(const hl7::hl7_message& orm);

    /**
     * @brief ADT 메시지를 환자 인구통계로 변환
     * @param adt HL7 ADT 메시지
     * @return 환자 인구통계 데이터셋
     */
    [[nodiscard]] Result<pacs::core::dicom_dataset>
        adt_to_patient(const hl7::hl7_message& adt);

    // ═══════════════════════════════════════════════════════════════════
    // 필드 수준 매핑
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 환자 이름 매핑 (HL7 XPN → DICOM PN)
     *
     * HL7 형식: FAMILY^GIVEN^MIDDLE^SUFFIX^PREFIX
     * DICOM 형식: FAMILY^GIVEN MIDDLE^PREFIX^SUFFIX
     */
    [[nodiscard]] static std::string map_patient_name(
        std::string_view hl7_name);

    /**
     * @brief 날짜 매핑 (HL7 → DICOM DA)
     *
     * HL7 형식: YYYYMMDD[HHMM[SS[.S[S[S[S]]]]]][+/-ZZZZ]
     * DICOM 형식: YYYYMMDD
     */
    [[nodiscard]] static std::string map_date(std::string_view hl7_date);

    /**
     * @brief 시간 매핑 (HL7 → DICOM TM)
     *
     * HL7 형식: HHMM[SS[.S[S[S[S]]]]]
     * DICOM 형식: HHMMSS.FFFFFF
     */
    [[nodiscard]] static std::string map_time(std::string_view hl7_time);

    /**
     * @brief 검사 코드 매핑
     *
     * RequestedProcedureCodeSequence 항목 생성
     */
    [[nodiscard]] Result<pacs::core::dicom_dataset>
        map_procedure_code(std::string_view hl7_code);

private:
    mapping_config config_;

    std::string lookup_modality_code(std::string_view procedure_code);
    std::string generate_uid();
};

/**
 * @brief 매핑 설정
 */
struct mapping_config {
    // 모달리티 코드 매핑
    std::map<std::string, std::string> procedure_to_modality;

    // 기관별 설정
    std::string institution_name;
    std::string station_ae_title_prefix;

    // UID 생성
    std::string uid_root;

    // 환자 ID 도메인
    std::string patient_id_issuer;
};

} // namespace pacs::bridge::mapping
```

### DES-TRANS-002: dicom_hl7_mapper

**추적 대상:** FR-3.2.1, FR-3.2.2, FR-3.2.3, FR-3.2.4, FR-3.2.5

```cpp
namespace pacs::bridge::mapping {

/**
 * @brief DICOM에서 HL7로의 매퍼
 *
 * MPPS 이벤트를 HL7 ORM 상태 업데이트 및 ORU 메시지로 변환.
 */
class dicom_hl7_mapper {
public:
    explicit dicom_hl7_mapper(const mapping_config& config);

    // ═══════════════════════════════════════════════════════════════════
    // MPPS → HL7 매핑
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief MPPS IN PROGRESS를 HL7 ORM 상태 업데이트로 변환
     * @param mpps MPPS N-CREATE 데이터셋
     * @return 상태 업데이트가 포함된 HL7 ORM^O01 메시지
     *
     * 매핑:
     *   PerformedProcedureStepStatus → ORC-5 (IP = In Progress)
     *   PerformedStationAETitle → OBR-21
     *   PerformedProcedureStepStartDateTime → OBR-22
     */
    [[nodiscard]] Result<std::string>
        mpps_in_progress_to_orm(const pacs::core::dicom_dataset& mpps);

    /**
     * @brief MPPS COMPLETED를 HL7 ORM 상태 업데이트로 변환
     * @param mpps MPPS N-SET 데이터셋
     * @return 완료 상태가 포함된 HL7 ORM^O01 메시지
     *
     * 매핑:
     *   PerformedProcedureStepStatus → ORC-5 (CM = Complete)
     *   PerformedProcedureStepEndDateTime → OBR-27
     *   PerformedSeriesSequence → (로깅 전용)
     */
    [[nodiscard]] Result<std::string>
        mpps_completed_to_orm(const pacs::core::dicom_dataset& mpps);

    /**
     * @brief MPPS DISCONTINUED를 HL7 ORM 취소로 변환
     * @param mpps DISCONTINUED 상태의 MPPS N-SET 데이터셋
     * @return 취소가 포함된 HL7 ORM^O01 메시지
     */
    [[nodiscard]] Result<std::string>
        mpps_discontinued_to_orm(const pacs::core::dicom_dataset& mpps);

    // ═══════════════════════════════════════════════════════════════════
    // 리포트 → ORU 매핑
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 리포트를 HL7 ORU^R01로 변환
     * @param study 검사 정보
     * @param report 리포트 내용
     * @param status 리포트 상태 (P = Preliminary, F = Final)
     * @return HL7 ORU^R01 메시지
     */
    [[nodiscard]] Result<std::string> report_to_oru(
        const pacs::core::dicom_dataset& study,
        std::string_view report,
        char status);

private:
    mapping_config config_;

    std::string format_datetime(
        std::string_view dicom_date,
        std::string_view dicom_time);
};

/**
 * @brief MPPS 상태에서 HL7 오더 제어/상태로의 매핑
 */
struct mpps_status_mapping {
    static constexpr std::string_view orc_order_control(
        std::string_view mpps_status) {
        if (mpps_status == "IN PROGRESS") return "SC";  // Status Change
        if (mpps_status == "COMPLETED") return "SC";
        if (mpps_status == "DISCONTINUED") return "CA"; // Cancel
        return "SC";
    }

    static constexpr std::string_view orc_order_status(
        std::string_view mpps_status) {
        if (mpps_status == "IN PROGRESS") return "IP";
        if (mpps_status == "COMPLETED") return "CM";
        if (mpps_status == "DISCONTINUED") return "CA";
        return "";
    }
};

} // namespace pacs::bridge::mapping
```

### DES-TRANS-003: fhir_dicom_mapper

**추적 대상:** FR-2.2.2, FR-2.2.3
**상태:** 구현 완료 ([Issue #35](https://github.com/kcenon/pacs_bridge/issues/35))
**헤더:** `include/pacs/bridge/mapping/fhir_dicom_mapper.h`
**소스:** `src/mapping/fhir_dicom_mapper.cpp`
**테스트:** `tests/fhir_dicom_mapper_test.cpp` (50개 테스트)

```cpp
namespace pacs::bridge::mapping {

/**
 * @brief FHIR-DICOM 양방향 매퍼
 *
 * FHIR R4 리소스와 DICOM 데이터 구조 간의 양방향 매핑을 제공합니다.
 * MWL(Modality Worklist) 및 검사 쿼리를 지원합니다.
 *
 * 지원 매핑:
 *   - FHIR ServiceRequest -> DICOM MWL 예약 프로시저 단계
 *   - DICOM Study -> FHIR ImagingStudy
 *   - FHIR Patient <-> DICOM Patient (양방향)
 *
 * 기능:
 *   - LOINC에서 DICOM 프로시저 코드 변환
 *   - SNOMED에서 DICOM 신체 부위 코드 변환
 *   - 자동 UID 생성
 *   - 날짜/시간 형식 변환 (FHIR <-> DICOM)
 *   - 우선순위 매핑 (routine/urgent/stat <-> MEDIUM/HIGH/STAT)
 */
class fhir_dicom_mapper {
public:
    using patient_lookup_function =
        std::function<std::expected<dicom_patient, fhir_dicom_error>(
            const std::string&)>;

    fhir_dicom_mapper();
    explicit fhir_dicom_mapper(const fhir_dicom_mapper_config& config);

    // ServiceRequest를 MWL로 변환
    [[nodiscard]] std::expected<mwl_item, fhir_dicom_error>
    service_request_to_mwl(const fhir_service_request& request,
                           const dicom_patient& patient) const;

    // DICOM Study를 ImagingStudy로 변환
    [[nodiscard]] std::expected<fhir_imaging_study, fhir_dicom_error>
    study_to_imaging_study(
        const dicom_study& study,
        const std::optional<std::string>& patient_reference = std::nullopt) const;

    // 환자 매핑 (양방향)
    [[nodiscard]] std::expected<std::unique_ptr<fhir::patient_resource>, fhir_dicom_error>
    dicom_to_fhir_patient(const dicom_patient& dicom_patient) const;

    [[nodiscard]] std::expected<dicom_patient, fhir_dicom_error>
    fhir_to_dicom_patient(const fhir::patient_resource& patient) const;

    // 코드 시스템 변환
    [[nodiscard]] std::optional<fhir_coding> loinc_to_dicom(const std::string& loinc_code) const;
    [[nodiscard]] std::optional<fhir_coding> snomed_to_dicom(const std::string& snomed_code) const;

    // 유틸리티 함수
    [[nodiscard]] std::string generate_uid(const std::string& suffix = "") const;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::mapping
```

#### FHIR에서 DICOM으로의 필드 매핑

**ServiceRequest → DICOM MWL:**

| FHIR 요소 | DICOM 태그 | 설명 |
|-----------|-----------|------|
| subject.reference | PatientID (0010,0020) | 환자 식별자 |
| code.coding[0].code | (0008,0100) CodeValue | 프로시저 코드 |
| code.coding[0].display | (0008,0104) CodeMeaning | 프로시저 설명 |
| occurrenceDateTime | (0040,0002/0003) 예약 시작일/시간 | 예약 일시 |
| performer[0].reference | (0040,0010) ScheduledStationAETitle | 대상 장비 |
| priority | (0040,1003) RequestedProcedurePriority | 주문 우선순위 |

**DICOM Study → ImagingStudy:**

| DICOM 태그 | FHIR 요소 | 설명 |
|-----------|-----------|------|
| (0020,000D) StudyInstanceUID | identifier[0].value | 검사 고유 ID |
| (0008,0020/0030) StudyDate/Time | started | 검사 시작 시간 |
| (0008,0050) AccessionNumber | identifier[1].value | 접수 번호 |
| (0008,1030) StudyDescription | description | 검사 설명 |

#### 우선순위 매핑

| FHIR 우선순위 | DICOM 우선순위 |
|---------------|----------------|
| stat | STAT |
| urgent | HIGH |
| routine | MEDIUM |

---

## 5. 메시지 라우팅 모듈

### 5.1 모듈 개요

**네임스페이스:** `pacs::bridge::router`
**목적:** 게이트웨이 간 메시지 라우팅 및 메시지 큐잉 처리

### DES-ROUTE-001: message_router

**추적 대상:** FR-4.1.1, FR-4.1.2, FR-4.1.3, FR-4.2.1, FR-4.2.2

```cpp
namespace pacs::bridge::router {

/**
 * @brief 라우팅 규칙
 */
struct routing_rule {
    std::string name;
    std::string message_type_pattern;  // 예: "ADT^A*", "ORM^O01"
    std::string source_pattern;        // 예: "HIS_*"
    std::string destination;           // 핸들러 이름 또는 엔드포인트
    int priority = 0;                  // 높을수록 우선순위 높음
};

/**
 * @brief 메시지 라우터
 *
 * 규칙에 따라 수신 메시지를 적절한 핸들러로 라우팅.
 */
class message_router {
public:
    explicit message_router(const std::vector<routing_rule>& rules);

    // ═══════════════════════════════════════════════════════════════════
    // 핸들러 등록
    // ═══════════════════════════════════════════════════════════════════

    using handler_fn = std::function<Result<void>(const hl7::hl7_message&)>;

    /**
     * @brief 메시지 핸들러 등록
     * @param name 핸들러 이름 (라우팅 규칙에서 참조)
     * @param handler 핸들러 함수
     */
    void register_handler(std::string_view name, handler_fn handler);

    // ═══════════════════════════════════════════════════════════════════
    // 라우팅
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 수신 메시지 라우팅
     * @param message 라우팅할 HL7 메시지
     * @return 핸들러 실행 결과
     */
    [[nodiscard]] Result<void> route(const hl7::hl7_message& message);

    /**
     * @brief 메시지에 대한 일치 규칙 조회
     * @param message HL7 메시지
     * @return 일치하는 규칙 또는 nullptr
     */
    [[nodiscard]] const routing_rule* find_rule(
        const hl7::hl7_message& message) const;

private:
    std::vector<routing_rule> rules_;
    std::map<std::string, handler_fn> handlers_;

    bool matches_pattern(std::string_view value, std::string_view pattern);
};

} // namespace pacs::bridge::router
```

### DES-ROUTE-002: queue_manager

**추적 대상:** FR-4.3.1, FR-4.3.2, FR-4.3.3, FR-4.3.4

```cpp
namespace pacs::bridge::router {

/**
 * @brief 큐에 저장된 메시지
 */
struct queued_message {
    std::string id;
    std::string destination;
    std::string payload;
    int priority = 0;
    std::chrono::system_clock::time_point created;
    std::chrono::system_clock::time_point next_attempt;
    int attempt_count = 0;
    std::string last_error;
};

/**
 * @brief 큐 설정
 */
struct queue_config {
    std::string database_path = "queue.db";
    size_t max_queue_size = 50000;
    size_t max_retry_count = 5;
    std::chrono::seconds initial_retry_delay{5};
    double retry_backoff_multiplier = 2.0;
    std::chrono::seconds max_retry_delay{300};
    std::chrono::hours message_ttl{24};

    // 선택적 IExecutor - worker/cleanup 태스크 실행용
    // nullptr일 경우 내부 std::thread 사용 (standalone 모드)
    std::shared_ptr<kcenon::common::interfaces::IExecutor> executor;
};

/**
 * @brief 영속적 메시지 큐 관리자
 */
class queue_manager {
public:
    explicit queue_manager(const queue_config& config);
    ~queue_manager();

    // ═══════════════════════════════════════════════════════════════════
    // 큐 연산
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 전달을 위한 메시지 큐잉
     * @param destination 목적지 식별자
     * @param payload 메시지 페이로드
     * @param priority 메시지 우선순위 (높을수록 긴급)
     * @return 메시지 ID 또는 큐 가득 찬 경우 오류
     */
    [[nodiscard]] Result<std::string> enqueue(
        std::string_view destination,
        std::string_view payload,
        int priority = 0);

    /**
     * @brief 전달을 위한 다음 메시지 디큐
     * @param destination 디큐할 목적지
     * @return 메시지 또는 큐 비어있는 경우 nullopt
     */
    [[nodiscard]] std::optional<queued_message> dequeue(
        std::string_view destination);

    /**
     * @brief 메시지 성공적 전달 표시
     */
    Result<void> ack(std::string_view message_id);

    /**
     * @brief 메시지 실패 표시 (나중에 재시도)
     * @param message_id 메시지 ID
     * @param error 오류 설명
     */
    Result<void> nack(std::string_view message_id, std::string_view error);

    /**
     * @brief 메시지 영구 실패 (더 이상 재시도 안 함)
     */
    Result<void> dead_letter(std::string_view message_id,
                             std::string_view reason);

    // ═══════════════════════════════════════════════════════════════════
    // 큐 상태
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 큐 깊이 조회
     */
    [[nodiscard]] size_t queue_depth(std::string_view destination) const;

    /**
     * @brief 전체 대기 메시지 수 조회
     */
    [[nodiscard]] size_t total_pending() const;

    /**
     * @brief Dead letter 수 조회
     */
    [[nodiscard]] size_t dead_letter_count() const;

    // ═══════════════════════════════════════════════════════════════════
    // 백그라운드 처리
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 백그라운드 전달 워커 시작
     * @param sender 메시지 송신 함수
     */
    void start_workers(
        std::function<Result<void>(const queued_message&)> sender);

    /**
     * @brief 백그라운드 워커 중지
     */
    void stop_workers();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::router
```

### DES-ROUTE-003: outbound_router

**추적 대상:** FR-4.2.1, FR-4.2.2, FR-4.2.3, FR-4.2.4

**구현 상태:** ✅ 구현 완료 (Issue #28)

```cpp
namespace pacs::bridge::router {

/**
 * @brief Outbound destination configuration
 */
struct outbound_destination {
    std::string name;           // Unique identifier
    std::string host;           // Target hostname
    uint16_t port;              // Target port
    std::vector<std::string> message_types;  // e.g., {"ORM^O01", "ORU^R01"}
    int priority = 100;         // Lower = higher priority
    bool enabled = true;
    size_t retry_count = 3;
    std::chrono::milliseconds retry_delay{1000};
    std::chrono::seconds health_check_interval{30};
};

/**
 * @brief Delivery result
 */
struct delivery_result {
    bool success;
    std::string destination_name;
    std::chrono::milliseconds round_trip_time;
    size_t retry_count;
    size_t failover_count;
};

/**
 * @brief Outbound message router
 *
 * Routes generated HL7 messages to configured destinations
 * with failover support and health checking.
 *
 * Features:
 *   - Message type-based destination selection
 *   - Priority-based routing with failover
 *   - Health checking for destinations
 *   - Async delivery with queue support
 *   - Connection pool integration
 */
class outbound_router {
public:
    explicit outbound_router(const outbound_router_config& config);
    ~outbound_router();

    // ═══════════════════════════════════════════════════════════════════
    // Lifecycle
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief Start the router
     */
    [[nodiscard]] std::expected<void, outbound_error> start();

    /**
     * @brief Stop the router
     */
    void stop();

    // ═══════════════════════════════════════════════════════════════════
    // Message Routing
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief Route message to appropriate destination(s)
     * @param message HL7 message to route
     * @return Delivery result or error
     */
    [[nodiscard]] std::expected<delivery_result, outbound_error>
    route(const hl7::hl7_message& message);

    /**
     * @brief Get destinations for message type
     * @param message_type Message type (e.g., "ORM^O01")
     * @return Destination names in priority order
     */
    [[nodiscard]] std::vector<std::string>
    get_destinations(std::string_view message_type) const;

    // ═══════════════════════════════════════════════════════════════════
    // Health Management
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief Get health status of destination
     */
    [[nodiscard]] destination_health
    get_destination_health(std::string_view name) const;

    /**
     * @brief Set health status change callback
     */
    void set_health_callback(health_callback callback);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::router
```

#### 페일오버 라우팅

`outbound_router`는 우선순위 기반 페일오버를 구현합니다:

1. **대상 선택**: 가장 높은 우선순위(가장 낮은 숫자) 대상으로 먼저 라우팅
2. **헬스 체크**: 비정상(unavailable)으로 표시된 대상 건너뛰기
3. **페일오버**: 전송 실패 시 다음 우선순위 대상 자동 시도
4. **복구**: 주기적 헬스 체크를 통해 정상 복구된 대상 재활성화

**설정 예시:**
```yaml
outbound:
  - name: "RIS_PRIMARY"
    host: "ris1.hospital.local"
    port: 2576
    message_types: ["ORM^O01", "ORU^R01"]
    priority: 1

  - name: "RIS_BACKUP"
    host: "ris2.hospital.local"
    port: 2576
    message_types: ["ORM^O01", "ORU^R01"]
    priority: 2  # 페일오버 대상
```

### DES-ROUTE-004: reliable_outbound_sender

**추적 대상:** FR-4.3.1, FR-4.3.2, FR-4.3.3, FR-4.2.1, FR-4.2.2

**이슈 참조:** [#174](https://github.com/kcenon/pacs_bridge/issues/174)

```cpp
namespace pacs::bridge::router {

/**
 * @brief Configuration for reliable outbound sender
 */
struct reliable_sender_config {
    queue_config queue;                    ///< Queue manager configuration
    outbound_router_config router;         ///< Outbound router configuration
    bool auto_start_workers = true;        ///< Start workers on start()
};

/**
 * @brief Request to enqueue a message for reliable delivery
 */
struct enqueue_request {
    std::string destination;       ///< Target destination identifier
    std::string payload;           ///< Message payload (HL7 content)
    std::string correlation_id;    ///< End-to-end tracking ID
    std::string message_type;      ///< Message type (e.g., "ORM^O01")
    int priority = 0;              ///< Priority (lower = higher)
};

/**
 * @brief Reliable outbound message sender with persistence and retry
 *
 * Integrates queue_manager (persistence/retry/DLQ) with outbound_router
 * (destination selection + MLLP send) to provide guaranteed delivery
 * semantics for outbound HL7 messages.
 *
 * Features:
 *   - SQLite-backed persistent queue
 *   - Automatic retry with exponential backoff
 *   - Dead letter queue for failed messages
 *   - Crash recovery support
 *   - Health-aware destination selection with failover
 */
class reliable_outbound_sender {
public:
    explicit reliable_outbound_sender(const reliable_sender_config& config);
    ~reliable_outbound_sender();

    // ═══════════════════════════════════════════════════════════════════
    // Lifecycle
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<void, reliable_sender_error> start();
    void stop();
    [[nodiscard]] bool is_running() const noexcept;

    // ═══════════════════════════════════════════════════════════════════
    // Message Enqueueing
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<std::string, reliable_sender_error>
    enqueue(const enqueue_request& request);

    [[nodiscard]] std::expected<std::string, reliable_sender_error>
    enqueue(std::string_view destination,
            std::string_view payload,
            int priority = 0,
            std::string_view correlation_id = "",
            std::string_view message_type = "");

    // ═══════════════════════════════════════════════════════════════════
    // Destination Management
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<void, reliable_sender_error>
    add_destination(const outbound_destination& destination);
    bool remove_destination(std::string_view name);
    [[nodiscard]] std::vector<outbound_destination> destinations() const;

    // ═══════════════════════════════════════════════════════════════════
    // Queue Inspection & Dead Letter Queue
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] size_t queue_depth() const;
    [[nodiscard]] std::vector<dead_letter_entry> get_dead_letters(
        size_t limit = 100, size_t offset = 0) const;
    [[nodiscard]] std::expected<void, reliable_sender_error>
    retry_dead_letter(std::string_view message_id);

    // ═══════════════════════════════════════════════════════════════════
    // Statistics & Callbacks
    // ═══════════════════════════════════════════════════════════════════

    [[nodiscard]] reliable_sender_statistics get_statistics() const;
    void set_delivery_callback(delivery_callback callback);
    void set_dead_letter_callback(dead_letter_callback callback);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::router
```

---

## 6. pacs_system 어댑터 모듈

### 6.1 모듈 개요

**네임스페이스:** `pacs::bridge::pacs_adapter`
**목적:** DICOM 서비스를 위한 pacs_system 통합

### DES-PACS-001: mwl_client

**추적 대상:** IR-1 (worklist_scp), FR-3.1

```cpp
namespace pacs::bridge::pacs_adapter {

/**
 * @brief MWL 클라이언트 설정
 */
struct mwl_client_config {
    std::string pacs_host = "localhost";
    uint16_t pacs_port = 11112;
    std::string our_ae_title = "PACS_BRIDGE";
    std::string pacs_ae_title = "PACS_SCP";
    std::chrono::seconds timeout{30};
};

/**
 * @brief Modality Worklist 클라이언트
 *
 * pacs_system에서 MWL 항목 관리.
 */
class mwl_client {
public:
    explicit mwl_client(const mwl_client_config& config);
    ~mwl_client();

    // ═══════════════════════════════════════════════════════════════════
    // MWL 연산
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 새 워크리스트 항목 추가
     * @param mwl_item MWL 데이터셋 (HL7 ORM 매핑에서)
     */
    [[nodiscard]] Result<void> add_entry(
        const pacs::core::dicom_dataset& mwl_item);

    /**
     * @brief 기존 워크리스트 항목 업데이트
     * @param accession_number 업데이트할 Accession 번호
     * @param updates 업데이트할 필드
     */
    [[nodiscard]] Result<void> update_entry(
        std::string_view accession_number,
        const pacs::core::dicom_dataset& updates);

    /**
     * @brief 워크리스트 항목 취소 (제거)
     * @param accession_number 취소할 Accession 번호
     */
    [[nodiscard]] Result<void> cancel_entry(std::string_view accession_number);

    /**
     * @brief 워크리스트 항목 조회
     * @param query 쿼리 키
     * @return 일치하는 항목
     */
    [[nodiscard]] Result<std::vector<pacs::core::dicom_dataset>> query(
        const pacs::core::dicom_dataset& query);

    /**
     * @brief 항목 존재 여부 확인
     */
    [[nodiscard]] bool exists(std::string_view accession_number);

private:
    mwl_client_config config_;
    // 내부적으로 pacs::services::worklist_scp 사용
};

} // namespace pacs::bridge::pacs_adapter
```

### DES-PACS-002: mpps_handler

**추적 대상:** IR-1 (mpps_scp), FR-3.2

```cpp
namespace pacs::bridge::pacs_adapter {

/**
 * @brief MPPS 이벤트 타입
 */
enum class mpps_event {
    in_progress,   // 검사 진행 중
    completed,     // 검사 완료
    discontinued   // 검사 중단
};

/**
 * @brief MPPS 이벤트 콜백
 */
using mpps_callback = std::function<void(
    mpps_event event,
    const pacs::core::dicom_dataset& mpps)>;

/**
 * @brief MPPS 핸들러
 *
 * pacs_system에서 MPPS 알림을 수신하여 HL7로 전달.
 */
class mpps_handler {
public:
    explicit mpps_handler(const mpps_callback& callback);

    /**
     * @brief pacs_system MPPS SCP에 등록
     * @param mpps_scp pacs_system MPPS SCP 참조
     */
    void register_with_pacs(pacs::services::mpps_scp& mpps_scp);

    /**
     * @brief 수신 MPPS N-CREATE 처리
     */
    void on_n_create(const pacs::core::dicom_dataset& mpps);

    /**
     * @brief 수신 MPPS N-SET 처리
     */
    void on_n_set(const pacs::core::dicom_dataset& mpps);

private:
    mpps_callback callback_;
};

} // namespace pacs::bridge::pacs_adapter
```

### DES-PACS-003: patient_cache

**추적 대상:** FR-4.1.1

```cpp
namespace pacs::bridge::pacs_adapter {

/**
 * @brief 환자 캐시 설정
 */
struct patient_cache_config {
    size_t max_entries = 10000;
    std::chrono::seconds ttl{3600};  // 기본값 1시간
    bool evict_on_full = true;
};

/**
 * @brief 환자 인구통계
 */
struct patient_info {
    std::string patient_id;
    std::string patient_name;
    std::string birth_date;
    std::string sex;
    std::string issuer;
    std::chrono::system_clock::time_point cached_at;
};

/**
 * @brief 인메모리 환자 캐시
 *
 * 빠른 조회를 위해 ADT 메시지의 환자 인구통계를 캐시.
 * 읽기-쓰기 잠금을 통한 스레드 안전.
 */
class patient_cache {
public:
    explicit patient_cache(const patient_cache_config& config);

    // ═══════════════════════════════════════════════════════════════════
    // 캐시 연산
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 환자 추가 또는 업데이트
     * @param patient 환자 정보
     */
    void put(const patient_info& patient);

    /**
     * @brief ID로 환자 조회
     * @param patient_id 환자 ID
     * @return 환자 정보 또는 찾지 못하거나/만료된 경우 nullopt
     */
    [[nodiscard]] std::optional<patient_info> get(
        std::string_view patient_id) const;

    /**
     * @brief 캐시에서 환자 제거
     */
    void remove(std::string_view patient_id);

    /**
     * @brief 모든 항목 삭제
     */
    void clear();

    // ═══════════════════════════════════════════════════════════════════
    // 상태
    // ═══════════════════════════════════════════════════════════════════

    /**
     * @brief 캐시 크기 조회
     */
    [[nodiscard]] size_t size() const noexcept;

    /**
     * @brief 히트율 조회
     */
    [[nodiscard]] double hit_rate() const noexcept;

    /**
     * @brief 캐시 통계 조회
     */
    struct statistics {
        size_t entries;     // 항목 수
        size_t hits;        // 히트 수
        size_t misses;      // 미스 수
        size_t evictions;   // 퇴거 수
    };
    [[nodiscard]] statistics get_statistics() const;

private:
    patient_cache_config config_;
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, patient_info> cache_;
    std::list<std::string> lru_order_;  // LRU 퇴거용

    mutable size_t hits_ = 0;
    mutable size_t misses_ = 0;
    size_t evictions_ = 0;

    void evict_if_needed();
    void touch(std::string_view patient_id);
};

} // namespace pacs::bridge::pacs_adapter
```

---

## 7. 설정 모듈

### DES-CFG-001: bridge_config

**추적 대상:** FR-5.1, FR-5.2

```cpp
namespace pacs::bridge::config {

/**
 * @brief 전체 브릿지 설정
 */
struct bridge_config {
    // ═══════════════════════════════════════════════════════════════════
    // 서버 식별
    // ═══════════════════════════════════════════════════════════════════

    std::string name = "PACS_BRIDGE";

    // ═══════════════════════════════════════════════════════════════════
    // HL7 게이트웨이
    // ═══════════════════════════════════════════════════════════════════

    struct hl7_config {
        mllp::mllp_server_config listener;
        std::vector<mllp::mllp_client_config> outbound_destinations;
    } hl7;

    // ═══════════════════════════════════════════════════════════════════
    // FHIR 게이트웨이
    // ═══════════════════════════════════════════════════════════════════

    struct fhir_config {
        bool enabled = false;
        fhir::fhir_server_config server;
    } fhir;

    // ═══════════════════════════════════════════════════════════════════
    // pacs_system 연결
    // ═══════════════════════════════════════════════════════════════════

    struct pacs_config {
        std::string host = "localhost";
        uint16_t port = 11112;
        std::string ae_title = "PACS_BRIDGE";
        std::string called_ae = "PACS_SCP";
    } pacs;

    // ═══════════════════════════════════════════════════════════════════
    // 매핑 설정
    // ═══════════════════════════════════════════════════════════════════

    mapping::mapping_config mapping;

    // ═══════════════════════════════════════════════════════════════════
    // 라우팅 설정
    // ═══════════════════════════════════════════════════════════════════

    std::vector<router::routing_rule> routing_rules;

    // ═══════════════════════════════════════════════════════════════════
    // 큐 설정
    // ═══════════════════════════════════════════════════════════════════

    router::queue_config queue;

    // ═══════════════════════════════════════════════════════════════════
    // 캐시 설정
    // ═══════════════════════════════════════════════════════════════════

    pacs_adapter::patient_cache_config patient_cache;

    // ═══════════════════════════════════════════════════════════════════
    // 로깅 설정
    // ═══════════════════════════════════════════════════════════════════

    struct logging_config {
        std::string level = "INFO";
        std::string format = "json";
        std::string file;
        std::string audit_file;
    } logging;
};

/**
 * @brief 설정 로더
 */
class config_loader {
public:
    /**
     * @brief YAML 파일에서 설정 로드
     */
    [[nodiscard]] static Result<bridge_config> load_yaml(
        const std::filesystem::path& path);

    /**
     * @brief JSON 파일에서 설정 로드
     */
    [[nodiscard]] static Result<bridge_config> load_json(
        const std::filesystem::path& path);

    /**
     * @brief 설정 검증
     */
    [[nodiscard]] static Result<void> validate(const bridge_config& config);

    /**
     * @brief 설정을 파일로 저장
     */
    [[nodiscard]] static Result<void> save_yaml(
        const bridge_config& config,
        const std::filesystem::path& path);
};

} // namespace pacs::bridge::config
```

---

## 8. 통합 모듈

### DES-INT-001: network_adapter

**추적 대상:** IR-2 (network_system)

```cpp
namespace pacs::bridge::integration {

/**
 * @brief 네트워크 시스템 어댑터
 *
 * TCP/TLS 연산을 위한 network_system 래핑.
 */
class network_adapter {
public:
    /**
     * @brief TCP 서버 생성
     */
    [[nodiscard]] static std::unique_ptr<network_system::tcp_server>
        create_tcp_server(uint16_t port, size_t max_connections);

    /**
     * @brief TCP 클라이언트 연결 생성
     */
    [[nodiscard]] static Result<network_system::tcp_socket>
        connect(const std::string& host, uint16_t port,
                std::chrono::milliseconds timeout);

    /**
     * @brief TLS 컨텍스트 설정
     */
    static void configure_tls(
        network_system::tls_context& ctx,
        const std::filesystem::path& cert_path,
        const std::filesystem::path& key_path);
};

} // namespace pacs::bridge::integration
```

### DES-INT-002: thread_adapter

**추적 대상:** IR-2 (thread_system)

```cpp
namespace pacs::bridge::integration {

/**
 * @brief 스레드 시스템 어댑터
 *
 * 비동기 처리를 위한 워커 풀 제공.
 */
class thread_adapter {
public:
    /**
     * @brief 공유 IO 스레드 풀 가져오기
     */
    [[nodiscard]] static thread_system::thread_pool& get_io_pool();

    /**
     * @brief 메시지 처리 풀 가져오기
     */
    [[nodiscard]] static thread_system::thread_pool& get_worker_pool();

    /**
     * @brief 비동기 작업 제출
     */
    template<typename F>
    [[nodiscard]] static auto submit(F&& job);

    /**
     * @brief 지연 작업 스케줄링
     */
    template<typename F>
    static void schedule(F&& job, std::chrono::milliseconds delay);
};

} // namespace pacs::bridge::integration
```

### DES-INT-003: logger_adapter

**추적 대상:** IR-2 (logger_system)

```cpp
namespace pacs::bridge::integration {

/**
 * @brief 로거 시스템 어댑터
 *
 * 브릿지 연산을 위한 구조화된 로깅 제공.
 */
class logger_adapter {
public:
    /**
     * @brief HL7 메시지 로깅
     */
    static void log_message(
        const hl7::hl7_message& message,
        std::string_view direction); // "IN" 또는 "OUT"

    /**
     * @brief 감사 이벤트 로깅
     */
    static void log_audit(
        std::string_view event_type,
        std::string_view patient_id,
        std::string_view details);

    /**
     * @brief 오류 로깅
     */
    static void log_error(
        std::string_view component,
        int error_code,
        std::string_view message);

    /**
     * @brief 컴포넌트 로거 가져오기
     */
    [[nodiscard]] static logger_system::logger& get_logger(
        std::string_view component);
};

} // namespace pacs::bridge::integration
```

### DES-INT-004: executor_adapter

**추적 대상:** IR-2 (common_system), Issue #198, Issue #210, Issue #228

```cpp
namespace pacs::bridge::integration {

/**
 * @brief IExecutor 어댑터 구현
 *
 * common_system의 IExecutor 인터페이스와 pacs_bridge의 스레드 인프라를
 * 연결하는 어댑터를 제공합니다. 워크플로우 모듈이 기존 스레드 풀 구현을
 * 활용하면서 표준화된 IExecutor 인터페이스를 사용할 수 있게 합니다.
 *
 * 통합된 컴포넌트 (Issue #208, #228):
 * - config_manager: 파일 감시자가 주기적 검사에 IExecutor 사용
 * - batch_exporter: 내보내기 루프가 작업 스케줄링에 IExecutor 사용
 * - mpps_hl7_workflow: 비동기 처리를 위해 워커 태스크에 IExecutor 사용
 * - hl7_message_bus: 메시지 처리를 위한 선택적 IExecutor
 * - messaging_backend: 메시지 버스 생성을 위한 IExecutor 팩토리 지원
 *
 * @see https://github.com/kcenon/pacs_bridge/issues/198
 * @see https://github.com/kcenon/pacs_bridge/issues/210
 * @see https://github.com/kcenon/pacs_bridge/issues/228
 */

/**
 * @class lambda_job
 * @brief 호출 가능한 객체를 래핑하는 IJob 구현
 */
class lambda_job : public kcenon::common::interfaces::IJob {
public:
    explicit lambda_job(
        std::function<kcenon::common::VoidResult()> func,
        std::string name = "lambda_job",
        int priority = 0);

    kcenon::common::VoidResult execute() override;
    [[nodiscard]] std::string get_name() const override;
    [[nodiscard]] int get_priority() const override;
};

/**
 * @class simple_executor
 * @brief 내부 스레드 풀을 가진 경량 IExecutor 구현
 *
 * 스레드 안전성 (Issue #229):
 * - 모든 public 메서드는 스레드-안전합니다
 * - shutdown()은 compare_exchange_strong을 사용하여 동시 종료 충돌 방지
 * - 여러 스레드에서 동시에 shutdown() 호출 시 안전
 */
class simple_executor : public kcenon::common::interfaces::IExecutor {
public:
    explicit simple_executor(std::size_t worker_count = std::thread::hardware_concurrency());

    [[nodiscard]] kcenon::common::Result<std::future<void>> execute(
        std::unique_ptr<kcenon::common::interfaces::IJob>&& job) override;

    [[nodiscard]] kcenon::common::Result<std::future<void>> execute_delayed(
        std::unique_ptr<kcenon::common::interfaces::IJob>&& job,
        std::chrono::milliseconds delay) override;

    [[nodiscard]] std::size_t worker_count() const override;
    [[nodiscard]] bool is_running() const override;
    [[nodiscard]] std::size_t pending_tasks() const override;

    /**
     * @brief Executor 종료
     *
     * 스레드-안전: atomic compare_exchange_strong을 사용하여
     * 하나의 스레드만 종료를 수행하도록 보장, double-join 충돌 방지
     *
     * @param wait_for_completion true면 대기 중인 작업 완료까지 대기
     */
    void shutdown(bool wait_for_completion = true) override;
};

/**
 * @class thread_pool_executor_adapter
 * @brief kcenon::thread::thread_pool을 사용하는 IExecutor 구현
 */
class thread_pool_executor_adapter : public kcenon::common::interfaces::IExecutor {
public:
    explicit thread_pool_executor_adapter(
        std::shared_ptr<kcenon::thread::thread_pool> pool);

    // ... IExecutor 인터페이스 구현
};

/**
 * @brief 워커 수로 executor를 생성하는 팩토리 함수
 */
[[nodiscard]] std::shared_ptr<kcenon::common::interfaces::IExecutor>
make_executor(std::size_t worker_count = std::thread::hardware_concurrency());

/**
 * @brief 기존 스레드 풀에서 executor를 생성하는 팩토리 함수
 */
[[nodiscard]] std::shared_ptr<kcenon::common::interfaces::IExecutor>
make_executor(std::shared_ptr<kcenon::thread::thread_pool> pool);

} // namespace pacs::bridge::integration
```

---

## 9. 모니터링 모듈

### 9.1 모듈 개요

**네임스페이스:** `pacs::bridge::monitoring`
**목적:** 로드 밸런서 연동 및 운영 모니터링을 위한 헬스 체크 엔드포인트 제공

```
┌────────────────────────────────────────────────────────────────────────────┐
│                           모니터링 모듈 (Monitoring)                        │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌─────────────────────────────────────────────────────────────────────┐  │
│   │                       health_server                                  │  │
│   │                                                                      │  │
│   │  GET /health/live   → liveness_result   → 200/503                   │  │
│   │  GET /health/ready  → readiness_result  → 200/503                   │  │
│   │  GET /health/deep   → deep_health_result → 200/503                  │  │
│   └─────────────────────────────────────────────────────────────────────┘  │
│                                      ▲                                      │
│                                      │                                      │
│   ┌──────────────────────────────────┴───────────────────────────────────┐ │
│   │                        health_checker                                 │ │
│   │                                                                       │ │
│   │  ┌──────────────┐ ┌──────────────┐ ┌──────────────┐ ┌──────────────┐ │ │
│   │  │mllp_server   │ │pacs_system   │ │message_queue │ │memory_check  │ │ │
│   │  │    _check    │ │    _check    │ │    _check    │ │              │ │ │
│   │  └──────────────┘ └──────────────┘ └──────────────┘ └──────────────┘ │ │
│   └──────────────────────────────────────────────────────────────────────┘ │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### DES-MON-001: health_types

**추적 대상:** NFR-2.1, NFR-2.3, NFR-2.4

```cpp
namespace pacs::bridge::monitoring {

/**
 * @brief Health status enumeration
 */
enum class health_status {
    healthy,   // Component is fully operational (UP)
    degraded,  // Operational but with warnings (DEGRADED)
    unhealthy  // Not operational (DOWN)
};

/**
 * @brief Health check error codes (-980 to -989)
 */
enum class health_error : int {
    timeout = -980,
    component_unavailable = -981,
    threshold_exceeded = -982,
    invalid_configuration = -983,
    not_initialized = -984,
    serialization_failed = -985
};

/**
 * @brief Component health information
 */
struct component_health {
    std::string name;
    health_status status;
    std::optional<int64_t> response_time_ms;
    std::optional<std::string> details;
    std::map<std::string, std::string> metrics;
};

/**
 * @brief Liveness check result (K8s livenessProbe)
 */
struct liveness_result {
    health_status status;
    std::chrono::system_clock::time_point timestamp;
};

/**
 * @brief Readiness check result (K8s readinessProbe)
 */
struct readiness_result {
    health_status status;
    std::chrono::system_clock::time_point timestamp;
    std::map<std::string, health_status> components;
};

/**
 * @brief Deep health check result
 */
struct deep_health_result {
    health_status status;
    std::chrono::system_clock::time_point timestamp;
    std::vector<component_health> components;
    std::optional<std::string> message;
};

/**
 * @brief Health check configuration
 */
struct health_config {
    bool enabled = true;
    uint16_t port = 8081;
    std::string base_path = "/health";
    health_thresholds thresholds;
};

} // namespace pacs::bridge::monitoring
```

### DES-MON-002: health_checker

**추적 대상:** NFR-2.1, NFR-2.3

```cpp
namespace pacs::bridge::monitoring {

/**
 * @brief Interface for component health checks
 */
class component_check {
public:
    virtual ~component_check() = default;

    [[nodiscard]] virtual std::string name() const = 0;
    [[nodiscard]] virtual component_health check(
        std::chrono::milliseconds timeout) = 0;
    [[nodiscard]] virtual bool is_critical() const noexcept { return true; }
};

/**
 * @brief Central health checker
 *
 * Coordinates health checks across all registered components.
 * Thread-safe: All public methods are thread-safe.
 */
class health_checker {
public:
    explicit health_checker(const health_config& config);

    // ═══════════════════════════════════════════════════════════════════════
    // Component Registration
    // ═══════════════════════════════════════════════════════════════════════

    void register_check(std::unique_ptr<component_check> check);
    void register_check(
        std::string name,
        std::function<component_health(std::chrono::milliseconds)> check_fn,
        bool critical = true);
    bool unregister_check(std::string_view name);

    // ═══════════════════════════════════════════════════════════════════════
    // Health Check Operations
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] liveness_result check_liveness() const;
    [[nodiscard]] readiness_result check_readiness() const;
    [[nodiscard]] deep_health_result check_deep() const;
    [[nodiscard]] std::optional<component_health> check_component(
        std::string_view name) const;
};

} // namespace pacs::bridge::monitoring
```

### DES-MON-003: health_server

**추적 대상:** NFR-2.1, NFR-2.4

```cpp
namespace pacs::bridge::monitoring {

/**
 * @brief HTTP server for health check endpoints
 *
 * Endpoints:
 *   GET /health/live  - Liveness check (100ms response)
 *   GET /health/ready - Readiness check (component status)
 *   GET /health/deep  - Deep health with metrics
 */
class health_server {
public:
    struct config {
        uint16_t port = 8081;
        std::string base_path = "/health";
        std::string bind_address = "0.0.0.0";
        int connection_timeout_seconds = 30;
        size_t max_connections = 100;
        // Optional IExecutor for thread management (see #207)
        // When provided, uses executor for accept and handler threads
        // When nullptr, uses internal std::thread
        std::shared_ptr<IExecutor> executor = nullptr;
    };

    health_server(health_checker& checker, const config& cfg = {});

    // ═══════════════════════════════════════════════════════════════════════
    // Server Lifecycle
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] bool start();
    void stop(bool wait_for_connections = true);
    [[nodiscard]] bool is_running() const noexcept;

    // ═══════════════════════════════════════════════════════════════════════
    // Request Handling
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] http_response handle_request(std::string_view path) const;
};

/**
 * @brief Generate Kubernetes probe configuration
 */
[[nodiscard]] std::string generate_k8s_probe_config(
    uint16_t port, std::string_view base_path = "/health");

/**
 * @brief Generate Docker HEALTHCHECK instruction
 */
[[nodiscard]] std::string generate_docker_healthcheck(
    uint16_t port, std::string_view base_path = "/health");

} // namespace pacs::bridge::monitoring
```

### DES-MON-004: 내장 컴포넌트 점검 (Built-in Component Checks)

```cpp
namespace pacs::bridge::monitoring {

/**
 * @brief MLLP server health check
 */
class mllp_server_check : public component_check {
    // Checks if MLLP server is running and accepting connections
};

/**
 * @brief PACS system connection health check
 */
class pacs_connection_check : public component_check {
    // Performs DICOM C-ECHO to verify connectivity
};

/**
 * @brief Message queue health check
 */
class queue_health_check : public component_check {
    // Checks queue database and threshold metrics
};

/**
 * @brief FHIR server health check (non-critical)
 */
class fhir_server_check : public component_check {
    // Checks if FHIR server is running (optional component)
};

/**
 * @brief Memory usage health check (non-critical)
 */
class memory_health_check : public component_check {
    // Monitors process memory against thresholds
};

} // namespace pacs::bridge::monitoring
```

---

## 10. 보안 모듈

### 10.1 모듈 개요

**네임스페이스:** `pacs::bridge::security`
**목적:** 안전한 MLLP 및 HTTPS 통신을 위한 TLS/SSL(OpenSSL 3.x) 및 HIPAA 보안 강화 지원

```
┌────────────────────────────────────────────────────────────────────────────┐
│                           보안 모듈 (Security)                              │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌─────────────────────────────────────────────────────────────────────┐  │
│   │                         tls_context                                  │  │
│   │                                                                      │  │
│   │  create_server_context()    create_client_context()                  │  │
│   │         │                           │                                │  │
│   │         ▼                           ▼                                │  │
│   │    ┌─────────────────────────────────────────────────────────┐      │  │
│   │    │                    SSL_CTX (OpenSSL)                     │      │  │
│   │    │  - 인증서 로딩                - 세션 캐시                 │      │  │
│   │    │  - 개인키 검증                - 암호 스위트 설정          │      │  │
│   │    │  - 클라이언트 인증 모드        - TLS 버전 제어             │      │  │
│   │    └─────────────────────────────────────────────────────────┘      │  │
│   └─────────────────────────────────────────────────────────────────────┘  │
│                                      │                                      │
│                                      ▼                                      │
│   ┌─────────────────────────────────────────────────────────────────────┐  │
│   │                          tls_socket                                  │  │
│   │                                                                      │  │
│   │  accept()  connect()  create_pending()                               │  │
│   │     │          │            │                                        │  │
│   │     ▼          ▼            ▼                                        │  │
│   │  ┌───────────────────────────────────────────────────────────────┐  │  │
│   │  │                      SSL (OpenSSL)                             │  │  │
│   │  │  - 핸드셰이크 관리          - 암호화 I/O                        │  │  │
│   │  │  - 피어 인증서 접근         - 세션 재개                         │  │  │
│   │  └───────────────────────────────────────────────────────────────┘  │  │
│   └─────────────────────────────────────────────────────────────────────┘  │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### DES-SEC-001: tls_types

**추적 대상:** FR-1.3.5, NFR-4.1, SR-1, SRS-SEC-001

```cpp
namespace pacs::bridge::security {

/**
 * @brief TLS error codes (-990 to -999)
 */
enum class tls_error : int {
    initialization_failed = -990,
    certificate_invalid = -991,
    private_key_invalid = -992,
    ca_certificate_invalid = -993,
    key_certificate_mismatch = -994,
    handshake_failed = -995,
    client_verification_failed = -996,
    unsupported_version = -997,
    invalid_cipher_suite = -998,
    connection_closed = -999
};

/**
 * @brief TLS protocol version
 */
enum class tls_version {
    tls_1_2,  // Minimum for HIPAA compliance
    tls_1_3   // Preferred when available
};

/**
 * @brief Client certificate authentication mode
 */
enum class client_auth_mode {
    none,      // No client certificate required
    optional,  // Request but don't require
    required   // Require valid client certificate (mutual TLS)
};

/**
 * @brief TLS configuration
 */
struct tls_config {
    bool enabled = false;
    std::filesystem::path cert_path;     // Server/client certificate
    std::filesystem::path key_path;      // Private key
    std::filesystem::path ca_path;       // CA certificate(s)
    client_auth_mode client_auth = client_auth_mode::none;
    tls_version min_version = tls_version::tls_1_2;
    std::vector<std::string> cipher_suites;
    bool verify_peer = true;
    std::optional<std::string> verify_hostname;
    std::chrono::milliseconds handshake_timeout{5000};
    size_t session_cache_size = 1024;

    [[nodiscard]] bool is_valid_for_server() const noexcept;
    [[nodiscard]] bool is_valid_for_client() const noexcept;
    [[nodiscard]] bool is_mutual_tls() const noexcept;
};

/**
 * @brief TLS connection statistics
 */
struct tls_statistics {
    size_t handshakes_attempted = 0;
    size_t handshakes_succeeded = 0;
    size_t handshakes_failed = 0;
    size_t client_auth_failures = 0;
    size_t sessions_resumed = 0;
    double avg_handshake_ms = 0.0;
    size_t active_connections = 0;

    [[nodiscard]] double success_rate() const noexcept;
    [[nodiscard]] double resumption_rate() const noexcept;
};

/**
 * @brief X.509 certificate information
 */
struct certificate_info {
    std::string subject;
    std::string issuer;
    std::string serial_number;
    std::chrono::system_clock::time_point not_before;
    std::chrono::system_clock::time_point not_after;
    std::vector<std::string> san_entries;
    std::string fingerprint_sha256;

    [[nodiscard]] bool is_valid() const noexcept;
    [[nodiscard]] bool expires_within(std::chrono::hours within) const noexcept;
};

} // namespace pacs::bridge::security
```

### DES-SEC-002: tls_context

**추적 대상:** FR-1.3.5, NFR-4.1, SRS-SEC-001

```cpp
namespace pacs::bridge::security {

/**
 * @brief TLS context wrapper for OpenSSL SSL_CTX
 *
 * Manages TLS configuration including certificates, keys, and session cache.
 * Each context can create multiple TLS connections.
 */
class tls_context {
public:
    using verify_callback = std::function<bool(bool preverify_ok,
                                                const certificate_info& cert_info)>;

    // ═══════════════════════════════════════════════════════════════════════
    // Factory Methods
    // ═══════════════════════════════════════════════════════════════════════

    /**
     * @brief Create server-side TLS context
     * @param config TLS configuration with cert and key paths
     */
    [[nodiscard]] static std::expected<tls_context, tls_error>
    create_server_context(const tls_config& config);

    /**
     * @brief Create client-side TLS context
     * @param config TLS configuration with CA path
     */
    [[nodiscard]] static std::expected<tls_context, tls_error>
    create_client_context(const tls_config& config);

    // ═══════════════════════════════════════════════════════════════════════
    // Configuration
    // ═══════════════════════════════════════════════════════════════════════

    void set_verify_callback(verify_callback callback);
    [[nodiscard]] std::expected<void, tls_error>
    load_ca_certificates(const std::filesystem::path& ca_path);
    [[nodiscard]] std::expected<void, tls_error>
    set_cipher_suites(std::string_view cipher_string);
    void enable_session_resumption(size_t cache_size);

    // ═══════════════════════════════════════════════════════════════════════
    // Information
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] bool is_server() const noexcept;
    [[nodiscard]] bool is_client() const noexcept;
    [[nodiscard]] tls_version min_version() const noexcept;
    [[nodiscard]] client_auth_mode client_auth() const noexcept;
    [[nodiscard]] std::optional<certificate_info> certificate_info() const noexcept;
    [[nodiscard]] tls_statistics statistics() const noexcept;
    [[nodiscard]] void* native_handle() noexcept;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

// ═══════════════════════════════════════════════════════════════════════════
// Global TLS Functions
// ═══════════════════════════════════════════════════════════════════════════

[[nodiscard]] std::expected<void, tls_error> initialize_tls();
void cleanup_tls();

/**
 * @brief RAII guard for TLS library initialization
 */
class tls_library_guard {
public:
    tls_library_guard();
    ~tls_library_guard();
    [[nodiscard]] bool is_initialized() const noexcept;
};

// ═══════════════════════════════════════════════════════════════════════════
// Utility Functions
// ═══════════════════════════════════════════════════════════════════════════

[[nodiscard]] std::expected<security::certificate_info, tls_error>
read_certificate_info(const std::filesystem::path& cert_path);

[[nodiscard]] std::expected<void, tls_error>
verify_key_pair(const std::filesystem::path& cert_path,
                const std::filesystem::path& key_path);

[[nodiscard]] std::string openssl_version();

} // namespace pacs::bridge::security
```

### DES-SEC-003: tls_socket

**추적 대상:** FR-1.3.5, SRS-MLLP-003, SRS-SEC-001

```cpp
namespace pacs::bridge::security {

/**
 * @brief TLS socket for encrypted communication
 *
 * Wraps an existing TCP socket with TLS encryption.
 * Supports both blocking and non-blocking operations.
 */
class tls_socket {
public:
    enum class handshake_status {
        not_started,
        want_read,
        want_write,
        complete,
        failed
    };

    enum class io_status {
        success,
        want_read,
        want_write,
        closed,
        error
    };

    // ═══════════════════════════════════════════════════════════════════════
    // Factory Methods
    // ═══════════════════════════════════════════════════════════════════════

    /**
     * @brief Accept incoming TLS connection (server-side)
     */
    [[nodiscard]] static std::expected<tls_socket, tls_error>
    accept(tls_context& context, int socket_fd);

    /**
     * @brief Connect with TLS (client-side)
     */
    [[nodiscard]] static std::expected<tls_socket, tls_error>
    connect(tls_context& context, int socket_fd, std::string_view hostname);

    /**
     * @brief Create pending TLS socket for async handshake
     */
    [[nodiscard]] static std::expected<tls_socket, tls_error>
    create_pending(tls_context& context, int socket_fd, bool is_server,
                   std::string_view hostname = "");

    // ═══════════════════════════════════════════════════════════════════════
    // Handshake
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] handshake_status perform_handshake_step();
    [[nodiscard]] bool is_handshake_complete() const noexcept;

    // ═══════════════════════════════════════════════════════════════════════
    // I/O Operations
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<size_t, tls_error> read(std::span<uint8_t> buffer);
    [[nodiscard]] std::expected<size_t, tls_error> write(std::span<const uint8_t> data);
    [[nodiscard]] std::expected<std::vector<uint8_t>, tls_error> read_all(size_t max_size);
    [[nodiscard]] std::expected<void, tls_error> write_all(std::span<const uint8_t> data);
    [[nodiscard]] bool has_pending_data() const noexcept;

    // Non-blocking variants
    [[nodiscard]] std::pair<io_status, size_t> try_read(std::span<uint8_t> buffer);
    [[nodiscard]] std::pair<io_status, size_t> try_write(std::span<const uint8_t> data);

    // ═══════════════════════════════════════════════════════════════════════
    // Connection Management
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<void, tls_error> shutdown(
        std::chrono::milliseconds timeout = std::chrono::milliseconds{1000});
    void close();
    [[nodiscard]] bool is_open() const noexcept;

    // ═══════════════════════════════════════════════════════════════════════
    // Connection Information
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] int socket_fd() const noexcept;
    [[nodiscard]] std::optional<security::certificate_info> peer_certificate() const noexcept;
    [[nodiscard]] std::string protocol_version() const;
    [[nodiscard]] std::string cipher_suite() const;
    [[nodiscard]] bool is_session_resumed() const noexcept;
    [[nodiscard]] std::string last_error_message() const;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::security
```

### 10.2 TLS 통합 지점

보안 모듈은 다음 지점과 통합됩니다:

1. **MLLP 서버** (`mllp::mllp_server_config.tls`)
   - 클라이언트 연결용 서버 인증서
   - 선택적 클라이언트 인증서 검증 (mTLS)

2. **MLLP 클라이언트** (`mllp::mllp_client_config.tls`)
   - 서버 검증용 CA 인증서
   - 선택적 mTLS 클라이언트 인증서

3. **FHIR 서버** (`fhir::fhir_server_config.tls`)
   - REST API용 HTTPS 지원

### 10.3 보안 강화 컴포넌트

보안 모듈에는 HIPAA 규정을 준수하는 의료 데이터 보호용 강화 컴포넌트가 포함됩니다:

```
┌────────────────────────────────────────────────────────────────────────────┐
│                    보안 강화 컴포넌트 (Security Hardening)                  │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌───────────────────┐   ┌───────────────────┐   ┌───────────────────┐   │
│   │  input_validator  │   │  log_sanitizer    │   │  audit_logger     │   │
│   │                   │   │                   │   │                   │   │
│   │  - HL7 구조       │   │  - PHI 탐지       │   │  - 이벤트 로깅     │   │
│   │  - SQL 인젝션     │   │  - 패턴 마스킹    │   │  - HIPAA 감사추적 │   │
│   │  - 명령어 인젝션  │   │  - HL7 세그먼트   │   │  - JSON 형식      │   │
│   └───────────────────┘   └───────────────────┘   └───────────────────┘   │
│            │                       │                       │               │
│            ▼                       ▼                       ▼               │
│   ┌────────────────────────────────────────────────────────────────────┐  │
│   │                    보안 파이프라인                                   │  │
│   │  요청 → 접근 제어 → 속도 제한 → 입력 검증 → 정제 → 처리 → 감사 로그 │  │
│   └────────────────────────────────────────────────────────────────────┘  │
│            ▲                       ▲                                       │
│   ┌───────┴───────────┐   ┌───────┴───────────┐                           │
│   │  access_control   │   │   rate_limiter    │                           │
│   │                   │   │                   │                           │
│   │  - IP 화이트리스트 │   │  - IP별 제한      │                           │
│   │  - CIDR 대역      │   │  - 앱별 제한      │                           │
│   │  - 앱 인증        │   │  - 크기 기반 제한  │                           │
│   └───────────────────┘   └───────────────────┘                           │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### DES-SEC-004: input_validator

**추적 대상:** FR-4.1.1, FR-4.1.2, NFR-4.1, SR-1, SRS-SEC-002

```cpp
namespace pacs::bridge::security {

/**
 * @brief Input validation error codes (-960 to -969)
 */
enum class validation_error : int {
    empty_message = -960,
    message_too_large = -961,
    invalid_hl7_structure = -962,
    missing_msh_segment = -963,
    invalid_msh_fields = -964,
    invalid_version = -965,
    invalid_application_id = -966,
    prohibited_characters = -967,
    invalid_encoding = -968,
    injection_detected = -969
};

/**
 * @brief Validation result with extracted metadata
 */
struct validation_result {
    bool valid = false;
    std::optional<validation_error> error;
    std::optional<std::string> error_message;
    std::optional<std::string> error_field;

    // Extracted message metadata
    std::optional<std::string> message_type;
    std::optional<std::string> message_control_id;
    std::optional<std::string> sending_app;
    std::optional<std::string> sending_facility;
    std::optional<std::string> receiving_app;
    std::optional<std::string> receiving_facility;

    size_t message_size = 0;
    size_t segment_count = 0;
    std::vector<std::string> warnings;

    static validation_result success();
    static validation_result failure(validation_error err,
                                      std::string_view message,
                                      std::string_view field = "");
};

/**
 * @brief HL7 message input validator
 *
 * Validates incoming HL7 messages for:
 * - Basic structure and format
 * - Required segments (MSH)
 * - Size limits
 * - Application ID whitelisting
 * - Injection attack detection
 */
class input_validator {
public:
    explicit input_validator(const validation_config& config = {});
    ~input_validator();

    // ═══════════════════════════════════════════════════════════════════════
    // Validation Methods
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] validation_result validate(std::string_view message) const;
    [[nodiscard]] std::pair<validation_result, std::string>
        validate_and_sanitize(std::string_view message) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Injection Detection
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] bool detect_sql_injection(std::string_view content) const;
    [[nodiscard]] bool detect_command_injection(std::string_view content) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Sanitization
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::string sanitize(std::string_view message) const;
    [[nodiscard]] static std::string strip_nulls(std::string_view message);
    [[nodiscard]] static std::string normalize_endings(std::string_view message);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::security
```

### DES-SEC-005: healthcare_log_sanitizer

**추적 대상:** FR-4.2.1, FR-4.2.2, NFR-4.1, SR-2, SRS-SEC-003

```cpp
namespace pacs::bridge::security {

/**
 * @brief PHI field types for masking
 */
enum class phi_field_type {
    patient_name,
    patient_id,
    date_of_birth,
    ssn,
    address,
    phone_number,
    email,
    medical_record_number,
    insurance_id,
    account_number,
    device_serial,
    biometric_id
};

/**
 * @brief Masking style options
 */
enum class masking_style {
    asterisks,    // Replace with ****
    type_label,   // Replace with [PATIENT_NAME]
    x_characters, // Replace with XXXX
    partial,      // Show first/last characters
    remove        // Remove entirely
};

/**
 * @brief Healthcare-specific log sanitizer
 *
 * Extends base log_sanitizer with healthcare-specific PHI patterns:
 * - Patient identifiers (MRN, SSN)
 * - Personal information (name, DOB, address)
 * - Contact information (phone, email)
 * - HL7 segment-aware sanitization
 */
class healthcare_log_sanitizer {
public:
    explicit healthcare_log_sanitizer(
        const healthcare_sanitization_config& config = {});
    ~healthcare_log_sanitizer();

    // ═══════════════════════════════════════════════════════════════════════
    // Sanitization Methods
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::string sanitize(std::string_view content) const;
    [[nodiscard]] std::string sanitize_hl7(std::string_view hl7_message) const;
    [[nodiscard]] std::pair<std::string, std::vector<phi_detection>>
        sanitize_with_detections(std::string_view content) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Detection Methods
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] bool contains_phi(std::string_view content) const;
    [[nodiscard]] std::vector<phi_detection>
        detect_phi(std::string_view content) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Masking
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::string mask(std::string_view value,
                                    phi_field_type type) const;
    void add_custom_pattern(std::string_view pattern,
                            std::string_view replacement);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

// ═══════════════════════════════════════════════════════════════════════════
// Utility Functions
// ═══════════════════════════════════════════════════════════════════════════

[[nodiscard]] std::string make_safe_hl7_summary(std::string_view hl7_message);
[[nodiscard]] std::string make_safe_session_desc(std::string_view remote_address,
                                                   uint16_t remote_port,
                                                   uint64_t session_id,
                                                   bool mask_ip = true);

} // namespace pacs::bridge::security
```

### DES-SEC-006: healthcare_audit_logger

**추적 대상:** FR-4.3.1, FR-4.3.2, NFR-4.1, SR-3, SRS-SEC-004

```cpp
namespace pacs::bridge::security {

/**
 * @brief Healthcare-specific audit event categories
 */
enum class healthcare_audit_category {
    hl7_transaction,   // Message send/receive
    phi_access,        // Patient data access
    security,          // Authentication/authorization
    system,            // Server start/stop/config
    network            // Connection events
};

/**
 * @brief Specific audit event types
 */
enum class healthcare_audit_event {
    // HL7 Transaction Events
    message_received,
    message_sent,
    message_validated,
    message_rejected,
    ack_sent,
    nack_sent,

    // PHI Access Events
    patient_data_viewed,
    patient_data_created,
    patient_data_modified,
    patient_data_deleted,
    phi_exported,

    // Security Events
    login_attempt,
    login_success,
    login_failure,
    logout,
    access_granted,
    access_denied,
    certificate_validated,
    certificate_rejected,

    // System Events
    server_started,
    server_stopped,
    config_changed,
    health_check,

    // Network Events
    connection_established,
    connection_closed,
    connection_rejected,
    rate_limit_triggered
};

/**
 * @brief Healthcare-compliant audit logger
 *
 * Provides HIPAA-compliant audit logging with:
 * - JSON formatted output
 * - Tamper-evident event IDs
 * - PHI access tracking
 * - 7-year retention support
 */
class healthcare_audit_logger {
public:
    healthcare_audit_logger();
    ~healthcare_audit_logger();

    // ═══════════════════════════════════════════════════════════════════════
    // Singleton Access
    // ═══════════════════════════════════════════════════════════════════════

    static healthcare_audit_logger& instance();

    // ═══════════════════════════════════════════════════════════════════════
    // Event Logging
    // ═══════════════════════════════════════════════════════════════════════

    void log(const healthcare_audit_entry& entry);
    void log_hl7_transaction(std::string_view message_type,
                              std::string_view control_id,
                              std::string_view peer_ip,
                              uint16_t peer_port,
                              bool success);
    void log_security_event(healthcare_audit_event event,
                            std::string_view user_id,
                            bool success,
                            std::string_view details = "");

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

/**
 * @brief Fluent event builder
 */
class healthcare_audit_event_builder {
public:
    static healthcare_audit_event_builder create(
        healthcare_audit_category category,
        healthcare_audit_event event_type);

    healthcare_audit_event_builder& with_message_id(std::string_view id);
    healthcare_audit_event_builder& with_message_type(std::string_view type);
    healthcare_audit_event_builder& with_peer(std::string_view ip, uint16_t port);
    healthcare_audit_event_builder& with_user(std::string_view user_id);
    healthcare_audit_event_builder& with_patient_id(std::string_view patient_id);
    healthcare_audit_event_builder& with_success();
    healthcare_audit_event_builder& with_failure();
    healthcare_audit_event_builder& with_error(std::string_view error);
    healthcare_audit_event_builder& with_detail(std::string_view key,
                                                  std::string_view value);

    [[nodiscard]] healthcare_audit_entry build();
};

} // namespace pacs::bridge::security
```

### DES-SEC-007: access_controller

**추적 대상:** FR-4.1.3, NFR-4.2, SR-1, SRS-SEC-005

```cpp
namespace pacs::bridge::security {

/**
 * @brief Access control error codes (-950 to -959)
 */
enum class access_error : int {
    ip_not_whitelisted = -950,
    ip_blacklisted = -951,
    temporarily_blocked = -952,
    connection_limit_exceeded = -953,
    invalid_ip_format = -954,
    application_not_allowed = -955,
    facility_not_allowed = -956,
    time_restriction = -957,
    geo_restriction = -958,
    internal_error = -959
};

/**
 * @brief Access control mode
 */
enum class access_control_mode {
    disabled,         // Allow all
    whitelist_only,   // Only allow whitelisted
    blacklist_only,   // Block blacklisted
    whitelist_blacklist // Whitelist with blacklist override
};

/**
 * @brief IP range with CIDR support
 */
struct ip_range {
    std::string network;
    uint32_t prefix_length = 32;

    static std::optional<ip_range> from_cidr(std::string_view cidr);
    [[nodiscard]] bool matches(std::string_view ip) const;
};

/**
 * @brief Access controller for IP and application authorization
 *
 * Features:
 * - IP whitelisting/blacklisting with CIDR support
 * - Application ID (MSH-3/MSH-4) validation
 * - Temporary blocking for failed attempts
 * - Connection rate limiting
 */
class access_controller {
public:
    explicit access_controller(const access_control_config& config = {});
    ~access_controller();

    // ═══════════════════════════════════════════════════════════════════════
    // Access Checks
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] access_result check_access(std::string_view ip) const;
    [[nodiscard]] access_result check_application(std::string_view app_id) const;
    [[nodiscard]] access_result check_facility(std::string_view facility_id) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Dynamic Blocking
    // ═══════════════════════════════════════════════════════════════════════

    void temporarily_block(std::string_view ip,
                           std::chrono::seconds duration);
    void unblock(std::string_view ip);
    [[nodiscard]] bool is_blocked(std::string_view ip) const;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

// ═══════════════════════════════════════════════════════════════════════════
// Utility Functions
// ═══════════════════════════════════════════════════════════════════════════

[[nodiscard]] bool is_valid_ip(std::string_view ip);
[[nodiscard]] bool is_private_ip(std::string_view ip);
[[nodiscard]] bool is_localhost(std::string_view ip);

} // namespace pacs::bridge::security
```

### DES-SEC-008: rate_limiter

**추적 대상:** FR-4.1.4, NFR-4.3, SR-1, SRS-SEC-006

```cpp
namespace pacs::bridge::security {

/**
 * @brief Rate limit result
 */
struct rate_limit_result {
    bool allowed = true;
    size_t remaining = 0;
    std::chrono::seconds retry_after{0};
    std::string limit_key;
};

/**
 * @brief Rate limiter with multiple tiers
 *
 * Supports:
 * - Per-IP rate limiting
 * - Per-application rate limiting
 * - Global rate limiting
 * - Size-based limiting (bytes/second)
 * - Sliding window counters
 */
class rate_limiter {
public:
    explicit rate_limiter(const rate_limit_config& config = {});
    ~rate_limiter();

    // ═══════════════════════════════════════════════════════════════════════
    // Rate Checking
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] rate_limit_result check_limit(
        std::string_view client_ip,
        std::optional<std::string_view> application_id = std::nullopt,
        size_t message_size = 0);

    // ═══════════════════════════════════════════════════════════════════════
    // Configuration
    // ═══════════════════════════════════════════════════════════════════════

    void set_application_limit(std::string_view app_id,
                                size_t requests_per_second,
                                size_t requests_per_minute);
    void reset(std::string_view client_ip);
    void reset_all();

    // ═══════════════════════════════════════════════════════════════════════
    // Statistics
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] rate_limit_statistics statistics() const;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

/**
 * @brief Generate HTTP rate limit headers (RFC 6585)
 */
[[nodiscard]] std::unordered_map<std::string, std::string>
make_rate_limit_headers(const rate_limit_result& result);

} // namespace pacs::bridge::security
```

### 10.4 보안 파이프라인 통합

보안 강화 컴포넌트는 다음과 같이 MLLP/FHIR 요청 처리 파이프라인에 통합됩니다:

```
수신 요청 (Incoming Request)
      │
      ▼
┌─────────────────┐
│ 접근 제어       │ ──▶ 미인증 IP/애플리케이션 거부
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ 속도 제한       │ ──▶ 한도 초과 시 거부 (429 Too Many Requests)
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ 입력 검증       │ ──▶ 구조 오류 또는 인젝션 탐지 시 거부
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ 비즈니스 로직   │ ──▶ HL7/FHIR 메시지 처리
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ 로그 정제기     │ ──▶ 로깅 전 PHI 마스킹/제거
└────────┬────────┘
         │
         ▼
┌─────────────────┐
│ 감사 로거       │ ──▶ 규정 준수를 위한 트랜잭션 기록
└─────────────────┘
```

**오류 코드 할당:**

| 컴포넌트 | 오류 코드 범위 |
|----------|---------------|
| 설정 (Configuration) | -900 ~ -909 |
| 접근 제어 (Access Control) | -950 ~ -959 |
| 입력 검증 (Input Validation) | -960 ~ -969 |
| MLLP 프로토콜 | -970 ~ -979 |
| 속도 제한 (Rate Limiting) | -980 ~ -989 |
| TLS/보안 | -990 ~ -999 |

---

## 11. 테스트 모듈

### 11.1 모듈 개요

**네임스페이스:** `pacs::bridge::testing`
**목적:** PACS Bridge 검증을 위한 포괄적인 부하 및 스트레스 테스트 프레임워크 제공

```
┌────────────────────────────────────────────────────────────────────────────┐
│                           테스트 모듈 (Testing)                             │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌─────────────────────────────────────────────────────────────────────┐  │
│   │                       load_runner                                    │  │
│   │                                                                      │  │
│   │  run_sustained()   run_peak()   run_endurance()   run_concurrent()  │  │
│   │         │              │              │                  │           │  │
│   │         ▼              ▼              ▼                  ▼           │  │
│   │    ┌─────────────────────────────────────────────────────────┐      │  │
│   │    │                    test_metrics                          │      │  │
│   │    │  - messages_sent/acked/failed    - latency histogram    │      │  │
│   │    │  - throughput                    - error tracking       │      │  │
│   │    └─────────────────────────────────────────────────────────┘      │  │
│   └─────────────────────────────────────────────────────────────────────┘  │
│                                      │                                      │
│         ┌────────────────────────────┼────────────────────────────┐        │
│         │                            │                            │        │
│   ┌─────┴─────────┐           ┌──────┴──────┐           ┌─────────┴─────┐  │
│   │load_generator │           │test_result  │           │load_reporter  │  │
│   │               │           │             │           │               │  │
│   │ generate_orm()│           │ summary()   │           │ to_json()     │  │
│   │ generate_adt()│           │ passed()    │           │ to_csv()      │  │
│   │ generate_siu()│           │             │           │ to_markdown() │  │
│   └───────────────┘           └─────────────┘           └───────────────┘  │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### DES-TEST-001: load_types

**추적 대상:** NFR-1.1 ~ NFR-1.6, NFR-2.1, NFR-3.2

```cpp
namespace pacs::bridge::testing {

/**
 * @brief Load testing error codes (-960 to -969)
 */
enum class load_error : int {
    invalid_configuration = -960,
    not_initialized = -961,
    already_running = -962,
    cancelled = -963,
    connection_failed = -964,
    generation_failed = -965,
    timeout = -966,
    resource_exhausted = -967,
    target_error = -968,
    report_failed = -969
};

/**
 * @brief Type of load test to execute
 */
enum class test_type {
    sustained,     // Constant rate for extended duration
    peak,          // Find system limits
    endurance,     // Long-duration memory leak detection
    concurrent,    // Connection stress test
    queue_stress,  // Queue accumulation under failure
    failover       // Failover behavior verification
};

/**
 * @brief Current test state
 */
enum class test_state {
    idle, initializing, running, stopping,
    completed, failed, cancelled
};

/**
 * @brief HL7 message type for load generation
 */
enum class hl7_message_type {
    ORM, ADT, SIU, ORU, MDM
};

/**
 * @brief Message type distribution for mixed workloads
 */
struct message_distribution {
    uint8_t orm_percent = 70;
    uint8_t adt_percent = 20;
    uint8_t siu_percent = 10;
    uint8_t oru_percent = 0;
    uint8_t mdm_percent = 0;

    [[nodiscard]] constexpr bool is_valid() const noexcept;
    [[nodiscard]] static constexpr message_distribution default_mix() noexcept;
};

/**
 * @brief Load test configuration parameters
 */
struct load_config {
    test_type type = test_type::sustained;
    std::string target_host = "localhost";
    uint16_t target_port = 2575;
    std::chrono::seconds duration{3600};
    uint32_t messages_per_second = 500;
    size_t concurrent_connections = 10;
    message_distribution distribution;
    bool use_tls = false;
    std::chrono::seconds ramp_up{30};
    std::chrono::milliseconds message_timeout{5000};

    [[nodiscard]] bool is_valid() const noexcept;

    // Factory methods
    [[nodiscard]] static load_config sustained(/*...*/);
    [[nodiscard]] static load_config peak(/*...*/);
    [[nodiscard]] static load_config endurance(/*...*/);
    [[nodiscard]] static load_config concurrent(/*...*/);
};

/**
 * @brief Latency histogram for percentile calculations
 */
struct latency_histogram {
    void record(uint64_t latency_us) noexcept;
    [[nodiscard]] double mean_us() const noexcept;
    [[nodiscard]] uint64_t percentile_us(double percentile) const noexcept;
    void reset() noexcept;
};

/**
 * @brief Real-time test metrics (thread-safe)
 */
struct test_metrics {
    std::atomic<uint64_t> messages_sent{0};
    std::atomic<uint64_t> messages_acked{0};
    std::atomic<uint64_t> messages_failed{0};
    std::atomic<uint64_t> connection_errors{0};
    std::atomic<uint64_t> timeout_errors{0};
    std::atomic<uint64_t> bytes_sent{0};
    std::atomic<uint64_t> bytes_received{0};
    latency_histogram latency;

    [[nodiscard]] double success_rate() const noexcept;
    [[nodiscard]] double overall_throughput() const noexcept;
    void reset() noexcept;
};

/**
 * @brief Test result summary
 */
struct test_result {
    test_type type;
    test_state state;
    std::chrono::seconds duration;
    uint64_t messages_sent;
    uint64_t messages_acked;
    double success_rate_percent;
    double throughput;
    double latency_p50_ms;
    double latency_p95_ms;
    double latency_p99_ms;

    [[nodiscard]] bool passed(double min_success_rate = 100.0,
                               double max_p95_latency_ms = 50.0) const noexcept;
    [[nodiscard]] std::string summary() const;
};

} // namespace pacs::bridge::testing
```

### DES-TEST-002: load_generator

**추적 대상:** NFR-1.1, NFR-1.2

```cpp
namespace pacs::bridge::testing {

/**
 * @brief HL7 message generator for load testing
 *
 * Thread-safe message generator that creates realistic HL7 messages
 * for various message types (ORM, ADT, SIU, ORU, MDM).
 */
class load_generator {
public:
    struct config {
        std::string sending_application = "PACS_BRIDGE_TEST";
        std::string sending_facility = "LOAD_TEST";
        std::string receiving_application = "RIS";
        std::string receiving_facility = "HOSPITAL";
        bool include_optional_fields = true;
        uint64_t seed = 0;  // 0 = random seed
    };

    load_generator();
    explicit load_generator(const config& cfg);

    // ═══════════════════════════════════════════════════════════════════════
    // Message Generation
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<std::string, load_error>
    generate(hl7_message_type type);

    [[nodiscard]] std::expected<std::string, load_error>
    generate_random(const message_distribution& dist);

    [[nodiscard]] std::expected<std::string, load_error> generate_orm();
    [[nodiscard]] std::expected<std::string, load_error> generate_adt();
    [[nodiscard]] std::expected<std::string, load_error> generate_siu();
    [[nodiscard]] std::expected<std::string, load_error> generate_oru();
    [[nodiscard]] std::expected<std::string, load_error> generate_mdm();

    // ═══════════════════════════════════════════════════════════════════════
    // Utilities
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::string generate_message_id();
    [[nodiscard]] std::string generate_patient_id();
    [[nodiscard]] std::string generate_accession_number();
    [[nodiscard]] static std::string current_timestamp();

    [[nodiscard]] uint64_t messages_generated() const noexcept;
    [[nodiscard]] uint64_t messages_generated(hl7_message_type type) const noexcept;
    void reset();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::testing
```

### DES-TEST-003: load_runner

**추적 대상:** NFR-1.1 ~ NFR-1.6, NFR-2.1

```cpp
namespace pacs::bridge::testing {

/**
 * @brief Load test executor
 *
 * Orchestrates load testing including connection management, message
 * generation, rate limiting, and metrics collection.
 */
class load_runner {
public:
    load_runner();
    ~load_runner();

    // ═══════════════════════════════════════════════════════════════════════
    // Test Execution
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<test_result, load_error>
    run(const load_config& config);

    [[nodiscard]] std::expected<test_result, load_error>
    run_sustained(std::string_view host, uint16_t port,
                  std::chrono::seconds duration, uint32_t rate);

    [[nodiscard]] std::expected<test_result, load_error>
    run_peak(std::string_view host, uint16_t port, uint32_t max_rate);

    [[nodiscard]] std::expected<test_result, load_error>
    run_endurance(std::string_view host, uint16_t port,
                  std::chrono::seconds duration = std::chrono::hours(24));

    [[nodiscard]] std::expected<test_result, load_error>
    run_concurrent(std::string_view host, uint16_t port,
                   size_t connections, size_t messages_per_connection);

    [[nodiscard]] std::expected<test_result, load_error>
    run_queue_stress(std::string_view host, uint16_t port,
                     std::chrono::minutes accumulation_time);

    // ═══════════════════════════════════════════════════════════════════════
    // Control
    // ═══════════════════════════════════════════════════════════════════════

    void cancel();
    [[nodiscard]] bool is_running() const noexcept;
    [[nodiscard]] test_state state() const noexcept;
    [[nodiscard]] std::optional<test_metrics> current_metrics() const;

    // ═══════════════════════════════════════════════════════════════════════
    // Configuration
    // ═══════════════════════════════════════════════════════════════════════

    void on_progress(progress_callback callback);
    void set_progress_interval(std::chrono::milliseconds interval);
    void set_generator(std::shared_ptr<load_generator> generator);

    [[nodiscard]] std::optional<test_result> last_result() const;
    [[nodiscard]] bool validate_target(std::string_view host, uint16_t port,
                                        std::chrono::milliseconds timeout);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

/**
 * @brief Run multiple test configurations in sequence
 */
[[nodiscard]] std::vector<test_result> run_test_suite(
    load_runner& runner,
    std::span<const load_config> configs);

} // namespace pacs::bridge::testing
```

### DES-TEST-004: load_reporter

**추적 대상:** NFR-1.1, NFR-3.2

```cpp
namespace pacs::bridge::testing {

/**
 * @brief Report output format
 */
enum class report_format {
    text, json, markdown, csv, html
};

/**
 * @brief Report configuration
 */
struct report_config {
    report_format format = report_format::markdown;
    bool include_timing_details = true;
    bool include_resource_usage = true;
    bool include_comparison = false;
    std::filesystem::path baseline_path;
    std::string title = "PACS Bridge Load Test Report";
};

/**
 * @brief Load test report generator
 */
class load_reporter {
public:
    load_reporter();
    explicit load_reporter(const report_config& config);

    // ═══════════════════════════════════════════════════════════════════════
    // Report Generation
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<std::string, load_error>
    generate(const test_result& result, report_format format) const;

    [[nodiscard]] std::expected<void, load_error>
    save(const test_result& result, const std::filesystem::path& path,
         std::optional<report_format> format = std::nullopt) const;

    [[nodiscard]] std::expected<std::string, load_error>
    generate_suite_summary(std::span<const test_result> results,
                           report_format format = report_format::markdown) const;

    [[nodiscard]] std::expected<std::string, load_error>
    generate_comparison(const test_result& current, const test_result& baseline,
                        report_format format = report_format::markdown) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Format Conversion
    // ═══════════════════════════════════════════════════════════════════════

    [[nodiscard]] std::expected<std::string, load_error>
    to_json(const test_result& result) const;

    [[nodiscard]] static std::expected<test_result, load_error>
    from_json(std::string_view json);

    [[nodiscard]] std::expected<std::string, load_error>
    to_csv(const test_result& result) const;

    // ═══════════════════════════════════════════════════════════════════════
    // Console Output
    // ═══════════════════════════════════════════════════════════════════════

    static void print_summary(const test_result& result);
    static void print_progress(const progress_info& info);

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::testing
```

### 11.2 테스트 시나리오

테스트 모듈은 Issue #45에 명시된 다음 테스트 시나리오를 지원합니다:

| 시나리오 | 지속 시간 | 부하율 | 성공 기준 |
|----------|----------|--------|-----------|
| 지속 부하 (Sustained) | 1시간 | 500 msg/s | P95 <50ms, 오류 0건 |
| 피크 부하 (Peak) | 15분 | 1000 msg/s | 우아한 성능 저하 |
| 내구성 (Endurance) | 24시간 | 200 msg/s | 메모리 누수 없음 |
| 동시 연결 (Concurrent) | N/A | 100 연결 | 모든 연결 처리 |
| 큐 스트레스 | 1시간 누적 | 500 msg/s | 모든 메시지 전달 |
| 페일오버 (Failover) | 피크 중 | 자동 | 메시지 손실 없음 |

### 11.3 오류 코드 할당

| 범위 | 모듈 |
|------|------|
| -900 ~ -909 | 설정 (Configuration) |
| -940 ~ -949 | 성능 (Performance) |
| -960 ~ -969 | 테스트 (Testing) |
| -970 ~ -979 | MLLP |
| -980 ~ -989 | 헬스 체크 (Health Check) |
| -990 ~ -999 | TLS/보안 |

---

## 12. 성능 모듈

### 12.1 모듈 개요

**네임스페이스:** `pacs::bridge::performance`
**목적:** SRS 처리량, 지연시간 및 메모리 목표를 달성하기 위한 고성능 최적화 계층

```
┌────────────────────────────────────────────────────────────────────────────┐
│                         성능 모듈 (Performance)                             │
├────────────────────────────────────────────────────────────────────────────┤
│                                                                             │
│   ┌───────────────────┐   ┌───────────────────┐   ┌───────────────────┐   │
│   │  zero_copy_parser │   │  object_pool      │   │  lockfree_queue   │   │
│   │                   │   │                   │   │                   │   │
│   │  - String views   │   │  - 사전 할당      │   │  - MPMC 큐        │   │
│   │  - 지연 파싱      │   │  - 캐시 히트      │   │  - Work stealing  │   │
│   │  - 필드 인덱스    │   │  - 버퍼 풀        │   │  - 우선순위 큐     │   │
│   └───────────────────┘   └───────────────────┘   └───────────────────┘   │
│            │                       │                       │               │
│            ▼                       ▼                       ▼               │
│   ┌────────────────────────────────────────────────────────────────────┐  │
│   │                   스레드 풀 관리자 (Thread Pool Manager)             │  │
│   │   Work-Stealing 스케줄러 │ 우선순위 작업 │ 동적 스케일링           │  │
│   └────────────────────────────────────────────────────────────────────┘  │
│            │                       │                                       │
│   ┌────────┴───────────┐   ┌──────┴────────────┐                          │
│   │ connection_pool    │   │ benchmark_runner  │                          │
│   │                    │   │                   │                          │
│   │  - 사전 워밍       │   │  - 처리량         │                          │
│   │  - 헬스 체크       │   │  - 지연시간       │                          │
│   │  - TCP 튜닝        │   │  - 메모리         │                          │
│   └────────────────────┘   └───────────────────┘                          │
│                                                                             │
└────────────────────────────────────────────────────────────────────────────┘
```

### 12.2 성능 목표

SRS NFR-1.1 ~ NFR-1.6 기준:

| 목표 | 기준값 | 구현 방식 |
|------|--------|-----------|
| 처리량 | ≥500 msg/s | Work-stealing 스레드 풀 |
| 지연시간 P95 | <50 ms | 제로 카피 파서, 락-프리 큐 |
| MWL 생성 | <100 ms | 객체 풀링, 연결 재사용 |
| 동시 연결 | ≥50 연결 | 연결 풀링, TCP 튜닝 |
| 메모리 | <200 MB | 버퍼 풀링, 크기 클래스 할당 |
| 유휴 CPU | <20% | Work-stealing 스케줄러 |

### DES-PERF-001: performance_types

**추적 대상:** NFR-1.1 ~ NFR-1.6, SRS-PERF-001 ~ SRS-PERF-006

```cpp
namespace pacs::bridge::performance {

/**
 * @brief Performance error codes (-940 to -949)
 */
enum class performance_error : int {
    thread_pool_init_failed = -940,
    pool_exhausted = -941,
    queue_full = -942,
    invalid_configuration = -943,
    allocation_failed = -944,
    timeout = -945,
    not_initialized = -946,
    benchmark_failed = -947,
    parser_error = -948,
    memory_limit_exceeded = -949
};

/**
 * @brief Performance target constants from SRS requirements
 */
struct performance_targets {
    static constexpr size_t MIN_THROUGHPUT_MSG_PER_SEC = 500;
    static constexpr std::chrono::milliseconds MAX_P95_LATENCY{50};
    static constexpr std::chrono::milliseconds MAX_MWL_LATENCY{100};
    static constexpr size_t MIN_CONCURRENT_CONNECTIONS = 50;
    static constexpr size_t MAX_MEMORY_BASELINE_MB = 200;
    static constexpr double MAX_CPU_IDLE_PERCENT = 20.0;
};

} // namespace pacs::bridge::performance
```

### DES-PERF-002: zero_copy_parser

**추적 대상:** NFR-1.1, NFR-1.2, SRS-PERF-002

```cpp
namespace pacs::bridge::performance {

/**
 * @brief Zero-copy field reference
 */
struct field_ref {
    std::string_view value;

    [[nodiscard]] bool empty() const noexcept;
    [[nodiscard]] std::string_view get() const noexcept;
    [[nodiscard]] std::string to_string() const;
};

/**
 * @brief Zero-copy HL7 message parser
 */
class zero_copy_parser {
public:
    [[nodiscard]] static std::expected<zero_copy_parser, performance_error>
    parse(std::string_view data, const zero_copy_config& config = {});

    [[nodiscard]] std::optional<segment_ref> segment(std::string_view segment_id) const;
    [[nodiscard]] size_t segment_count() const noexcept;

    [[nodiscard]] field_ref message_type() const;
    [[nodiscard]] field_ref message_control_id() const;

    [[nodiscard]] std::chrono::nanoseconds parse_duration() const noexcept;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::performance
```

### DES-PERF-003: object_pool

**추적 대상:** NFR-1.5, SRS-PERF-005

```cpp
namespace pacs::bridge::performance {

/**
 * @brief Pool statistics for monitoring
 */
struct pool_statistics {
    std::atomic<uint64_t> cache_hits{0};
    std::atomic<uint64_t> cache_misses{0};
    [[nodiscard]] double hit_rate() const noexcept;
};

/**
 * @brief Thread-safe buffer pool with size classes
 */
class message_buffer_pool {
public:
    struct buffer_handle {
        uint8_t* data = nullptr;
        size_t capacity = 0;
        size_t size = 0;
        [[nodiscard]] bool valid() const noexcept;
    };

    explicit message_buffer_pool(const memory_config& config = {});
    [[nodiscard]] std::expected<buffer_handle, performance_error> acquire(size_t min_size);
    void release(buffer_handle& buffer) noexcept;
    [[nodiscard]] const pool_statistics& statistics() const noexcept;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::performance
```

### DES-PERF-004: thread_pool_manager

**추적 대상:** NFR-1.1, NFR-1.4, SRS-PERF-001, SRS-PERF-004

```cpp
namespace pacs::bridge::performance {

enum class task_priority : uint8_t {
    critical = 0, high = 1, normal = 2, low = 3, background = 4
};

/**
 * @brief Work-stealing thread pool manager
 */
class thread_pool_manager {
public:
    explicit thread_pool_manager(const thread_pool_config& config = {});

    [[nodiscard]] std::expected<void, performance_error> start();
    [[nodiscard]] std::expected<void, performance_error> stop(bool wait_for_tasks = true);
    [[nodiscard]] bool is_running() const noexcept;

    template <typename F, typename... Args>
    [[nodiscard]] auto submit_priority(task_priority priority, F&& f, Args&&... args)
        -> std::future<std::invoke_result_t<F, Args...>>;

    bool post(task_fn task, task_priority priority = task_priority::normal);

    [[nodiscard]] static thread_pool_manager& instance();
    static void initialize(const thread_pool_config& config);
    static void shutdown();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::performance
```

### DES-PERF-005: benchmark_runner

**추적 대상:** NFR-1.1 ~ NFR-1.6, SRS-PERF-001 ~ SRS-PERF-006

```cpp
namespace pacs::bridge::performance {

enum class benchmark_type {
    parsing, throughput, latency, memory, concurrent, pool_efficiency, thread_scaling
};

struct benchmark_result {
    benchmark_type type;
    double throughput = 0.0;
    double p95_latency_us = 0.0;
    uint64_t total_messages = 0;
    bool targets_met = false;
    [[nodiscard]] bool passed() const noexcept;
};

/**
 * @brief Performance benchmark runner
 */
class benchmark_runner {
public:
    explicit benchmark_runner(const benchmark_config& config = {});

    [[nodiscard]] std::expected<benchmark_suite_result, performance_error> run_all();
    [[nodiscard]] std::expected<benchmark_result, performance_error>
    run_benchmark(benchmark_type type);

    [[nodiscard]] std::expected<void, performance_error>
    save_results(const std::string& path, const std::string& format = "json");

    void cancel();

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge::performance
```

### 12.3 thread_system 통합

성능 모듈은 `kcenon` 에코시스템의 `thread_system`과 통합됩니다:

```cpp
#include <thread_system/thread_pool.h>
#include <thread_system/job_queue.h>

auto pool = thread_system::create_thread_pool({
    .min_threads = 4,
    .max_threads = std::thread::hardware_concurrency(),
    .enable_work_stealing = true
});

auto job_queue = thread_system::create_lockfree_queue<hl7_message>();
```

---

## 13. 브릿지 서버 모듈

### 13.1 모듈 개요

브릿지 서버 모듈은 PACS Bridge 시스템의 메인 오케스트레이션 진입점을 제공하며, 단일 통합 인터페이스를 통해 MPPS 수신, HL7 매핑, 신뢰성 있는 아웃바운드 전달 등 전체 파이프라인 컴포넌트를 조율합니다.

**핵심 책임:**
- 의존성 순서에 따른 전체 게이트웨이 컴포넌트 시작/중지
- YAML/JSON 파일로부터 설정 로드
- 시그널 처리를 통한 우아한 종료 (Graceful Shutdown)
- 헬스 모니터링 및 통계 집계
- 런타임 설정 리로드

### DES-BRIDGE-001: bridge_server

**추적 대상:** FR-1.1, FR-2.1, FR-5.1, NFR-4.1, SRS-INT-001

```cpp
namespace pacs::bridge {

/**
 * @brief Bridge server specific error codes
 * Allocated range: -800 to -809
 */
enum class bridge_server_error : int {
    already_running = -800,
    not_running = -801,
    invalid_configuration = -802,
    config_load_failed = -803,
    mpps_init_failed = -804,
    outbound_init_failed = -805,
    workflow_init_failed = -806,
    health_init_failed = -807,
    shutdown_timeout = -808,
    internal_error = -809
};

/**
 * @brief Aggregated server statistics
 */
struct bridge_statistics {
    // MLLP Statistics
    size_t mllp_active_connections = 0;
    size_t mllp_messages_received = 0;
    size_t mllp_messages_sent = 0;

    // MPPS Statistics
    size_t mpps_events_received = 0;
    size_t mpps_in_progress_count = 0;
    size_t mpps_completed_count = 0;
    size_t mpps_discontinued_count = 0;

    // Workflow Statistics
    size_t workflow_executions = 0;
    size_t workflow_successes = 0;
    size_t workflow_failures = 0;

    // Queue Statistics
    size_t queue_depth = 0;
    size_t queue_dead_letters = 0;
    size_t queue_total_enqueued = 0;
    size_t queue_total_delivered = 0;

    // Timing
    std::chrono::seconds uptime{0};
    std::chrono::system_clock::time_point last_activity;
};

/**
 * @brief Component health status
 */
struct bridge_health_status {
    bool healthy = false;
    bool mpps_handler_healthy = false;
    bool outbound_sender_healthy = false;
    bool workflow_healthy = false;
    bool queue_healthy = false;
    std::string details;
    std::vector<monitoring::component_health> component_reports;
};

/**
 * @brief Main PACS Bridge orchestration server
 *
 * Coordinates all gateway components for the Phase 2 workflow:
 * MPPS events -> HL7 mapping -> Reliable outbound delivery
 */
class bridge_server {
public:
    // Construction
    explicit bridge_server(const config::bridge_config& config);
    explicit bridge_server(const std::filesystem::path& config_path);
    ~bridge_server();

    // Lifecycle
    [[nodiscard]] std::expected<void, bridge_server_error> start();
    void stop(std::chrono::seconds timeout = std::chrono::seconds{30});
    void wait_for_shutdown();
    [[nodiscard]] bool is_running() const noexcept;

    // Runtime Configuration
    [[nodiscard]] std::expected<void, bridge_server_error>
    reload_config(const std::filesystem::path& config_path);

    [[nodiscard]] std::expected<void, bridge_server_error>
    add_destination(const config::outbound_destination& destination);

    void remove_destination(std::string_view name);
    [[nodiscard]] std::vector<std::string> destinations() const;

    // Monitoring
    [[nodiscard]] bridge_statistics get_statistics() const;
    void reset_statistics();
    [[nodiscard]] bool is_healthy() const;
    [[nodiscard]] bridge_health_status get_health_status() const;

    // Configuration Access
    [[nodiscard]] std::string_view name() const noexcept;
    [[nodiscard]] const config::bridge_config& config() const noexcept;

private:
    class impl;
    std::unique_ptr<impl> pimpl_;
};

} // namespace pacs::bridge
```

#### 컴포넌트 오케스트레이션

`bridge_server`는 의존성 순서에 따라 컴포넌트를 시작하고 역순으로 안전하게 중지합니다.

---

*문서 버전: 0.2.0.0*
*최종 수정일: 2026-12-21*
*작성자: kcenon@naver.com*
