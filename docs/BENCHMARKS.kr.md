---
doc_id: "PBR-PERF-004"
doc_title: "PACS Bridge 벤치마크 개요"
doc_version: "0.2.0"
doc_date: "2026-12-21"
doc_status: "Released"
project: "pacs_bridge"
category: "PERF"
---

# PACS Bridge 벤치마크 개요

> **버전:** 0.2.0.0
> **언어:** [English](BENCHMARKS.md) | **한국어**
> **상세 베이스라인 보고서:** [performance/BASELINE.kr.md](performance/BASELINE.kr.md) (`PBR-PERF-002`)

---

## 측정 성능 요약

`pacs_bridge`의 공식 성능 베이스라인은 [performance/BASELINE.md](performance/BASELINE.md) (`PBR-PERF-001`, 2026-12-20, macOS Darwin arm64, AppleClang 21.0.0 `-O3 -DNDEBUG -std=c++23`, 스위트당 5회 중앙값) 및 한국어 번역본 [performance/BASELINE.kr.md](performance/BASELINE.kr.md) (`PBR-PERF-002`)에 기록되어 있습니다. 초기 Phase 5 보고서는 [archive/performance_report.md](archive/performance_report.md)에 아카이브되어 있습니다.

### 주요 핫패스 중앙값 (`PBR-PERF-001`)

| 컴포넌트 / 벤치마크 | 베이스라인 (`origin/main`) | 최적화 (`head`) | 속도 향상 | 최적화 처리량 |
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

### SRS 성능 목표 정합성 (`SRS-PERF`)

| 목표 ID | 요구사항 | 기준 목표 | 측정 근거 (`PBR-PERF-001`) |
|---|---|---|---|
| `NFR-1.1` | 지속 HL7 파싱/라우팅 처리량 | >= 500 msg/s | `hl7_parser::parse` 162,961 ops/s; `message_router::route` 950K-4.22M ops/s |
| `NFR-1.2` | P95 라우팅/파싱 지연 시간 | < 50 ms | MLLP 8 KB RTT 중앙값 59.7 us (0.060 ms) |
| `NFR-1.3` | MWL 생성 지연 시간 | < 100 ms | `test_mwl_adapter_add` 중앙값 3.60 ms (2,500,000 ops/s) |
| `NFR-1.4` | 영속 큐 처리 | 고신뢰 전달 | SQLite WAL enqueue 17,557 ops/s, dequeue 10,754 ops/s |

## 벤치마크 스위트 실행 방법

`.github/workflows/performance-regression.yml` 및 `.github/workflows/benchmarks.yml`과 동일한 Release 모드로 `-DBRIDGE_BUILD_BENCHMARKS=ON`을 활성화해 빌드합니다:

```bash
cmake -B build-bench -DCMAKE_BUILD_TYPE=Release \
  -DBRIDGE_BUILD_BENCHMARKS=ON -DBRIDGE_BUILD_TESTS=OFF -DBRIDGE_BUILD_EXAMPLES=OFF \
  -DBRIDGE_BUILD_HL7=ON -DBRIDGE_BUILD_FHIR=OFF
cmake --build build-bench --parallel
ctest --test-dir build-bench --output-on-failure
```

## 관련 문서

- [성능 베이스라인 보고서 (KR)](performance/BASELINE.kr.md) (`PBR-PERF-002`)
- [성능 베이스라인 보고서 (EN)](performance/BASELINE.md) (`PBR-PERF-001`)
- [검증 보고서](VERIFICATION_REPORT.kr.md)
- [아카이브: Phase 5 벤치마크 보고서](archive/performance_report.md)
