#!/usr/bin/env bash
# Continuous soak driver for pacs_bridge (Tier A CI diagnostic & Tier B 24h Docker soak).
# Runs mllp_resilience_test and mllp_tls_rotation_test in a loop until SIGTERM/SIGINT.
set -euo pipefail

BUILD_DIR="${1:-build-soak}"
RESILIENCE_BIN="${BUILD_DIR}/bin/mllp_resilience_test"
TLS_ROT_BIN="${BUILD_DIR}/bin/mllp_tls_rotation_test"

if [[ ! -x "${RESILIENCE_BIN}" || ! -x "${TLS_ROT_BIN}" ]]; then
  echo "Error: soak binaries not found in ${BUILD_DIR}/bin" >&2
  exit 2
fi

STOP=0
CHILD_PID=""
# Ignore SIGPIPE so child socket stress tests observe EPIPE instead of exiting 141 on Linux
trap '' PIPE
handle_stop() {
  STOP=1
  if [[ -n "${CHILD_PID}" ]]; then
    kill -TERM "${CHILD_PID}" 2>/dev/null || true
  fi
}
trap handle_stop TERM INT

run_step() {
  local step_log
  step_log="$(mktemp)"
  "$@" > "${step_log}" 2>&1 &
  CHILD_PID=$!
  local rc=0
  wait "${CHILD_PID}" || rc=$?
  CHILD_PID=""
  if [[ "${STOP}" -ne 0 ]]; then
    rm -f "${step_log}"
    return 0
  fi
  if [[ "${rc}" -ne 0 ]]; then
    echo "[soak] step failed (rc=${rc}): $*" >&2
    cat "${step_log}" >&2
  fi
  rm -f "${step_log}"
  return "${rc}"
}

ITER=0
while [[ "${STOP}" -eq 0 ]]; do
  ITER=$((ITER + 1))
  run_step "${RESILIENCE_BIN}"
  [[ "${STOP}" -ne 0 ]] && break
  run_step "${TLS_ROT_BIN}"
  if (( ITER % 5 == 0 )); then
    echo "[soak] completed ${ITER} iterations"
  fi
done

echo "[soak] clean shutdown after ${ITER} iterations"
exit 0
