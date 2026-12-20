---
doc_id: "PBR-PERF-001"
doc_title: "PACS Bridge Performance Baseline and Optimization Report"
doc_version: "1.0.0"
doc_date: "2026-12-20"
doc_status: "Released"
project: "pacs_bridge"
category: "PERF"
---

# PACS Bridge Performance Baseline and Optimization Report

This document records the measured pre-optimization (`origin/main` at commit `8caee71`) and post-optimization (`perf/tier6-pacs-bridge-optimizations`) benchmark results, concurrency verification, and architectural fixes for `pacs_bridge`.

## Test Environment

| Item | Value |
|---|---|
| OS / Architecture | macOS (Darwin arm64) |
| Compiler | AppleClang 21.0.0 (`-O3 -DNDEBUG -std=c++23`) |
| SQLite / OpenSSL | SQLite 3.54.0 / OpenSSL 3.5.9 |
| Build Configuration | Release out-of-tree (`BRIDGE_STANDALONE_BUILD=ON` and `OFF`) |
| Measurement Protocol | 5 independent runs per suite; medians reported below |

## Hot-Path Microbenchmarks (5-Run Medians)

Measured with a standalone Release harness linking `libpacs_bridge.a` (`-O3 -DNDEBUG`) covering HL7 parsing, zero-copy parsing, lock-free queue operations, message routing, SQLite persistent queuing, FHIR study storage indexing, and MLLP loopback round-trip transport.

| Benchmark | Baseline (`origin/main`) | Optimized (`head`) | Speedup | Base Ops/sec | Head Ops/sec |
|---|---:|---:|---:|---:|---:|
| `hl7_parser::parse` | 9,215.4 ns/op | 6,136.4 ns/op | 1.50x | 108,514 | 162,961 |
| `hl7_parser::parse_segment` | 1,605.7 ns/op | 1,108.5 ns/op | 1.45x | 622,765 | 902,103 |
| `zero_copy_parser::parse+lookup` | 714.3 ns/op | 413.1 ns/op | 1.73x | 1,400,028 | 2,420,506 |
| `work_stealing_queue` push+pop | 25.1 ns/op | 27.9 ns/op | 0.90x | 39,848,575 | 35,885,176 |
| `message_router::route` (wildcard) | 1,941.8 ns/op | 236.7 ns/op | 8.20x | 514,985 | 4,224,386 |
| `message_router::route` (4 threads) | 2,916.5 ns/op | 270.9 ns/op | 10.77x | 342,878 | 3,692,052 |
| `message_router::route` (regex) | 4,654.7 ns/op | 1,052.3 ns/op | 4.42x | 214,836 | 950,269 |
| `queue_manager::enqueue` | 96,019.2 ns/op | 56,956.1 ns/op | 1.69x | 10,415 | 17,557 |
| `queue_manager::dequeue` | 151,009.2 ns/op | 92,988.2 ns/op | 1.62x | 6,622 | 10,754 |
| `queue_manager::ack` | 98,718.8 ns/op | 58,200.2 ns/op | 1.70x | 10,130 | 17,182 |
| `study_storage::get_by_uid` (2000) | 5,610.0 ns/op | 140.2 ns/op | 40.01x | 178,254 | 7,134,347 |
| `study_storage::search(patient)` | 16,891.3 ns/op | 1,001.1 ns/op | 16.87x | 59,202 | 998,919 |
| `study_storage::search(accession)` | 14,439.1 ns/op | 163.8 ns/op | 88.15x | 69,256 | 6,103,739 |
| `study_storage::search(status+mod)` | 216,266.9 ns/op | 131,277.3 ns/op | 1.65x | 4,624 | 7,617 |
| `mllp` client->server RTT (8 KB) | 66,537.2 ns/op | 59,679.2 ns/op | 1.11x | 15,029 | 16,756 |

Notes:
- `work_stealing_queue` transitioned from an unsafe fixed-size overwriting buffer to a Chase-Lev dynamically growable `circular_array` retaining retired arrays safely for concurrent stealers, eliminating overflow loss and undefined behavior (+2.8 ns per push/pop pair at ~35.9M ops/sec).
- Pool teardown latency against unreachable endpoints (`ReliableSenderDestinationTest.AddDestination`) dropped from 35,090 ms to 5,054 ms (-85.6%) by moving `connect()` off `mutex_`, capping retries per cycle, and replacing uninterruptible `sleep_for` with `condition_variable::wait_for`.

## CI Regression Benchmarks (5-Run Medians)

Built with the exact CI `performance-regression.yml` configuration:
`-DCMAKE_BUILD_TYPE=Release -DBRIDGE_BUILD_BENCHMARKS=ON -DBRIDGE_BUILD_TESTS=OFF -DBRIDGE_BUILD_EXAMPLES=OFF -DBRIDGE_BUILD_HL7=ON -DBRIDGE_BUILD_FHIR=OFF`.

