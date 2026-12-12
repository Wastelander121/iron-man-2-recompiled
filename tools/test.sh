#!/usr/bin/env bash
# The compiled test groups of tools/test.ps1 on Linux, without PowerShell. The groups, their build targets, CTest labels
# and limits are read from the $CompiledGroups table of tools/test.ps1, and the tests build in the same folder,
# out/build/linux-amd64-tests. Nothing opens a window, plays audio or starts the game; every test writes only inside
# its own temporary folder. The script-only checks of tools/test.ps1 read files and run on Windows.
#
#   tools/test.sh --list                  the group names
#   tools/test.sh                         every compiled group
#   tools/test.sh CrashDiagnostics ...    the named groups
#
# IM2_TRG_DIR names a TRG Launcher checkout, IM2_BUILD_JOBS limits the compile jobs (default 4) and
# IM2_LINUX_PREPARED_DIR names a Linux-patched SDK tree for the source checks that read one (NOT RUN without it), and
# IM2_WINDOWS_SDK_SOURCE a Windows-patched tree for the Direct3D 12 source checks, when out/ holds only the Linux one.
# BugReportFeedback starts the Worker's loopback service under node. Exit 1 on a failure, 2 on a missing prerequisite.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TEST_PS1="$ROOT/tools/test.ps1"
BUILD="$ROOT/out/build/linux-amd64-tests"
SDK="$ROOT/tools/rexglue/linux-amd64"
WORKER_DIR="$ROOT/server/iron-man-2-bug-reports"
JOBS="${IM2_BUILD_JOBS:-4}"

missing() { echo "ERROR: $*" >&2; exit 2; }

# One tab-separated "group target label service" line per group of the table; labels may contain '|'.
group_table() {
  local line groups target label service group
  sed -n '/^\$CompiledGroups = @(/,/^)/p' "$TEST_PS1" | grep -E '^[[:space:]]*@\{ Groups = ' | while IFS= read -r line; do
    groups="$(grep -oE 'Groups = [^;]*;' <<<"$line" | grep -oE "'[A-Za-z0-9]+'" | tr -d "'")"
    target="$(sed -nE "s/.*Target = '([^']+)'.*/\1/p" <<<"$line")"
    label="$(sed -nE "s/.*Label = '([^']+)'.*/\1/p" <<<"$line")"
    service=0
    [[ "$line" != *'Service = $true'* ]] || service=1
    for group in $groups; do
      # Installer and XDVDFS share a target; test.ps1 picks the label by group ($InstallerLabel).
      printf '%s\t%s\t%s\t%s\n' "$group" "$target" "${label:-^$(tr 'A-Z' 'a-z' <<<"$group")\$}" "$service"
    done
  done
}

mapfile -t TABLE < <(group_table)
[ "${#TABLE[@]}" -gt 0 ] || missing "no compiled groups found in tools/test.ps1"
if [ "${1:-}" = --list ]; then
  for row in "${TABLE[@]}"; do echo "${row%%$'\t'*}"; done
  exit 0
fi

[ "$(uname -s)" = Linux ] || missing "runs on Linux only (tools/test.ps1 is the Windows runner)"
for tool in cmake ninja ctest clang-20 clang++-20 timeout; do
  command -v "$tool" >/dev/null || missing "$tool not found (tools/setup-linux-build-env.sh prepares Ubuntu 20.04)"
done
[ -f "$SDK/lib/cmake/rexglue/rexglueConfig.cmake" ] || missing "missing $SDK (see docs/building.md)"
bash "$ROOT/tools/build-patched-rexruntime.sh" --check "$SDK" --config RelWithDebInfo ||
  missing "the installed ReXGlue runtime is not the current patched build; run tools/build.sh first"

SELECTED=()
if [ "$#" -eq 0 ]; then
  SELECTED=("${TABLE[@]}")
else
  for name in "$@"; do
    found=""
    for row in "${TABLE[@]}"; do
      [ "${row%%$'\t'*}" != "$name" ] || { SELECTED+=("$row"); found=1; }
    done
    [ -n "$found" ] || { echo "Unknown test group '$name'; tools/test.sh --list names them." >&2; exit 2; }
  done
fi

