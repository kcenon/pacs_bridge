# PACS Bridge

**Status: active** | **Source version:** 0.2.0 (no tagged release published yet)

[![CI](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml/badge.svg)](https://github.com/kcenon/pacs_bridge/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0_WITH_LLVM--exception-blue.svg)](LICENSE)

HIS/RIS/EMR integration bridge for [pacs_system](https://github.com/kcenon/pacs_system), translating HL7 v2.x (MLLP) and FHIR R4 workflows to DICOM Modality Worklist (MWL) and MPPS services.

```
┌─────────────────┐     ┌─────────────────┐     ┌─────────────────┐
│ HIS / RIS / EMR │◄───►│   PACS Bridge   │◄───►│   PACS System   │
│  HL7 / FHIR R4  │     │  Gateway Layer  │     │  DICOM Services │
└─────────────────┘     └─────────────────┘     └─────────────────┘
```

## Key Features

- **HL7 v2.x & MLLP Gateway**: ADT, ORM, ORU, SIU parsing/building and Zero-Asio MLLP transport migrated to `network_system` v1.0.0 `tcp_facade` (`#389`).
- **MLLP TLS & Resilience**: Zero-downtime TLS certificate rotation (`mllp_server::reload_tls()`, `#393`), offloaded TLS handshakes with per-IP handshake cap and slowloris protection (`#398`, `#401`), connection-storm resilience tests (`#392`), libFuzzer targets (`#391`), and diagnostic soak CI (`#394`, `#400`, `#403`).
- **DICOM MWL / MPPS & Routing**: HL7-to-DICOM MWL mapping, MPPS N-CREATE/N-SET notification propagation, SQLite-backed reliable outbound queues, multi-gateway failover routing, and exponential-backoff reconnection (`#383`, `#384`).
- **FHIR R4 Gateway & EMR Client**: Implemented FHIR R4 resource server (`-DBRIDGE_BUILD_FHIR=ON`, off by default) and FHIR R4 EMR client (`fhir_client`, OAuth2/SMART-on-FHIR, patient lookup/matching, `result_poster`, `diagnostic_report_builder`, `result_tracker`).
- **Observability & Modern C++**: Prometheus `/metrics` endpoint, OpenTelemetry-style distributed tracing (`tracing/`), C++20 Concepts, and experimental C++20 modules (`-DBRIDGE_BUILD_MODULES=ON`, CMake 3.28+).

## Requirements

`cmake/CompilerFlags.cmake` enforces **C++23** (`std::expected`):

- **C++23 compiler**:
  - GCC 13+ (Linux)
  - AppleClang 15+ (macOS 15 ARM64)
  - Clang 16+ with `libc++` (Linux)
  - MSVC 2022 (`MSVC_VERSION >= 1930`, Windows)
- **CMake 3.20+** (3.28+ for experimental C++20 modules) and **Ninja** (recommended)
- **Optional**: OpenSSL 3.x (`BRIDGE_ENABLE_TLS=ON`), SQLite3 (for `queue_manager`, `workflow`, `bridge_server`), and [kcenon ecosystem](https://github.com/kcenon) dependencies (`BRIDGE_STANDALONE_BUILD=OFF`)

### Verified CI Matrix

| Platform | Compiler | Notes |
|----------|----------|-------|
| Ubuntu 24.04 | GCC 13+ / Clang 16+ | Unit, integration, coverage (`lcov`), diagnostic soak |
| macOS 15 (ARM64) | AppleClang 15+ | Unit and integration suites |
| Windows 2022 | MSVC 2022 | vcpkg integration |

## Building

### Quick Start (Standalone Mode — Default)

```bash
git clone https://github.com/kcenon/pacs_bridge.git
cd pacs_bridge
cmake -B build -DBRIDGE_STANDALONE_BUILD=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

### Full Ecosystem Build (`BRIDGE_STANDALONE_BUILD=OFF`)

Dependencies can be resolved from sibling directories (`common_system`, `thread_system`, `logger_system`, `container_system`, `network_system`, `monitoring_system`, `pacs_system`), via `FetchContent` (`PACS_BRIDGE_USE_FETCHCONTENT=ON`, with per-component `-DPACS_BRIDGE_<COMP>_GIT_TAG=<ref>` overrides from `#395`), or via vcpkg (`CMakePresets.json`: `default`, `debug`, `standalone`, `dev-fetchcontent`, `ci`, `asan`, `tsan`):

```bash
cmake -B build -DBRIDGE_STANDALONE_BUILD=OFF
cmake --build build --parallel
```

### Build Options

| Option | Default | Description |
|--------|---------|-------------|
| `BRIDGE_STANDALONE_BUILD` | `ON` | Build with internal stubs without external kcenon deps |
| `BRIDGE_BUILD_HL7` | `ON` | Build HL7 v2.x gateway module |
| `BRIDGE_BUILD_FHIR` | `OFF` | Build FHIR R4 gateway module (implemented, opt-in) |
| `BRIDGE_BUILD_PACS_INTEGRATION` | `ON` | Enable `pacs_system` MWL/MPPS integration (full build) |
| `BRIDGE_BUILD_MONITORING` | `ON` | Enable `monitoring_system` metrics integration (full build) |
| `BRIDGE_ENABLE_TLS` | `ON` | Enable OpenSSL 3.x TLS support |
| `BRIDGE_BUILD_TESTS` | `ON` | Build Google Test unit and integration suites |
| `BRIDGE_BUILD_EXAMPLES` | `ON` | Build example applications |
| `BRIDGE_BUILD_BENCHMARKS` | `OFF` | Build performance benchmarks |
| `BRIDGE_BUILD_FUZZ` | `OFF` | Build libFuzzer targets (`BRIDGE_FUZZ_STANDALONE=ON` for corpus runner) |
| `BRIDGE_ENABLE_COVERAGE` | `OFF` | Enable `lcov` coverage instrumentation (GCC/Clang) |
| `BRIDGE_BUILD_MODULES` | `OFF` | Build experimental `pacs_bridge_modules` C++20 module target (CMake 3.28+) |
| `PACS_BRIDGE_USE_FETCHCONTENT` | `ON` | Allow `FetchContent` fallback (override tags via `PACS_BRIDGE_<COMP>_GIT_TAG`) |
| `BRIDGE_ENABLE_ASAN` / `TSAN` / `UBSAN` | `OFF` | Enable sanitizer builds (Debug) |

## Configuration & Security Defaults

```yaml
# pacs_bridge.yaml (local loopback development example)
server:
  name: "PACS_BRIDGE"

hl7:
  listener:
    port: 2575
    tls: false          # Plaintext default; set tls: true with cert/key in production
    max_connections: 50
  outbound:
    - name: "RIS"
      host: "ris.hospital.local"
      port: 2576
      retry_count: 3

pacs_system:
  host: "localhost"
  port: 11112
  ae_title: "PACS_BRIDGE"
  called_ae: "PACS_SCP"
```

> **Security / TLS Default Notice:** MLLP listener and outbound connections default to plaintext (`tls: false`) so local development works without certificates. Because HL7 v2.x and FHIR payloads carry Protected Health Information (PHI), production healthcare deployments **must** enable TLS 1.2/1.3 (or mutual TLS) and rotate certificates via `mllp_server::reload_tls()`.

## Project Structure

```
pacs_bridge/
├── include/pacs/bridge/
│   ├── bridge_server.h   # Bridge server orchestration entrypoint
│   ├── protocol/hl7/     # HL7 v2.x parser, builder, validator, ADT/ORM/ORU/SIU handlers
│   ├── hl7/              # HL7 convenience header
│   ├── mllp/             # MLLP client/server (BSD, TLS, network_system facade)
│   ├── fhir/             # FHIR R4 server resources (BRIDGE_BUILD_FHIR=ON)
│   ├── emr/              # FHIR R4 EMR client, OAuth2/SMART, patient lookup, result poster
│   ├── mapping/          # HL7-DICOM and FHIR-DICOM translation
│   ├── router/           # Message routing, failover, SQLite queue manager
│   ├── pacs_adapter/     # MWL client and MPPS handler
│   ├── workflow/         # MPPS -> HL7 -> outbound orchestration
│   ├── messaging/        # messaging_system bus, pipeline, and event adapters
│   ├── tracing/          # Distributed tracing spans and propagation
│   ├── security/         # TLS context/socket, RBAC, audit, rate limiter, input validator
│   ├── monitoring/       # Health checks and Prometheus metrics
│   ├── cache/ config/ concepts/ integration/ performance/ testing/ internal/
├── src/                  # Implementation files and C++20 module partitions (src/modules/)
├── tests/                # Unit and integration tests (ctest -L phase1|phase2|phase5|integration|stress)
├── fuzz/                 # libFuzzer targets
├── benchmarks/           # Adapter and baseline performance benchmarks
├── tools/                # Soak harness config and diagnostic runners
├── examples/ docs/ cmake/
```

## Implementation Status

| Phase | Scope | Status |
|-------|-------|--------|
| Phase 1 | Core HL7 v2.x gateway, MLLP TLS transport, MWL mapping, patient cache | **Implemented** |
| Phase 2 | MPPS handler, bidirectional workflow, SQLite queue, failover router, Prometheus metrics | **Implemented** |
| Phase 3 | FHIR R4 gateway (`Patient`, `ServiceRequest`, `ImagingStudy`, `Subscription`, FHIR-DICOM mapper) | **Implemented** (`BRIDGE_BUILD_FHIR=OFF` default) |
| Phase 4 | Production hardening (Zero-Asio MLLP, `reload_tls`, handshake offload, slowloris/per-IP cap, fuzzing, soak CI) | **In Progress** |
| Phase 5 | EMR FHIR R4 client (OAuth2/SMART, patient lookup/matching, `result_poster`, `diagnostic_report_builder`, `emr_e2e_test`) | **Implemented** |

## Documentation

- **User Guides**: [Getting Started](docs/user-guide/getting-started.md) · [Configuration](docs/user-guide/configuration.md) · [Message Flows](docs/user-guide/message-flows.md) · [Troubleshooting](docs/user-guide/troubleshooting.md)
- **Admin & Ops**: [Deployment](docs/admin-guide/deployment.md) · [High Availability](docs/admin-guide/high-availability.md) · [Monitoring](docs/admin-guide/monitoring.md) · [Backup & Recovery](docs/admin-guide/backup-recovery.md) · [Runbook](docs/operations/runbook.md)
- **API & Developer**: [Architecture](docs/developer/architecture.md) · [Modules](docs/developer/modules.md) · [HL7 Messages](docs/api/hl7-messages.md) · [FHIR OpenAPI](docs/api/fhir-api.yaml) · [Error Codes](docs/api/error-codes.md) · [Integration Guide](docs/integration_guide.md) · [Performance Report](docs/performance_report.md) · [Contributing](docs/developer/contributing.md)
- **Specifications & V&V**: [PRD](docs/PRD.md) ([KR](docs/PRD_KO.md)) · [SRS](docs/SRS.md) ([KR](docs/SRS_KO.md)) · [SDS](docs/SDS.md) ([KR](docs/SDS_KO.md)) · [Verification](docs/VERIFICATION_REPORT.md) ([KR](docs/VERIFICATION_REPORT_KO.md)) · [Validation](docs/VALIDATION_REPORT.md) ([KR](docs/VALIDATION_REPORT_KO.md))
- **Ecosystem**: [Ecosystem Integration](docs/ECOSYSTEM.md) · [kcenon Ecosystem Overview](https://github.com/kcenon/common_system/blob/main/docs/ECOSYSTEM_OVERVIEW.md)

## Ecosystem Integration

`pacs_bridge` sits at **Tier 6** of the 14-repository kcenon C++20 ecosystem. It builds standalone by default (`BRIDGE_STANDALONE_BUILD=ON`) and integrates with the Core stack (`common_system`, `thread_system`, `container_system`, `logger_system`, `network_system`, optional `monitoring_system`/`database_system`), `messaging_system` (experimental), and `pacs_system` in integrated mode, with interoperability tested against `pacs_system` and `dcmtk-docker`.

## License & Author

Licensed under the Apache-2.0 WITH LLVM-exception license — see [LICENSE](LICENSE). Maintained by **kcenon** ([GitHub](https://github.com/kcenon)).