| CI Benchmark | Baseline Median Wall Time | Optimized Median Wall Time | Baseline Throughput | Optimized Throughput |
|---|---:|---:|---:|---:|
| `test_database_execute` | 11.56 ms | 10.96 ms | 555,555.56 ops/s | 625,000.00 ops/s |
| `test_database_prepared_statement` | 5.79 ms | 5.29 ms | 1,000,000.00 ops/s | 1,250,000.00 ops/s |
| `test_database_transactions` | 5.71 ms | 5.25 ms | 20,000.00 ops/s | 20,000.00 ops/s |
| `test_database_connection_pool` | 0.37 ms | 0.32 ms | - | - |
| `test_thread_adapter_submit` | 4.05 ms | 4.08 ms | 1,666,666.67 ops/s | 1,666,666.67 ops/s |
| `test_thread_adapter_scaling` | 6.76 ms | 6.86 ms | - | - |
| `test_mwl_adapter_add` | 3.89 ms | 3.60 ms | 1,666,666.67 ops/s | 2,500,000.00 ops/s |
| `test_mwl_adapter_query` | 7.75 ms | 7.43 ms | 285,714.29 ops/s | 285,714.29 ops/s |
| `test_mwl_adapter_get` | 1.94 ms | 1.84 ms | - | - |
| `test_concurrent_database` | 1.26 ms | 1.04 ms | - | - |
| `test_concurrent_mwl` | 20.92 ms | 20.10 ms | 200,000.00 ops/s | 210,526.00 ops/s |
| `test_baseline_database` | 12.58 ms | 12.10 ms | - | - |
| `test_baseline_mpps` | 1.28 ms | 1.24 ms | - | - |
| `test_baseline_mwl` | 414.33 ms | 409.15 ms | - | - |
| `test_performance_targets` | 0.07 ms | 0.07 ms | - | - |

Zero regressions observed across `adapter_benchmark` and `baseline_benchmark`.

## Key Optimizations Implemented

1. **MLLP Transport & Connection Pool (`src/mllp/mllp_client.cpp`, `src/mllp/mllp_server.cpp`, adapter sessions)**:
   - Moved `connect()` and bounded health-check replenishment off `mllp_connection_pool::mutex_` using slot reservations (`pending_creates_`), and switched `health_check_loop()` to interruptible `condition_variable::wait_for`.
   - Shared immutable `std::shared_ptr<SSL_CTX>` across pooled clients and client reconnects.
   - Guarded `bsd_mllp_session` descriptor lifetime until `~bsd_mllp_session()`, stored `std::shared_ptr<session_wrapper>` in `mllp_server` to prevent use-after-free during concurrent `close_session()`, and reaped completed session threads/futures.
   - Replaced per-recv buffer allocations and O(N^2) framing scans with `mllp_session::receive_into()` backed by `performance::message_buffer_pool`, reusable framing buffers, `std::memchr` O(N) cursor state machines, and atomic statistics.

2. **HL7 Parsing, Routing & Lock-Free Primitives (`src/protocol/hl7/hl7_parser.cpp`, `src/router/message_router.cpp`, `src/performance/`)**:
   - Enabled move returns (`std::move(*result)`) in `hl7_parser::parse()` and `parse_segment()`, and used zero-copy `performance::segment_ref` inside `extract_header()`.
   - Pre-compiled all regex fields in `message_router::add_route()`, extracted the MSH header once per `route()` call, replaced `std::mutex` with `std::shared_mutex`, snapshotted matched handlers under `shared_lock` before unlocking and invoking user filters/handlers, converted stats counters to atomics, and gated log formatting behind active logger and level checks.
   - Fixed `work_stealing_queue::push()` overflow using Chase-Lev growable `circular_array` and replaced `zero_copy_parser` per-parse string hash maps with packed 3-character `uint32_t` segment keys and inline arrays for typical HL7 messages.

3. **Persistent Queue & FHIR Study Storage (`src/router/queue_manager.cpp`, `src/fhir/imaging_study_resource.cpp`)**:
   - Replaced shared `static` PRNG + `std::ostringstream` in `queue_manager::generate_message_id()` with `thread_local std::mt19937_64` and stack hex formatting.
   - Added composite indexes `(state, priority, scheduled_at, destination)` and `(destination, state, priority, scheduled_at)`, separated `pending` and ready `retry_scheduled` index-seek arms to eliminate SQLite temp B-tree sorts, and used single-statement `UPDATE/DELETE ... RETURNING` (with transaction fallback when unsupported).
   - Maintained an atomic `queue_depth_` counter and atomic queue statistics to remove redundant `SELECT COUNT(*)` and pre-delete `SELECT` queries.
   - Added secondary UID, patient, and accession indexes plus hoisted case-insensitive comparisons in `in_memory_study_storage`.

## Verification Summary

| Suite / Configuration | Result | Notes |
|---|---|---|
| Release CI CTest (`head_tests`) | 1,055 / 1,055 passed (18 skipped) | Matches CI filter in `.github/workflows/ci.yml`; wall time 110.87s vs 189.33s baseline |
| Standalone Regression Suites (Release) | All passed | `performance_test` 31/31, `imaging_study_resource_test` 22/22, `router_test` 42/42, `mllp_resilience_test` 8/8, `hl7_test` 63/63, `queue_manager_test` 57/57, `benchmark_suite_test` 9/9, `reliable_outbound_sender_test` 28/28 |
| ASan + UBSan (10 suites) | 10 / 10 suites passed (0 findings) | `hl7_test`, `router_test`, `performance_test`, `imaging_study_resource_test`, `concurrency_thread_safety_test`, `queue_manager_test`, `mllp_test`, `mllp_resilience_test`, `mllp_tls_rotation_test`, `reliable_outbound_sender_test` |
| ThreadSanitizer (10 suites) | 10 / 10 suites passed (0 races) | Same 10 suites covering concurrent MLLP, routing, work-stealing queue, and multi-worker SQLite dequeue |
| Ecosystem Mode (`BRIDGE_STANDALONE_BUILD=OFF`) | Passed | `ecosystem_integration_test` 11/11, `router_test` 42/42, `mllp_resilience_test` 8/8, `adapter_benchmark` 13/13 |
| README & Doc Policy | Passed | `test_readme_lint.py` 14 tests OK; `readme_lint.py` PASS; `doc_audit` 0 findings on `BASELINE.md` |
