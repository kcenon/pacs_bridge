---
doc_id: "PBR-PERF-003"
doc_title: "PACS Bridge Benchmarks Overview"
doc_version: "0.2.0"
doc_date: "2026-12-21"
doc_status: "Released"
project: "pacs_bridge"
category: "PERF"
---

# PACS Bridge Benchmarks Overview

> **Version:** 0.2.0.0
> **Language:** **English** | [한국어](BENCHMARKS.kr.md)
> **Detailed Baseline Report:** [performance/BASELINE.md](performance/BASELINE.md) (`PBR-PERF-001`)

---

## Summary of Measured Performance

The authoritative benchmark baseline for `pacs_bridge` is recorded in [performance/BASELINE.md](performance/BASELINE.md) (`PBR-PERF-001`, 2026-12-20, 5-run medians on macOS Darwin arm64, AppleClang 21.0.0 `-O3 -DNDEBUG -std=c++23`). Earlier Phase 5 hardware smoke results are preserved for reference in [archive/performance_report.md](archive/performance_report.md).

### Key Hot-Path Medians (`PBR-PERF-001`)

| Component / Benchmark | Baseline (`origin/main`) | Optimized (`head`) | Speedup | Optimized Throughput |
|---|---:|---:|---:|---:|
| `hl7_parser::parse` | 9,215.4 ns/op | 6,136.4 ns/op | 1.50x | 162,961 ops/s |
| `hl7_parser::parse_segment` | 1,605.7 ns/op | 1,108.5 ns/op | 1.45x | 902,103 ops/s |
| `zero_copy_parser::parse+lookup` | 714.3 ns/op | 413.1 ns/op | 1.73x | 2,420,506 ops/s |
| `work_stealing_queue` push+pop | 25.1 ns/op | 27.9 ns/op | 0.90x | 35,885,176 ops/s |
| `message_router::route` (wildcard) | 1,941.8 ns/op | 236.7 ns/op | 8.20x | 4,224,386 ops/s |
| `message_router::route` (4 threads) | 2,916.5 ns/op | 270.9 ns/op | 10.77x | 3,692,052 ops/s |
| `message_router::route` (regex) | 4,654.7 ns/op | 1,052.3 ns/op | 4.42x | 950,269 ops/s |
| `queue_manager::enqueue` | 96,019.2 ns/op | 56,956.1 ns/op | 1.69x | 17,557 ops/s |
| `queue_manager::dequeue` | 151,009.2 ns/op | 92,988.2 ns/op | 1.62x | 10,754 ops/s |
| `queue_manager::ack` | 98,718.8 ns/op | 58,200.2 ns/op | 1.70x | 17,182 ops/s |
| `study_storage::get_by_uid` (2000) | 5,610.0 ns/op | 140.2 ns/op | 40.01x | 7,134,347 ops/s |
| `study_storage::search(accession)` | 14,439.1 ns/op | 163.8 ns/op | 88.15x | 6,103,739 ops/s |
| `mllp` client->server RTT (8 KB) | 66,537.2 ns/op | 59,679.2 ns/op | 1.11x | 16,756 ops/s |

### SRS Performance Target Alignment (`SRS-PERF`)

| Target ID | Requirement | Reference Target | Measured Evidence (`PBR-PERF-001`) |
|---|---|---|---|
| `NFR-1.1` | Sustained HL7 parse/route throughput | >= 500 msg/s | `hl7_parser::parse` 162,961 ops/s; `message_router::route` 950K-4.22M ops/s |
| `NFR-1.2` | P95 routing/parse latency | < 50 ms | MLLP 8 KB RTT median 59.7 us (0.060 ms) |
| `NFR-1.3` | MWL creation latency | < 100 ms | `test_mwl_adapter_add` median 3.60 ms (2,500,000 ops/s) |
| `NFR-1.4` | Persistent queue operations | High reliability | SQLite WAL enqueue 17,557 ops/s, dequeue 10,754 ops/s |

## Running the Benchmark Suite

Build with `-DBRIDGE_BUILD_BENCHMARKS=ON` in Release mode (matching `.github/workflows/performance-regression.yml` / `.github/workflows/benchmarks.yml`):

```bash
cmake -B build-bench -DCMAKE_BUILD_TYPE=Release \
  -DBRIDGE_BUILD_BENCHMARKS=ON -DBRIDGE_BUILD_TESTS=OFF -DBRIDGE_BUILD_EXAMPLES=OFF \
  -DBRIDGE_BUILD_HL7=ON -DBRIDGE_BUILD_FHIR=OFF
cmake --build build-bench --parallel
ctest --test-dir build-bench --output-on-failure
```

## Related Documentation

- [Baseline Performance Report (EN)](performance/BASELINE.md) (`PBR-PERF-001`)
- [Baseline Performance Report (KR)](performance/BASELINE.kr.md) (`PBR-PERF-002`)
- [Verification Report](VERIFICATION_REPORT.md)
- [Archived Phase 5 Benchmark Report](archive/performance_report.md)
