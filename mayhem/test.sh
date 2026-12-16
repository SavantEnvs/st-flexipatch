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

# st ships no test suite, so the oracle is a known-answer suite over st's terminal emulation:
# each mayhem/tests/<case>.in (6-byte geometry header + a byte stream: text, SGR, cursor motion,
# scroll regions, erase/insert/delete, REP, UTF-8 wide glyphs, alt screen, DECALN, OSC title and
# colours, sixel, resize/reflow, scrollback + selection) is fed through st's tty input path by the
# ST_DUMP build of the harness that build.sh produced, and its final screen, cursor, title/colour
# callbacks and selection text must match <case>.<binary>.expected byte for byte. Both patch
# configurations are checked (classic scrollback and REFLOW_PATCH).
passed=0; failed=0
for bin in st_term st_term_reflow; do
  exe="$SRC/mayhem/build/$bin-dump"
  if [ ! -x "$exe" ]; then
    echo "FAIL: $exe missing — mayhem/build.sh must build it" >&2
    failed=$((failed + 1)); continue
  fi
  for in in "$SRC"/mayhem/tests/*.in; do
    name="$(basename "$in" .in)"
    exp="$SRC/mayhem/tests/$name.$bin.expected"
    if got="$(cd "${TMPDIR:-/tmp}" && "$exe" "$in" 2>/dev/null)" && [ -s "$exp" ] \
       && [ "$got" = "$(cat "$exp")" ]; then
      passed=$((passed + 1))
    else
      echo "FAIL: $bin $name"; diff <(printf '%s\n' "$got") "$exp" | head -20
      failed=$((failed + 1))
    fi
  done
done
echo "known-answer screens: $passed passed, $failed failed"
emit_ctrf "st-screen-golden" "$passed" "$failed" 0
