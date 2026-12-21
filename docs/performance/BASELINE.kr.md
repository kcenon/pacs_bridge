---
doc_id: "PBR-PERF-002"
doc_title: "PACS Bridge 성능 베이스라인 및 최적화 보고서"
doc_version: "0.2.0"
doc_date: "2026-12-20"
doc_status: "Released"
project: "pacs_bridge"
category: "PERF"
---

# PACS Bridge 성능 베이스라인 및 최적화 보고서

> **언어:** [English](BASELINE.md) | **한국어**

이 문서는 `pacs_bridge`의 최적화 이전(`origin/main`, 커밋 `8caee71`)과 최적화 이후(`perf/tier6-pacs-bridge-optimizations`) 벤치마크 측정 결과, 동시성 검증 결과 및 아키텍처 개선 사항을 기록합니다.

## 테스트 환경

| 항목 | 값 |
|---|---|
| OS / 아키텍처 | macOS (Darwin arm64) |
| 컴파일러 | AppleClang 21.0.0 (`-O3 -DNDEBUG -std=c++23`) |
| SQLite / OpenSSL | SQLite 3.54.0 / OpenSSL 3.5.9 |
| 빌드 설정 | Release out-of-tree (`BRIDGE_STANDALONE_BUILD=ON` 및 `OFF`) |
| 측정 프로토콜 | 스위트당 5회 독립 실행의 중앙값(median) 보고 |

## 핫패스(Hot-Path) 마이크로벤치마크 (5회 중앙값)

`libpacs_bridge.a`(`-O3 -DNDEBUG`)를 링크한 독립형(Standalone) Release 하네스로 HL7 파싱, 제로 카피 파싱, 락-프리 큐 연산, 메시지 라우팅, SQLite 영속 큐, FHIR 스터디 스토리지 인덱싱, MLLP 루프백 왕복 전송을 측정했습니다.

| 벤치마크 | 베이스라인 (`origin/main`) | 최적화 (`head`) | 속도 향상 | 기준 Ops/sec | 최적화 Ops/sec |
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

참고:
- `work_stealing_queue`는 고정 크기 덮어쓰기 버퍼에서 동시 스틸러를 위해 회수된 배열을 안전하게 유지하는 Chase-Lev 동적 확장 `circular_array`로 전환되어 오버플로 손실과 미정의 동작을 제거했습니다(push/pop 쌍당 +2.8 ns, ~35.9M ops/sec).
- 도달 불가능한 엔드포인트에 대한 풀 종료 지연 시간(`ReliableSenderDestinationTest.AddDestination`)은 `mutex_` 외부로 `connect()` 이동, 주기당 재시도 횟수 상한 적용, 중단 불가능한 `sleep_for`를 `condition_variable::wait_for`로 대체하여 35,090 ms에서 5,054 ms로(-85.6%) 단축되었습니다.

## CI 회귀 벤치마크 (5회 중앙값)

CI `performance-regression.yml`의 정확한 설정으로 빌드했습니다:
`-DCMAKE_BUILD_TYPE=Release -DBRIDGE_BUILD_BENCHMARKS=ON -DBRIDGE_BUILD_TESTS=OFF -DBRIDGE_BUILD_EXAMPLES=OFF -DBRIDGE_BUILD_HL7=ON -DBRIDGE_BUILD_FHIR=OFF`.

| CI 벤치마크 | 베이스라인 중앙값 시간 | 최적화 중앙값 시간 | 베이스라인 처리량 | 최적화 처리량 |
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

`adapter_benchmark` 및 `baseline_benchmark` 전반에서 회귀가 관찰되지 않았습니다.

## 구현된 주요 최적화

1. **MLLP 전송 및 연결 풀 (`src/mllp/mllp_client.cpp`, `src/mllp/mllp_server.cpp`, 어댑터 세션)**:
   - 슬롯 예약(`pending_creates_`)을 사용해 `connect()` 및 제한된 헬스 체크 보충을 `mllp_connection_pool::mutex_` 외부로 이동하고, `health_check_loop()`를 중단 가능한 `condition_variable::wait_for`로 전환했습니다.
   - 풀링된 클라이언트와 재연결 간에 불변 `std::shared_ptr<SSL_CTX>`를 공유합니다.
   - `~bsd_mllp_session()`까지 디스크립터 수명을 보호하고, `mllp_server`에 `std::shared_ptr<session_wrapper>`를 저장해 동시 `close_session()` 중 use-after-free를 방지하며 완료된 세션 스레드/퓨처를 회수합니다.
   - 수신마다 버퍼를 할당하고 O(N^2) 프레이밍 스캔을 수행하던 구조를 `performance::message_buffer_pool` 기반 `mllp_session::receive_into()`, 재사용 프레이밍 버퍼, `std::memchr` O(N) 커서 상태 머신, 원자적 통계 카운터로 교체했습니다.

