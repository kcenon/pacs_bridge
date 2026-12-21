---
doc_id: "PBR-INTR-001"
doc_title: "Ecosystem Integration"
doc_version: "1.0.0"
doc_date: "2026-12-21"
doc_status: "Released"
project: "pacs_bridge"
category: "INTR"
---

# Ecosystem Integration

## Position in kcenon Ecosystem

- **Tier:** 6 (Medical Applications & Bridges)
- **Lifecycle Status:** `active`
- **Role:** C++23 HIS/RIS/EMR integration gateway translating HL7 v2.x (MLLP) and FHIR R4 clinical workflows to DICOM Modality Worklist (MWL) and MPPS services.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/diagrams/ecosystem-self-dark.svg">
  <img src="assets/diagrams/ecosystem-self.svg" alt="kcenon ecosystem topology highlighting pacs_bridge at Tier 6">
</picture>

## Dependencies

By default, `pacs_bridge` builds in **standalone mode** (`BRIDGE_STANDALONE_BUILD=ON`) using C++23 `std::expected` and bundled `internal/result_stub.h` adapters with no external kcenon ecosystem build dependencies.

In **integrated mode** (`BRIDGE_STANDALONE_BUILD=OFF`), `pacs_bridge` connects to the kcenon ecosystem stack:

| System | Requirement | Purpose |
|--------|-------------|---------|
| [common_system](https://github.com/kcenon/common_system) | Required (integrated mode) | Core interfaces (`IExecutor`, `ILogger`, `IMonitor`), event bus, `Result<T>` |
| [thread_system](https://github.com/kcenon/thread_system) | Required (integrated mode) | Thread pools and concurrent task scheduling |
| [container_system](https://github.com/kcenon/container_system) | Required (integrated mode) | Type-safe containers and data serialization |
| [logger_system](https://github.com/kcenon/logger_system) | Required (integrated mode) | Async logging and audit trail integration |
| [network_system](https://github.com/kcenon/network_system) | Required (integrated mode) | Zero-Asio C++20 TCP/TLS transport for MLLP and HTTP |
| [messaging_system](https://github.com/kcenon/messaging_system) | Required (integrated mode) | Message routing, queuing, and pub/sub integration |
| [pacs_system](https://github.com/kcenon/pacs_system) | Required (integrated mode) | DICOM Modality Worklist (MWL) and MPPS integration (`BRIDGE_BUILD_PACS_INTEGRATION`) |
| [monitoring_system](https://github.com/kcenon/monitoring_system) | Optional (default ON in integrated mode) | Prometheus metrics, distributed tracing, and health checks (`BRIDGE_BUILD_MONITORING`) |
| [database_system](https://github.com/kcenon/database_system) | Optional | Database persistence backend |

## Dependent Systems & Interop Peers

`pacs_bridge` is a top-level Tier 6 medical gateway application with no downstream C++ library dependents.

| System | Relationship | Notes |
|--------|--------------|-------|
| [pacs_system](https://github.com/kcenon/pacs_system) | Interop peer & integration target | Primary DICOM PACS target for MWL and MPPS workflows |
| [dcmtk-docker](https://github.com/kcenon/dcmtk-docker) | Integration test peer | Dockerized DCMTK PACS/MWL peer for DICOM interoperability testing |

## All Ecosystem Systems

| Tier | System | Status | Description | Repository |
|------|--------|--------|-------------|------------|
| 0 | common_system | `active` | Foundation interfaces, `Result<T>`, DI, resilience | [Repo](https://github.com/kcenon/common_system) |
| 1 | thread_system | `active` | Thread pools, DAG scheduling, lock-free queues | [Repo](https://github.com/kcenon/thread_system) |
| 1 | container_system | `active` | Type-safe containers and serialization | [Repo](https://github.com/kcenon/container_system) |
| 2 | logger_system | `active` | Async logging, pluggable writers, encryption | [Repo](https://github.com/kcenon/logger_system) |
| 3 | monitoring_system | `active` | Metrics, distributed tracing, health monitoring | [Repo](https://github.com/kcenon/monitoring_system) |
| 3 | database_system | `active` | Multi-backend DAL (PostgreSQL, MySQL, SQLite, MongoDB, Redis) | [Repo](https://github.com/kcenon/database_system) |
| 4 | network_system | `active` | Zero-Asio C++20 networking (TCP/TLS, UDP/DTLS, QUIC, HTTP/1-3, WebSocket, gRPC) | [Repo](https://github.com/kcenon/network_system) |
| 5 | messaging_system | `experimental` | Pub/sub, request/reply, event streaming, pipelines | [Repo](https://github.com/kcenon/messaging_system) |
| 5 | file_trans_system | `active` | Chunk-based streaming file transfer with LZ4 & AES-256-GCM | [Repo](https://github.com/kcenon/file_trans_system) |
| 5 | pacs_system | `active` | Native C++20 DICOM PACS (DIMSE, DICOMweb, codecs, IHE) | [Repo](https://github.com/kcenon/pacs_system) |
| 6 | **pacs_bridge** *(Current)* | `active` | HIS/RIS HL7 v2 / FHIR R4 gateway for PACS | [Repo](https://github.com/kcenon/pacs_bridge) |
| 6 | dicom_viewer | `active` | Headless DICOM server + web viewer (3D/MPR, PACS integration) | [Repo](https://github.com/kcenon/dicom_viewer) |
| Infra | vcpkg-registry | `active` | Public vcpkg custom registry for Core 8 packages | [Repo](https://github.com/kcenon/vcpkg-registry) |
| Infra | dcmtk-docker | `active` | Dockerized DCMTK PACS integration test environment | [Repo](https://github.com/kcenon/dcmtk-docker) |

## Ecosystem Overview

See [kcenon Ecosystem Overview](https://github.com/kcenon/common_system/blob/main/docs/ECOSYSTEM_OVERVIEW.md) for the complete 14-repository dependency graph, version compatibility matrix, and vcpkg baseline guide.
