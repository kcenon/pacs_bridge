# AGENTS.md - PACS Bridge Engineering Reference

> **Version:** 0.2.0.0 (`CMakeLists.txt`) / 0.2.0 (`vcpkg.json`)
> **Standard:** C++23 (`cmake/CompilerFlags.cmake`)
> **License:** Apache-2.0 WITH LLVM-exception

## Overview

`pacs_bridge` is a C++23 clinical integration gateway that bridges HL7 v2.x (MLLP) and FHIR R4 workflows with DICOM Modality Worklist (MWL) and Modality Performed Procedure Step (MPPS) services for `pacs_system`. It builds standalone by default (`BRIDGE_STANDALONE_BUILD=ON`) and optionally integrates with the kcenon ecosystem stack (`common_system`, `thread_system`, `container_system`, `logger_system`, `network_system`, `pacs_system`, `monitoring_system`).

## Build & Test Commands

```bash
# Configure and build using CMake presets (default / standalone / ci / asan / tsan)
cmake --preset standalone
cmake --build --preset standalone --parallel

# Run test suite (always re-run after edits)
ctest --preset standalone --output-on-failure
```

### CMake Options & Targets

- **Library target:** `pacs_bridge` (`pacs::bridge`)
- **CLI target:** `pacs_bridge_cli` (`OUTPUT_NAME "pacs_bridge"`, requires SQLite3)
- **Experimental modules target:** `pacs_bridge_modules` (`pacs::bridge_modules`, gated on `BRIDGE_BUILD_MODULES=ON` and CMake 3.28+)
- **Key flags & defaults:** `BRIDGE_STANDALONE_BUILD=ON`, `PACS_BRIDGE_USE_FETCHCONTENT=ON`, `BRIDGE_BUILD_HL7=ON`, `BRIDGE_BUILD_FHIR=OFF`, `BRIDGE_ENABLE_TLS=ON`, `BRIDGE_BUILD_MODULES=OFF`, `BRIDGE_BUILD_TESTS=ON`, `BRIDGE_BUILD_EXAMPLES=ON`, `BRIDGE_BUILD_BENCHMARKS=OFF`, `BRIDGE_BUILD_FUZZ=OFF`
- **Ecosystem integration options (when `BRIDGE_STANDALONE_BUILD=OFF`):** `BRIDGE_BUILD_MONITORING=ON`, `BRIDGE_BUILD_PACS_INTEGRATION=ON`
- **Minimum compilers:** GCC 13.0+, Clang 16.0+ (`libc++` on Linux), AppleClang 15.0+, MSVC 2022+ (`MSVC_VERSION >= 1930`), CMake 3.20+ (3.28+ for C++ modules), OpenSSL 3.x (`3.4.1` vcpkg override)

## Architecture & Module Map

- **Public headers:** `include/pacs/bridge/...` (`pacs::bridge` and sub-namespaces)
- **Error handling:** `std::expected` in C++23 core APIs; `hl7`, `mapping`, `fhir`, and `emr` headers use `Result<T>` (`pacs::bridge::internal::Result<T>` via `result_stub.h` in standalone mode, `kcenon::common::Result<T>` when integrated). FHIR handlers return `resource_result<T>` (`std::variant<T, operation_outcome>`).
- **HL7 & MLLP:** `protocol/hl7/` (`hl7_message`, `hl7_parser`, `hl7_builder`, `hl7_validator`, `oru_generator`, `adt_handler`, `orm_handler`, `siu_handler`) and `mllp/` (`mllp_server`, `mllp_client`, `network_mllp_server`).
- **FHIR R4 (`BRIDGE_BUILD_FHIR`):** `fhir_server` exposes 4 non-templated `resource_handler` implementations (`patient_resource_handler`: read/search; `service_request_handler`: read/search/create/update; `imaging_study_handler`: read/search; `subscription_handler` + `subscription_manager`: CRUD + search). Outbound EMR results use `emr::diagnostic_report_builder` and `emr::fhir_result_poster`.
- **Routing & persistence:** `router/message_router`, `router/outbound_router`, `router/queue_manager` (SQLite WAL), `router/reliable_outbound_sender`. Note: there is no `src/queue/` directory.
- **Mapping, workflow & PACS:** `mapping/` (`hl7_dicom_mapper`, `dicom_hl7_mapper`, `fhir_dicom_mapper`), `workflow/mpps_hl7_workflow`, `pacs_adapter/` (`mwl_client`, `mpps_handler`), `cache/patient_cache`.
- **Security, monitoring & performance:** `security/` (OpenSSL 3.x TLS 1.2/1.3, RBAC, rate limiter, HIPAA log sanitizer & audit log), `monitoring/` (`/health`, `/metrics`), `tracing/`, `performance/` (`zero_copy_parser`, `object_pool`, `benchmark_runner`).

## Documentation, Branching & Policy Rules

- **SSOT Registry:** `docs/README.md` (prefix `PBR-`), maintained via YAML frontmatter. Keep English and Korean (`*.kr.md`) documents synchronized.
- **README discipline:** Keep `README.md` and `README.kr.md` under 300 physical lines, follow `docs/contributing/README_POLICY.md`, and verify with `python3 scripts/readme_lint.py README.md README.kr.md` and `python3 -m unittest discover -s scripts/tests -p 'test_readme_lint.py'`.
- **Diagrams:** Use declarative SVGs in `docs/assets/diagrams/` (`*-dark.svg` + light `.svg`) embedded via `<picture>` tags; active Mermaid code blocks must remain `0`.
- **Branching:** Feature PRs squash-merge into `develop`; `develop` promotes to `main` via merge commit (`gh pr merge --merge`). Never direct-push to `main` or `develop`.
- **Local macOS verification:** Ready same-repository PRs into `develop` and `develop -> main` promotions verify `scripts/ci/macos-arm64.yml` locally via `kcenon-ci run --repo pacs_bridge --pr <number> --merge-sha <sha> --publish` and `.github/workflows/local-macos.yml`. Hosted macOS is reserved for `v*` release tags.
- **Scope constraint for doc updates:** Do not modify C++ sources, CMake logic, or `vcpkg-configuration.json` when performing documentation tasks.
