# PACS Bridge

> **Status: active** | **Source version:** 0.2.0 (pre-release `0.2.0.0`, 공식 릴리스 태그 미발행) | **언어:** [English](README.md) | **한국어**

[![CI](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml/badge.svg)](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml)
[![Documentation](https://github.com/kcenon/pacs_bridge/actions/workflows/docs.yml/badge.svg)](https://github.com/kcenon/pacs_bridge/actions/workflows/docs.yml)

[pacs_system](https://github.com/kcenon/pacs_system)을 위한 HIS/RIS/EMR 연동 게이트웨이로, HL7 v2.x(MLLP) 및 FHIR R4 워크플로우를 DICOM Modality Worklist(MWL) 및 MPPS 서비스로 변환합니다.

---

## 개요 (Overview)

`pacs_bridge`는 병원 정보 시스템(HIS), 영상의학 정보 시스템(RIS), 전자의무기록(EMR/EHR)과 `pacs_system`을 연결하는 **C++23** 의료 통합 게이트웨이입니다. IHE Scheduled Workflow(SWF) 메시지 변환, SQLite 기반 영속 큐(`router/queue_manager`), OpenSSL 3.x TLS 전송을 구현하며 기본 설정에서 독립형(Standalone, `BRIDGE_STANDALONE_BUILD=ON`)으로 빌드됩니다.

## 주요 기능

- **HL7 v2.x 및 MLLP 게이트웨이**: ADT, ORM, ORU, SIU 파싱/생성(`hl7_parser`, `hl7_builder`, `oru_generator`)과 `network_system` Zero-Asio `tcp_facade` 기반 MLLP 전송 및 OpenSSL 3.x TLS 1.2/1.3 지원.
- **FHIR R4 게이트웨이 (`BRIDGE_BUILD_FHIR`)**: `fhir_server`와 비템플릿 `resource_handler` 기반 `Patient`(조회/검색), `ServiceRequest`(조회/검색/생성/수정), `ImagingStudy`(조회/검색), `Subscription`(CRUD/검색) 엔드포인트, 아웃바운드 `emr::diagnostic_report_builder` 및 `emr::fhir_result_poster` 제공.
- **변환 및 IHE SWF 워크플로우**: 양방향 매핑(`hl7_dicom_mapper`, `dicom_hl7_mapper`, `fhir_dicom_mapper`), `mpps_hl7_workflow`, LRU+TTL 기반 `patient_cache` 구현.
- **신뢰성 있는 라우팅 및 영속성**: 패턴/정규식 `message_router`, SQLite WAL `queue_manager`(`src/router/queue_manager.cpp`), 재시도/백오프 및 데드레터 처리를 지원하는 `reliable_outbound_sender` 제공.
- **관측성 및 모던 C++**: Prometheus `/metrics`, `/health` 헬스 체크, W3C 분산 추적(`tracing/`), `concepts/bridge_concepts.h`, 선택적 실험적 C++20 모듈 타깃 `pacs::bridge_modules`(`-DBRIDGE_BUILD_MODULES=ON`, CMake 3.28+) 지원.

## 시작하기 (Getting Started)

### 사전 요구사항

- **C++23 컴파일러**: GCC 13.0+, Clang 16.0+(Linux 환경 `libc++`), AppleClang 15.0+, MSVC 2022+(`1930+`)
- **CMake 3.20+**(실험적 `pacs_bridge_modules` 사용 시 3.28+) 및 **Ninja**(권장)
- **OpenSSL 3.x**(TLS 1.2/1.3), **SQLite3**(영속 큐 및 `pacs_bridge` CLI), **yaml-cpp** / **nlohmann_json**(또는 FetchContent/vcpkg)

### 빌드 및 테스트

```bash
# 독립형 기본 프리셋 구성 및 빌드
cmake --preset standalone
cmake --build --preset standalone --parallel

# 테스트 스위트 실행
ctest --preset standalone --output-on-failure
```

`kcenon` 에코시스템 스택과 통합 모드로 빌드하려면 다음 옵션을 사용합니다(기본적으로 FetchContent 활성화):

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRIDGE_STANDALONE_BUILD=OFF \
  -DBRIDGE_BUILD_FHIR=ON \
  -DBRIDGE_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### CMake 옵션 및 타깃

- **라이브러리 타깃**: `pacs_bridge` (`pacs::bridge`)
- **CLI 타깃**: `pacs_bridge_cli` (출력 실행 파일명 `pacs_bridge`, SQLite3 필요)
- **실험적 모듈 타깃**: `pacs_bridge_modules` (`pacs::bridge_modules`, CMake 3.28+ 및 `BRIDGE_BUILD_MODULES=ON` 필요)

| 옵션 | 기본값 | 설명 |
|------|--------|------|
| `BRIDGE_STANDALONE_BUILD` | `ON` | 내장 C++23 `std::expected` / `result_stub.h` 어댑터를 사용한 독립형 빌드 |
| `PACS_BRIDGE_USE_FETCHCONTENT` | `ON` | 독립형 모드가 `OFF`일 때 하위 에코시스템 의존성을 FetchContent로 가져오기 |
| `BRIDGE_BUILD_HL7` | `ON` | HL7 v2.x 파서, 빌더, 검증기 및 MLLP 전송 활성화 |
| `BRIDGE_BUILD_FHIR` | `OFF` | FHIR R4 게이트웨이 서버 및 아웃바운드 EMR 어댑터 활성화 |
| `BRIDGE_ENABLE_TLS` | `ON` | MLLP 및 HTTPS용 OpenSSL 3.x TLS 1.2/1.3 암호화 활성화 |
| `BRIDGE_BUILD_MODULES` | `OFF` | 실험적 `pacs_bridge_modules` C++20 모듈 타깃 빌드 (CMake 3.28+) |
| `BRIDGE_BUILD_MONITORING` | `ON` | 통합 모드(`BRIDGE_STANDALONE_BUILD=OFF`)에서 `monitoring_system` 연동 활성화 |
| `BRIDGE_BUILD_PACS_INTEGRATION` | `ON` | 통합 모드에서 `pacs_system` MWL/MPPS 직접 어댑터 연동 활성화 |
| `BRIDGE_BUILD_TESTS` | `ON` | 단위 및 통합 테스트 스위트 빌드 |
| `BRIDGE_BUILD_EXAMPLES` | `ON` | `examples/config/` 설정 예제 설치 |
| `BRIDGE_BUILD_BENCHMARKS` | `OFF` | 어댑터 및 베이스라인 성능 벤치마크 빌드 |
| `BRIDGE_BUILD_FUZZ` | `OFF` | LibFuzzer 타깃(`hl7_parser`, `mllp_parser`, `fhir_parser`) 빌드 |

## 아키텍처 및 에코시스템

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/diagrams/ecosystem-self-dark.svg">
  <img src="docs/assets/diagrams/ecosystem-self.svg" alt="Tier 6에 위치한 pacs_bridge를 강조한 kcenon 에코시스템 토폴로지">
</picture>

`pacs_bridge`는 14개 저장소로 구성된 `kcenon` 에코시스템의 **Tier 6**에 위치합니다. 기본 설정에서는 독립형(`BRIDGE_STANDALONE_BUILD=ON`)으로 빌드되며, 통합 모드에서는 Core 스택(`common_system`, `thread_system`, `container_system`, `logger_system`, `network_system`, 선택적 `monitoring_system`/`database_system`), `messaging_system`(실험적) 및 `pacs_system`과 연동됩니다.

### 저장소 구조

```text
pacs_bridge/
├── include/pacs/bridge/  # 공개 C++23 헤더 (protocol/hl7, mllp, fhir, emr, mapping, workflow, router, security)
├── src/                  # 구현 파일 및 C++20 모듈 파티션 (src/modules/pacs_bridge.cppm)
├── tests/                # 단위, 통합, 새니타이저, 퍼징, 소크 테스트
├── examples/config/      # 샘플 YAML 설정 파일 (minimal, standard, production)
├── docs/                 # SSOT 명세서, 사용자/관리자/개발자 가이드, 벤치마크 및 SVG 다이어그램
├── CMakeLists.txt        # CMake 빌드 정의 (v0.2.0.0)
└── vcpkg.json            # 의존성 매니페스트 (v0.2.0)
```

## 문서 및 벤치마크

- **SSOT 색인 및 허브**: [문서 포털](docs/index.md) · [문서 색인 (`PBR-*`)](docs/README.md) · [에코시스템 개요](docs/ECOSYSTEM.md) · [변경 이력](CHANGELOG.md)
- **사용자 및 관리자 가이드**: [시작 가이드](docs/user-guide/getting-started.md) · [설정 가이드](docs/user-guide/configuration.md) · [메시지 흐름](docs/user-guide/message-flows.md) · [배포 가이드](docs/admin-guide/deployment.md) · [고가용성 구성](docs/admin-guide/high-availability.md) · [모니터링](docs/admin-guide/monitoring.md) · [운영 런북](docs/operations/runbook.md)
- **API 및 개발자**: [아키텍처](docs/developer/architecture.md) · [모듈 가이드](docs/developer/modules.md) · [HL7 메시지](docs/api/hl7-messages.md) · [FHIR OpenAPI](docs/api/fhir-api.yaml) · [오류 코드](docs/api/error-codes.md) · [통합 가이드](docs/integration_guide.md) · [벤치마크 요약](docs/BENCHMARKS.kr.md) · [베이스라인 보고서](docs/performance/BASELINE.kr.md) · [기여 가이드](docs/developer/contributing.md)
- **명세서 및 V&V**: [PRD](docs/PRD.kr.md) ([EN](docs/PRD.md)) · [SRS](docs/SRS.kr.md) ([EN](docs/SRS.md)) · [SDS](docs/SDS.kr.md) ([EN](docs/SDS.md)) · [검증(Verification) 보고서](docs/VERIFICATION_REPORT.kr.md) ([EN](docs/VERIFICATION_REPORT.md)) · [확인(Validation) 보고서](docs/VALIDATION_REPORT.kr.md) ([EN](docs/VALIDATION_REPORT.md))

## 라이선스 (License)

Apache-2.0 WITH LLVM-exception 라이선스에 따라 배포됩니다 — 자세한 내용은 [LICENSE](LICENSE)를 참조하세요. **kcenon** ([GitHub](https://github.com/kcenon))에서 유지관리합니다.
