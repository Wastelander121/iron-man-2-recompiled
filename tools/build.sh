#!/usr/bin/env bash
# The Linux build of out/build/linux-amd64-<config>/iron_man_2, the counterpart of tools/build.ps1. Nothing is started.
# generated/ comes from tools/codegen.ps1 on Windows; codegen does not run here.
#
#   tools/build.sh                   linux-amd64-relwithdebinfo
#   tools/build.sh release           linux-amd64-release (what tools/package-linux.sh packages)
#
# IM2_TRG_DIR names a TRG Launcher checkout and IM2_BUILD_JOBS limits the compile jobs (default 4). Exit codes, as tools/build.ps1:
# 0 success, 1 configure, build or runtime check failed, 2 a prerequisite is missing or unsupported.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="$ROOT/tools/rexglue/linux-amd64"
PATCHED="$ROOT/tools/build-patched-rexruntime.sh"
TRG_REVISION=b384a28c712c9320eea8f9d50639dec49981b6c1
TRG_URL=https://github.com/TekRantGaming/trg-launcher.git

missing() { echo "ERROR: $*" >&2; exit 2; }
fail() { echo "ERROR: $*" >&2; exit 1; }

case "${1:-relwithdebinfo}" in
  relwithdebinfo) CONFIG=RelWithDebInfo ;;
  release) CONFIG=Release ;;
  *) echo "usage: $0 [relwithdebinfo|release]" >&2; exit 2 ;;
esac
PRESET="linux-amd64-${1:-relwithdebinfo}"
BUILD="$ROOT/out/build/$PRESET"

[ "$(uname -s)" = Linux ] || missing "builds on Linux only (tools/build.ps1 is the Windows build)"
for tool in cmake ninja clang-20 clang++-20 git sha256sum realpath; do
  command -v "$tool" >/dev/null || missing "$tool not found (tools/setup-linux-build-env.sh prepares Ubuntu 20.04)"
done
[ -f "$SDK/lib/cmake/rexglue/rexglueConfig.cmake" ] ||
  missing "missing $SDK: extract the pinned rexglue-sdk-<version>-linux-amd64.zip there (docs/building.md)"

find_trg() {
  local candidate
  for candidate in "${IM2_TRG_DIR:-}" "$ROOT/third_party/trg-launcher" \
    "$(dirname "$ROOT")/tmnt-turtles-in-time-reshelled-recompiled/third_party/trg-launcher"; do
    if [ -n "$candidate" ] && [ -f "$candidate/CMakeLists.txt" ]; then
      (cd "$candidate" && pwd)
      return
    fi
  done
  [ -z "${IM2_TRG_DIR:-}" ] || missing "TRG Launcher not found at $IM2_TRG_DIR"
  echo "Fetching TRG Launcher ${TRG_REVISION:0:7} into third_party/trg-launcher..." >&2
  git clone --quiet "$TRG_URL" "$ROOT/third_party/trg-launcher" >&2 || fail "TRG Launcher clone failed"
  git -C "$ROOT/third_party/trg-launcher" checkout --quiet "$TRG_REVISION" >&2 || fail "TRG Launcher checkout failed"
  echo "$ROOT/third_party/trg-launcher"
}

if ! bash "$PATCHED" --check "$SDK" --config "$CONFIG" >/dev/null 2>&1; then
  echo "== Building the patched ReXGlue runtime"
  bash "$PATCHED" "$SDK" || fail "the patched ReXGlue runtime did not build"
fi
bash "$PATCHED" --check "$SDK" --config "$CONFIG" || fail "the patched ReXGlue runtime is not current"
bash "$ROOT/tools/check-guest-code.sh" "$ROOT" || missing "generated/ is not the codegen output for this tree"
TRG="$(find_trg)"

cd "$ROOT"
cmake --preset "$PRESET" -DIM2_BUILD_LAUNCHER=ON -DIM2_REQUIRE_GUEST=ON "-DIM2_TRG_LAUNCHER_DIR=$TRG" \
  "-DIM2_REXGLUE_SDK_DIR=$SDK" -DBUILD_TESTING=OFF || fail "Game configure failed"
echo "Building Iron Man 2 $CONFIG..."
cmake --build "$BUILD" --target iron_man_2_ready --parallel "${IM2_BUILD_JOBS:-4}" || fail "Game build and runtime staging failed"
[ -x "$BUILD/iron_man_2" ] || fail "Build output is missing $BUILD/iron_man_2"

echo
echo "===================================================="
echo " BUILD SUCCESSFUL"
echo "===================================================="
echo "  $BUILD/iron_man_2"
