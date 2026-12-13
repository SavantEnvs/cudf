#!/usr/bin/env bash
#
# mayhem/test.sh — RUN this repo's OWN functional test suite (already built by mayhem/build.sh).
# exit 0 = pass. EDIT per repo. PATCH-grade oracle: after an agent patches the source, the grader
# rebuilds (build.sh) then runs this. DELETE this file if the repo has no meaningful tests.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}

BIN_DIR="$SRC/mayhem/build/bin"
passed=0; failed=0; skipped=0

# 1) Upstream's host-only gtests: the fuzzed Parquet footer code, and row_selection (built by build.sh, unmodified
#    sources, normal flags). Each binary's expected count of tests that run is fixed; a test that
#    never reports (crash, early exit) counts as failed.
#    Two facade tests are skipped: both build their footer with read_written_footer(), which calls
#    cudf::io::write_parquet, libcudf's GPU writer (a .cu reader/writer that cannot run without a GPU):
#      - RealFooterRoundTrip: round-trips a footer produced by write_parquet.
#      - EmptyKeyValueValueWrittenByWriter: checks write_parquet keeps an empty key-value value.
#    Every other facade test (37) and all 8 compact-protocol reader tests run on host buffers.
GPU_ONLY=(ParquetFooterFacadeTest.RealFooterRoundTrip ParquetFooterFacadeTest.EmptyKeyValueValueWrittenByWriter)
run_gtest() {  # run_gtest <binary> <expected run count> [gtest args...]
  local bin="$BIN_DIR/$1" expected=$2; shift 2
  if [ ! -x "$bin" ]; then echo "missing $bin (build.sh did not build it)" >&2; failed=$(( failed + expected )); return; fi
  local out rc ok bad miss
  out=$("$bin" --gtest_color=no "$@" 2>&1); rc=$?
  echo "$out"
  ok=$(grep -cE '^\[       OK \] ' <<<"$out" || true)
  bad=$(grep -cE '^\[  FAILED  \] .* \([0-9]+ ms\)$' <<<"$out" || true)
  miss=$(( expected - ok - bad )); [ "$miss" -gt 0 ] || miss=0
  bad=$(( bad + miss ))
  if [ "$rc" -ne 0 ] && [ "$bad" -eq 0 ]; then bad=1; fi
  passed=$(( passed + ok )); failed=$(( failed + bad ))
}
run_gtest compact_protocol_reader_test 8
run_gtest parquet_footer_facade_test 37 --gtest_filter="-$(IFS=:; echo "${GPU_ONLY[*]}")"
skipped=$(( skipped + ${#GPU_ONLY[@]} ))
# cpp/tests/io/row_selection_test.cpp (ROW_SELECTION_TEST): all 4 tests, host-only
# (src/io/utilities/row_selection.cpp).
run_gtest row_selection_test 4

# 2) Known-answer checks (mayhem/selftest/cudf_selftest.cpp) for the regex compiler, the footer,
#    the Avro container header parser (no upstream host-only Avro test exists), the Parquet
#    ColumnIndex / OffsetIndex / PageHeader (dictionary_page_length) / BloomFilterHeader readers and
#    the ORC PostScript / Footer protobuf reader (their upstream tests read files through the GPU readers).
#    Upstream's regex tests (cpp/tests/strings/*) run device kernels, so they cannot run here.
EXPECTED=22
BIN="$BIN_DIR/cudf_selftest"
if [ ! -x "$BIN" ]; then
  echo "missing $BIN (build.sh did not build it)" >&2; failed=$(( failed + EXPECTED ))
else
  out=$("$BIN" "$SRC" 2>&1); rc=$?
  echo "$out"
  p=$(grep -c '^PASS ' <<<"$out" || true)
  f=$(grep -c '^FAIL ' <<<"$out" || true)
  missing=$(( EXPECTED - p - f )); [ "$missing" -gt 0 ] || missing=0
  f=$(( f + missing ))
  if [ "$rc" -ne 0 ] && [ "$f" -eq 0 ]; then f=1; fi
  passed=$(( passed + p )); failed=$(( failed + f ))
fi

emit_ctrf cudf-gtest+selftest "$passed" "$failed" "$skipped"