2. **HL7 파싱, 라우팅 및 락-프리 프리미티브 (`src/protocol/hl7/hl7_parser.cpp`, `src/router/message_router.cpp`, `src/performance/`)**:
   - `hl7_parser::parse()` 및 `parse_segment()`에서 이동 반환(`std::move(*result)`)을 활성화하고 `extract_header()` 내부에서 제로 카피 `performance::segment_ref`를 사용했습니다.
   - `message_router::add_route()`에서 모든 정규식 필드를 사전 컴파일하고, `route()` 호출당 MSH 헤더를 한 번만 추출하며, `std::mutex`를 `std::shared_mutex`로 교체하고 `shared_lock` 하에 매칭 핸들러 스냅샷을 만든 뒤 잠금을 해제하고 필터/핸들러를 호출하도록 개선했습니다. 통계 카운터는 원자적 연산으로 바꾸고 로그 포매팅은 활성 로거 및 레벨 확인 후에만 실행합니다.
   - `work_stealing_queue::push()` 오버플로를 Chase-Lev 확장 가능 `circular_array`로 해결하고, `zero_copy_parser`의 파싱당 문자열 해시 맵을 3문자 압축 `uint32_t` 세그먼트 키와 일반 HL7 메시지용 인라인 배열로 교체했습니다.

3. **영속 큐 및 FHIR 스터디 스토리지 (`src/router/queue_manager.cpp`, `src/fhir/imaging_study_resource.cpp`)**:
   - `queue_manager::generate_message_id()`의 공유 `static` PRNG 및 `std::ostringstream`을 `thread_local std::mt19937_64`와 스택 16진수 포매팅으로 교체했습니다.
   - 복합 인덱스 `(state, priority, scheduled_at, destination)` 및 `(destination, state, priority, scheduled_at)`을 추가하고, `pending`과 준비된 `retry_scheduled` 인덱스 탐색 분기를 분리해 SQLite 임시 B-tree 정렬을 제거했으며, 단일 문장 `UPDATE/DELETE ... RETURNING`(미지원 시 트랜잭션 폴백)을 적용했습니다.
   - 원자적 `queue_depth_` 카운터와 원자적 큐 통계를 유지해 불필요한 `SELECT COUNT(*)` 및 삭제 전 `SELECT` 쿼리를 제거했습니다.
   - `in_memory_study_storage`에 보조 UID, 환자, Accession 인덱스와 호이스팅된 대소문자 구분 없는 비교를 추가했습니다.

## 검증 요약

| 스위트 / 설정 | 결과 | 비고 |
|---|---|---|
| Release CI CTest (`head_tests`) | 1,055 / 1,055 통과 (18 skipped) | `.github/workflows/ci.yml` CI 필터와 일치; 실행 시간 110.87초(기준 189.33초 대비) |
| 독립형 회귀 스위트 (Release) | 전체 통과 | `performance_test` 31/31, `imaging_study_resource_test` 22/22, `router_test` 42/42, `mllp_resilience_test` 8/8, `hl7_test` 63/63, `queue_manager_test` 57/57, `benchmark_suite_test` 9/9, `reliable_outbound_sender_test` 28/28 |
| ASan + UBSan (10개 스위트) | 10 / 10 스위트 통과 (발견 0건) | `hl7_test`, `router_test`, `performance_test`, `imaging_study_resource_test`, `concurrency_thread_safety_test`, `queue_manager_test`, `mllp_test`, `mllp_resilience_test`, `mllp_tls_rotation_test`, `reliable_outbound_sender_test` |
| ThreadSanitizer (10개 스위트) | 10 / 10 스위트 통과 (레이스 0건) | 동시 MLLP, 라우팅, work-stealing 큐, 다중 워커 SQLite 디큐를 포함한 동일 10개 스위트 |
| 에코시스템 통합 모드 (`BRIDGE_STANDALONE_BUILD=OFF`) | 통과 | `ecosystem_integration_test` 11/11, `router_test` 42/42, `mllp_resilience_test` 8/8, `adapter_benchmark` 13/13 |
| README 및 문서 정책 | 통과 | `test_readme_lint.py` 14개 테스트 통과; `readme_lint.py` 통과; `BASELINE.md`에 대한 `doc_audit` 발견 0건 |
