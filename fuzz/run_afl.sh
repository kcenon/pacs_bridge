#!/usr/bin/env bash
# Run an AFL++ campaign for a pacs_bridge fuzz target inside the Docker image.
set -euo pipefail

TARGET="${1:-fuzz_hl7_parser}"
DURATION="${AFL_DURATION:-3600}"
OUT_DIR="${AFL_OUT_DIR:-/out/${TARGET}}"

case "${TARGET}" in
    fuzz_fhir_bundle_parser)
        CORPUS="/src/fuzz/corpus/fhir"
        DICT="/src/fuzz/fhir.dict"
        ;;
    *)
        CORPUS="/src/fuzz/corpus/hl7"
        DICT="/src/fuzz/hl7.dict"
        ;;
esac

mkdir -p "${OUT_DIR}"
exec afl-fuzz -i "${CORPUS}" -o "${OUT_DIR}" -x "${DICT}" -V "${DURATION}" -- \
    "/build/bin/fuzz/${TARGET}" @@
