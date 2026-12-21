# PACS Bridge

> **Status: active** | **Source version:** 0.2.0 (pre-release `0.2.0.0`, no tagged release published yet) | **Language:** **English** | [한국어](README.kr.md)

[![CI](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml/badge.svg)](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml)
[![Documentation](https://github.com/kcenon/pacs_bridge/actions/workflows/docs.yml/badge.svg)](https://github.com/kcenon/pacs_bridge/actions/workflows/docs.yml)

HIS/RIS/EMR integration bridge for [pacs_system](https://github.com/kcenon/pacs_system), translating HL7 v2.x (MLLP) and FHIR R4 workflows to DICOM Modality Worklist (MWL) and MPPS services.

---

## Overview

`pacs_bridge` is a **C++23** clinical integration gateway connecting Hospital Information Systems (HIS), Radiology Information Systems (RIS), and Electronic Medical Records (EMR/EHR) with `pacs_system`. It implements IHE Scheduled Workflow (SWF) message translation, SQLite-backed persistent queuing (`router/queue_manager`), and OpenSSL 3.x TLS transport while building standalone by default (`BRIDGE_STANDALONE_BUILD=ON`).

## Key Features

- **HL7 v2.x & MLLP Gateway**: ADT, ORM, ORU, and SIU parsing/building (`hl7_parser`, `hl7_builder`, `oru_generator`) over `mllp_server`/`mllp_client` with Zero-Asio `tcp_facade` transport (`network_system` integration) and OpenSSL 3.x TLS 1.2/1.3.
- **FHIR R4 Gateway (`BRIDGE_BUILD_FHIR`)**: REST API via `fhir_server` with non-templated `resource_handler` modules for `Patient` (read/search), `ServiceRequest` (read/search/create/update), `ImagingStudy` (read/search), and `Subscription` (CRUD/search), plus outbound `emr::diagnostic_report_builder` and `emr::fhir_result_poster`.
- **Translation & IHE SWF Workflow**: Bidirectional mapping (`hl7_dicom_mapper`, `dicom_hl7_mapper`, `fhir_dicom_mapper`), `mpps_hl7_workflow`, and LRU+TTL `patient_cache`.
- **Reliable Routing & Persistence**: Pattern/regex `message_router`, SQLite WAL `queue_manager` (`src/router/queue_manager.cpp`), and `reliable_outbound_sender` with configurable retry/backoff and dead-letter handling.
- **Observability & Modern C++**: Prometheus `/metrics`, `/health` probes, W3C distributed tracing (`tracing/`), `concepts/bridge_concepts.h`, and optional experimental C++20 module target `pacs::bridge_modules` (`-DBRIDGE_BUILD_MODULES=ON`, CMake 3.28+).

## Getting Started

### Prerequisites

- **C++23 compiler**: GCC 13.0+, Clang 16.0+ (`libc++` on Linux), AppleClang 15.0+, or MSVC 2022+ (`1930+`)
- **CMake 3.20+** (3.28+ for experimental `pacs_bridge_modules`) and **Ninja** (recommended)
- **OpenSSL 3.x** (TLS 1.2/1.3), **SQLite3** (persistent queue & `pacs_bridge` CLI), and **yaml-cpp** / **nlohmann_json** (or FetchContent/vcpkg)

### Build & Test

```bash
# Configure and build (standalone by default)
cmake --preset standalone
cmake --build --preset standalone --parallel

# Run test suite
ctest --preset standalone --output-on-failure
```

To build integrated against the `kcenon` ecosystem stack (FetchContent enabled by default):

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DBRIDGE_STANDALONE_BUILD=OFF \
  -DBRIDGE_BUILD_FHIR=ON \
  -DBRIDGE_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### CMake Options & Targets

- **Library target**: `pacs_bridge` (`pacs::bridge`)
- **CLI target**: `pacs_bridge_cli` (binary output name `pacs_bridge`, requires SQLite3)
- **Experimental module target**: `pacs_bridge_modules` (`pacs::bridge_modules`, requires CMake 3.28+ and `BRIDGE_BUILD_MODULES=ON`)

| Option | Default | Description |
|--------|---------|-------------|
| `BRIDGE_STANDALONE_BUILD` | `ON` | Standalone build using bundled C++23 `std::expected` / `result_stub.h` adapters |
| `PACS_BRIDGE_USE_FETCHCONTENT` | `ON` | Fetch sibling ecosystem dependencies when standalone is `OFF` |
| `BRIDGE_BUILD_HL7` | `ON` | Enable HL7 v2.x parser, builder, validator, and MLLP transport |
| `BRIDGE_BUILD_FHIR` | `OFF` | Enable FHIR R4 gateway server and outbound EMR adapters |
| `BRIDGE_ENABLE_TLS` | `ON` | Enable OpenSSL 3.x TLS 1.2/1.3 encryption for MLLP and HTTPS |
| `BRIDGE_BUILD_MODULES` | `OFF` | Build experimental `pacs_bridge_modules` C++20 module target (CMake 3.28+) |
| `BRIDGE_BUILD_MONITORING` | `ON` | Enable `monitoring_system` integration when `BRIDGE_STANDALONE_BUILD=OFF` |
| `BRIDGE_BUILD_PACS_INTEGRATION` | `ON` | Enable direct `pacs_system` MWL/MPPS adapter when `BRIDGE_STANDALONE_BUILD=OFF` |
| `BRIDGE_BUILD_TESTS` | `ON` | Build unit and integration test suites |
| `BRIDGE_BUILD_EXAMPLES` | `ON` | Install configuration examples from `examples/config/` |
| `BRIDGE_BUILD_BENCHMARKS` | `OFF` | Build adapter and baseline performance benchmarks |
| `BRIDGE_BUILD_FUZZ` | `OFF` | Build LibFuzzer targets (`hl7_parser`, `mllp_parser`, `fhir_parser`) |

## Architecture & Ecosystem

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/diagrams/ecosystem-self-dark.svg">
  <img src="docs/assets/diagrams/ecosystem-self.svg" alt="kcenon ecosystem topology highlighting pacs_bridge at Tier 6">
</picture>

`pacs_bridge` sits at **Tier 6** of the 14-repository `kcenon` ecosystem. It builds standalone by default (`BRIDGE_STANDALONE_BUILD=ON`) and integrates with the Core stack (`common_system`, `thread_system`, `container_system`, `logger_system`, `network_system`, optional `monitoring_system`/`database_system`), `messaging_system` (experimental), and `pacs_system` in integrated mode.

### Repository Layout

```text
pacs_bridge/
├── include/pacs/bridge/  # Public C++23 headers (protocol/hl7, mllp, fhir, emr, mapping, workflow, router, security)
├── src/                  # Implementation files and C++20 module partition (src/modules/pacs_bridge.cppm)
├── tests/                # Unit, integration, sanitizer, fuzz, and soak tests
├── examples/config/      # Sample YAML configuration profiles (minimal, standard, production)
├── docs/                 # SSOT specifications, user/admin/developer guides, benchmarks, and SVG diagrams
├── CMakeLists.txt        # CMake build definition (v0.2.0.0)
└── vcpkg.json            # Dependency manifest (v0.2.0)
```

## Documentation & Benchmarks

- **SSOT Index & Hub**: [Documentation Portal](docs/index.md) · [Documentation Index (`PBR-*`)](docs/README.md) · [Ecosystem Overview](docs/ECOSYSTEM.md) · [Changelog](CHANGELOG.md)
- **User & Admin Guides**: [Getting Started](docs/user-guide/getting-started.md) · [Configuration](docs/user-guide/configuration.md) · [Message Flows](docs/user-guide/message-flows.md) · [Deployment](docs/admin-guide/deployment.md) · [High Availability](docs/admin-guide/high-availability.md) · [Monitoring](docs/admin-guide/monitoring.md) · [Operations Runbook](docs/operations/runbook.md)
- **API & Developer**: [Architecture](docs/developer/architecture.md) · [Modules](docs/developer/modules.md) · [HL7 Messages](docs/api/hl7-messages.md) · [FHIR OpenAPI](docs/api/fhir-api.yaml) · [Error Codes](docs/api/error-codes.md) · [Integration Guide](docs/integration_guide.md) · [Benchmarks](docs/BENCHMARKS.md) · [Baseline Report](docs/performance/BASELINE.md) · [Contributing](docs/developer/contributing.md)
- **Specifications & V&V**: [PRD](docs/PRD.md) ([KR](docs/PRD.kr.md)) · [SRS](docs/SRS.md) ([KR](docs/SRS.kr.md)) · [SDS](docs/SDS.md) ([KR](docs/SDS.kr.md)) · [Verification](docs/VERIFICATION_REPORT.md) ([KR](docs/VERIFICATION_REPORT.kr.md)) · [Validation](docs/VALIDATION_REPORT.md) ([KR](docs/VALIDATION_REPORT.kr.md))

## License

Licensed under the Apache-2.0 WITH LLVM-exception license — see [LICENSE](LICENSE). Maintained by **kcenon** ([GitHub](https://github.com/kcenon)).
