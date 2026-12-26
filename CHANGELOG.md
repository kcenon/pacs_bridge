# Changelog

All notable changes to `pacs_bridge` will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [2.0.0-beta.1] - 2026-12-26

### Changed

- Align `pacs_bridge` with the unified ecosystem `2.0.0` baseline: add root `VERSION` (`2.0.0-beta.1`) as SSOT read by `CMakeLists.txt`, migrate `vcpkg.json` to `version-semver` (`2.0.0-beta.1`) and remove the stale `openssl` `3.4.1` override, replace repo-root include paths in `tests/mllp/CMakeLists.txt` with `${PROJECT_SOURCE_DIR}/src` (preventing C++20 `<version>` header collisions), update `Doxyfile` and documentation, and add `.github/workflows/release.yml` pinned to `common_system@ddd690782e53f5a30f47fb80aa7818c6630547cd`.

### Changed

- Modernized documentation structure, SSOT registry (`docs/README.md`, `PBR-*`), YAML frontmatter, and bilingual `*.kr.md` naming conventions.
- Migrated key architecture, context, component, pipeline, IHE SWF sequence, and HA topology diagrams to light/dark declarative SVGs in `docs/assets/diagrams/`.
- Aligned specification, API, user, developer, and V&V documentation with codebase SSOT (`v0.2.0.0`, C++23, Clang 16.0+, OpenSSL 3.x, `router/queue_manager`, and implemented FHIR R4 handlers: `Patient`, `ServiceRequest`, `ImagingStudy`, `Subscription`).
- Added `Doxyfile`, `CLAUDE.md`, `README.kr.md`, `docs/BENCHMARKS.md`, `docs/BENCHMARKS.kr.md`, `docs/performance/BASELINE.kr.md`, and `docs/README.md`.
- Archived historical `docs/performance_report.md` to `docs/archive/performance_report.md`.

## [0.2.0.0] - 2026-02-08

### Added

- **HL7 v2.x & MLLP Gateway**: `hl7_message`, `hl7_parser`, `hl7_builder`, `hl7_validator`, `oru_generator`, and handlers (`adt_handler`, `orm_handler`, `siu_handler`) over `mllp_server` / `mllp_client`.
- **FHIR R4 Gateway (`BRIDGE_BUILD_FHIR`)**: Non-templated `resource_handler` architecture with `patient_resource_handler` (read/search), `service_request_handler` (read/search/create/update), `imaging_study_handler` (read/search), `subscription_handler` + `subscription_manager` (CRUD/search), and outbound EMR helpers (`emr::diagnostic_report_builder`, `emr::fhir_result_poster`).
- **Translation & IHE SWF Workflow**: `hl7_dicom_mapper`, `dicom_hl7_mapper`, `fhir_dicom_mapper`, and `mpps_hl7_workflow`.
- **Routing, Persistence & PACS Adapter**: `message_router`, `outbound_router`, SQLite WAL `queue_manager`, `reliable_outbound_sender`, `mwl_client`, `mpps_handler`, and `patient_cache`.
- **Security, Monitoring & Performance**: OpenSSL 3.x TLS 1.2/1.3 (`tls_context`, `tls_socket`), `input_validator`, `access_controller`, `rate_limiter`, `healthcare_audit_logger`, `healthcare_log_sanitizer`, `health_server`, `bridge_metrics`, `trace_manager`, `zero_copy_parser`, `object_pool`, and `benchmark_runner` (`PBR-PERF-001` baseline).
- **Build & Packaging**: C++23 default build (`cmake/CompilerFlags.cmake`), `BRIDGE_STANDALONE_BUILD=ON` default, experimental C++20 modules target `pacs::bridge_modules` (`BRIDGE_BUILD_MODULES=ON`), `pacs_bridge_cli` (`pacs_bridge`), and `vcpkg.json` (`0.2.0`, `Apache-2.0 WITH LLVM-exception`).

### Changed

- Migrated MLLP transport to `network_system` `tcp_facade` integration.
- Updated repository toolchain baseline to C++23 (GCC 13.0+, Clang 16.0+, AppleClang 15.0+, MSVC 2022+) and OpenSSL 3.x.