SERVICE_PID=""
SERVICE_LOG=""
stop_service() {
  if [ -n "$SERVICE_PID" ]; then
    kill "$SERVICE_PID" 2>/dev/null
    wait "$SERVICE_PID" 2>/dev/null
  fi
  SERVICE_PID=""
  [ -z "$SERVICE_LOG" ] || rm -f "$SERVICE_LOG"
  SERVICE_LOG=""
  unset IM2_TEST_REPORT_SERVICE
}
trap stop_service EXIT

start_service() {
  local port _
  command -v node >/dev/null || { echo "node is not installed; the report service tests cannot run." >&2; return 2; }
  SERVICE_LOG="$(mktemp)"
  (cd "$WORKER_DIR" && exec node local/server.js --max-seconds 420) >"$SERVICE_LOG" 2>&1 &
  SERVICE_PID=$!
  for _ in $(seq 200); do
    port="$(sed -nE 's/.*LISTENING 127\.0\.0\.1:([0-9]+).*/\1/p' "$SERVICE_LOG" | head -n 1)"
    if [ -n "$port" ]; then
      export IM2_TEST_REPORT_SERVICE="ws://127.0.0.1:$port/reports"
      echo "Loopback report service on $IM2_TEST_REPORT_SERVICE"
      return 0
    fi
    kill -0 "$SERVICE_PID" 2>/dev/null || break
    sleep 0.1
  done
  echo "The loopback report service did not start." >&2
  stop_service
  return 1
}

cd "$ROOT" || exit 2
CONFIGURE=(-S "$ROOT" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
  -DCMAKE_C_COMPILER=clang-20 -DCMAKE_CXX_COMPILER=clang++-20)
[ -z "${IM2_TRG_DIR:-}" ] || CONFIGURE+=("-DIM2_TRG_LAUNCHER_DIR=$IM2_TRG_DIR")
[ -z "${IM2_WINDOWS_SDK_SOURCE:-}" ] || CONFIGURE+=("-DIM2_SDK_SOURCE_DIR_OVERRIDE=$IM2_WINDOWS_SDK_SOURCE")
if [ ! -f "$BUILD/CMakeCache.txt" ] || ! grep -q '^BUILD_TESTING:BOOL=ON$' "$BUILD/CMakeCache.txt" ||
  { [ -n "${IM2_WINDOWS_SDK_SOURCE:-}" ] &&
    ! grep -qxF "IM2_SDK_SOURCE_DIR_OVERRIDE:PATH=$IM2_WINDOWS_SDK_SOURCE" "$BUILD/CMakeCache.txt"; }; then
  timeout 600 cmake "${CONFIGURE[@]}" || { echo "ERROR: test configure failed" >&2; exit 1; }
fi
TARGETS=()
for row in "${SELECTED[@]}"; do
  IFS=$'\t' read -r _ target _ _ <<<"$row"
  [[ " ${TARGETS[*]} " == *" $target "* ]] || TARGETS+=("$target")
done
echo "Incremental build of ${TARGETS[*]} with $JOBS job(s)"
timeout 1800 cmake --build "$BUILD" --target "${TARGETS[@]}" --parallel "$JOBS" ||
  { echo "ERROR: test build failed" >&2; exit 1; }

FAILED=()
NOT_RUN=()
for row in "${SELECTED[@]}"; do
  IFS=$'\t' read -r group _ label service <<<"$row"
  echo "== $group"
  status=0
  if [ "$service" = 1 ]; then
    start_service || status=$?
  fi
  if [ "$status" -eq 2 ]; then
    echo "NOT RUN: $group (node is required)"
    NOT_RUN+=("$group")
    continue
  elif [ "$status" -ne 0 ]; then
    :
  else
    timeout 1500 ctest --test-dir "$BUILD" -L "$label" --output-on-failure --parallel 1 --no-tests=error --timeout 240 ||
      status=1
  fi
  stop_service
  if [ "$status" -eq 0 ]; then echo "PASS: $group"; else echo "FAIL: $group"; FAILED+=("$group"); fi
done

echo
echo "${#SELECTED[@]} group(s), ${#FAILED[@]} failed${FAILED[*]:+: ${FAILED[*]}}, ${#NOT_RUN[@]} not run${NOT_RUN[*]:+: ${NOT_RUN[*]}}"
[ "${#FAILED[@]}" -eq 0 ] && [ "${#NOT_RUN[@]}" -eq 0 ]
