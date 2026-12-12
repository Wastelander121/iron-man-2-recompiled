#!/usr/bin/env bash
# Builds the ReXGlue Linux runtime from the pinned source with this project's patches and installs it into an extracted
# linux-amd64 SDK folder: the modular libraries of ReXGlue v0.13.1 (Release and RelWithDebInfo), the Vulkan GPU plugin
# among them. Which stack and baseline apply is selected in one place, patches/rexglue-sdk-stack.env
# (tools/rexglue-stack.sh).
#
#   tools/build-patched-rexruntime.sh SDK_DIR [WORK_DIR]    build and install (network needed the first time)
#   tools/build-patched-rexruntime.sh --check SDK_DIR [--config CONFIG] [--staged DIR]   verify only
#   tools/build-patched-rexruntime.sh --list                print the patches applied here, in order, and the fingerprint
#
# --check verifies the patched libraries in SDK_DIR and, with --staged, that DIR holds the SDK's runtime libraries of
# CONFIG (Debug, RelWithDebInfo or Release; default Release). The Debug libraries stay stock, so for Debug only the
# staged copies are checked. A runtime that has not been built yet is reported as such, never as current.
# WORK_DIR holds the fetched source and its build (default: out/rexglue-sdk-<version>-<commit> in this repository;
# IM2_SDK_SOURCE is an optional override). Needs git, clang-20, clang++-20, cmake 3.25+, ninja and binutils.
# The glibc 2.31 baseline is checked on the packaged files (tools/check-glibc-baseline.sh), not here.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=rexglue-stack.sh
. "$ROOT/tools/rexglue-stack.sh"
STACK="$(rexglue_stack_name "$ROOT")" || exit 1
PATCH_DIR="$ROOT/patches/$STACK"
BASELINE_FILE="$PATCH_DIR/baseline.env"
PATCH_PLATFORM=linux
STAMP_NAME=rexruntime-patch.txt
# How the patched files are built; part of the fingerprint, so changing them invalidates the installed files.
CC=clang-20
CXX=clang++-20
BUILD_FLAGS=-march=x86-64-v2
LINK_RPATH='$ORIGIN:$ORIGIN/../lib'
BUILD_CONFIGS=(RelWithDebInfo Release)
# Libraries a ReXGlue library may need besides the ones this script manages.
SYSTEM_NEEDED=(libc.so.6 libm.so.6 libstdc++.so.6 libgcc_s.so.1 ld-linux-x86-64.so.2 libdl.so.2 libpthread.so.0 librt.so.1
  libX11.so.6 libX11-xcb.so.1 libxcb.so.1 libwayland-client.so.0)

fail() { echo "ERROR: $*" >&2; exit 1; }
baseline() { rexglue_baseline "$BASELINE_FILE" "$1"; }
SDK_VERSION="$(baseline SDK_VERSION)"
SDK_TAG="$(baseline SDK_TAG)"
SDK_COMMIT="$(baseline SDK_COMMIT)"
SDK_REPO="$(baseline SDK_REPO)"
[ -n "$SDK_VERSION" ] && [ -n "$SDK_TAG" ] && [ -n "$SDK_COMMIT" ] && [ -n "$SDK_REPO" ] ||
  fail "patches/$STACK/baseline.env lacks the SDK pin"
sha() { sha256sum "$1" | cut -d' ' -f1; }
text_sha() { sha256sum | cut -d' ' -f1; }
join_by() { local IFS="$1"; shift; echo "$*"; }

# The managed libraries. LIBS are the paths in the SDK folder for Release and RelWithDebInfo; PATCHED_LIBS are those a
# patched install must not share with the stock release; BUILD_TARGETS are the CMake targets that produce them.
rexglue_runtime_modular "$BASELINE_FILE" ||
  fail "patches/$STACK is not a modular ReXGlue stack; this script builds the modular runtime only. Select the stack in patches/rexglue-sdk-stack.env"
MODULAR=1
LIBS=()
PATCHED_LIBS=()
BUILD_TARGETS=()
if [ "$MODULAR" = 1 ]; then
  omits=",$(baseline SDK_RELEASE_OMITS),"
  patched=",$(baseline SDK_LINUX_PATCHED_MODULES),"
  for module in $(baseline SDK_LINUX_MODULES | tr ',' ' '); do
    target="$module"
    [ "$module" != SDL3 ] || target=SDL3-shared
    BUILD_TARGETS+=("$target")
    for suffix in "" rd; do
      case "$omits" in *",$module,"*) [ -n "$suffix" ] || continue ;; esac
      if [ "$module" = SDL3 ]; then file="libSDL3$suffix.so.0"; else file="lib$module$suffix.so"; fi
      LIBS+=("lib/$file")
      case "$patched" in *",$module,"*) PATCHED_LIBS+=("lib/$file") ;; esac
    done
  done
  for static in $(baseline SDK_LINUX_STATIC_LIBS | tr ',' ' '); do
    BUILD_TARGETS+=("$static")
    LIBS+=("lib/lib$static.a" "lib/lib${static}rd.a")
  done
fi
[ "${#LIBS[@]}" -gt 0 ] || fail "patches/$STACK/baseline.env lists no Linux libraries"

# The patches in the order they are applied: NNNN-name.patch applies everywhere, NNNN-name.windows.patch only on
# Windows and NNNN-name.linux.patch only here. Sorted by name; the numbers are unique, so the order is unambiguous.
PATCHES=()
collect_patches() {
  local file name number
  local -A numbers=()
  local -a names=()
  shopt -s nullglob
  for file in "$PATCH_DIR"/*.patch; do
    name="${file##*/}"
    [[ "$name" =~ ^([0-9]{4})-[a-z0-9]+(-[a-z0-9]+)*(\.(windows|linux))?\.patch$ ]] ||
      fail "patches/$STACK/$name is not named NNNN-name[.windows|.linux].patch"
    number="${BASH_REMATCH[1]}"
    [ -z "${numbers[$number]:-}" ] ||
      fail "patches/$STACK/$name and ${numbers[$number]} share the number $number"
    numbers[$number]="$name"
    case "$name" in
      *.windows.patch) ;;
      *) names+=("$name") ;;
    esac
  done
  shopt -u nullglob
  [ "${#names[@]}" -gt 0 ] || fail "no patches in patches/$STACK"
  mapfile -t PATCHES < <(printf '%s\n' "${names[@]}" | LC_ALL=C sort)
}
collect_patches

# One sha256sum call for the whole series: a process per patch is slow where forks are (Git for Windows).
declare -A PATCH_HASH=()
while read -r hash name; do PATCH_HASH["${name#\*}"]="$hash"; done < <(cd "$PATCH_DIR" && sha256sum -- "${PATCHES[@]}")

compiler() { "$CXX" --version | sed -n 1p; }
patch_names() { join_by , "${PATCHES[@]}"; }
patch_set_sha() {  # every patch's name and hash, in order
  local name
  for name in "${PATCHES[@]}"; do echo "$name ${PATCH_HASH[$name]}"; done | text_sha
}
HEADER_LEAVES_CACHE=""
header_leaves() {  # the SDK headers the patches add or change (modular stacks only)
  if [ -z "$HEADER_LEAVES_CACHE" ]; then HEADER_LEAVES_CACHE="$(header_leaves_compute)"; fi
  [ -z "$HEADER_LEAVES_CACHE" ] || echo "$HEADER_LEAVES_CACHE"
}
header_leaves_compute() {
  local name
  [ "$MODULAR" = 1 ] || return 0
  (cd "$PATCH_DIR" && sed -n 's|^diff --git a/\(include/rex/[^ ]*\) b/.*|\1|p' "${PATCHES[@]}") | LC_ALL=C sort -u
}
stock_pattern() { if [ "$MODULAR" = 1 ]; then echo '^SHA256_lib/lib'; else echo '^SHA256_lib/librex'; fi; }
INPUTS_SHA_CACHE=""
inputs_sha() {  # everything the installed files are built from
  if [ -n "$INPUTS_SHA_CACHE" ]; then echo "$INPUTS_SHA_CACHE"; return; fi
  INPUTS_SHA_CACHE="$(inputs_sha_compute)"
  echo "$INPUTS_SHA_CACHE"
}
inputs_sha_compute() {
  {
    echo "sdk_version=$SDK_VERSION"
    echo "sdk_tag=$SDK_TAG"
    echo "sdk_commit=$SDK_COMMIT"
    echo "platform=$PATCH_PLATFORM"
    echo "compiler=$(compiler)"
    echo "build_flags=$BUILD_FLAGS"
    echo "link_rpath=$LINK_RPATH"
    echo "stock_files=$(grep -E "$(stock_pattern)" "$BASELINE_FILE" | tr -d '\r' | LC_ALL=C sort | text_sha || true)"
    echo "build_targets=$(join_by , "${BUILD_TARGETS[@]}")"
    echo "build_configs=$(join_by , "${BUILD_CONFIGS[@]}")"
    if [ "$MODULAR" = 1 ]; then
      echo "layout=modular"
      echo "layout_files=$(join_by , "${LIBS[@]}")"
      echo "layout_patched=$(join_by , "${PATCHED_LIBS[@]}")"
      echo "layout_headers=$(header_leaves | tr '\n' ',')"
    fi
    local name
    for name in "${PATCHES[@]}"; do echo "patch $name ${PATCH_HASH[$name]}"; done
  } | text_sha
}
declare -A STOCK_SHA=()
while IFS='=' read -r key value; do
  case "$key" in SHA256_*) value="${value%$'\r'}"; STOCK_SHA["${key#SHA256_}"]="${value,,}" ;; esac
done < "$BASELINE_FILE"
official_sha() {  # lib: the SHA-256 of the stock release file, lower case; empty while baseline.env records none
  echo "${STOCK_SHA[$1]:-}"
}
stock_match() {  # lib file: true when baseline.env records a stock hash for lib and file has it
  local hash
  hash="$(official_sha "$1")"
  [ -n "$hash" ] && [ "$(sha "$2")" = "$hash" ]
}
is_patched_lib() {  # lib
  local candidate
  for candidate in "${PATCHED_LIBS[@]}"; do [ "$candidate" != "$1" ] || return 0; done
  return 1
}
lib_config() {  # lib
  case "$1" in
    *rd.so | *rd.so.0 | *rd.a) echo RelWithDebInfo ;;
    *) echo Release ;;
  esac
}
built_lib() { echo "$SRC/out/linux-amd64/$(lib_config "$1")/$(basename "$1")"; }

# The SDK archive ships libSDL3[rd].so and libSDL3[rd].so.<x.y.z> as regular copies of the stock soname file. CMake links
# the application against them, so they must be the rebuilt library too, never the stock one built for a newer glibc.
sdl_alias_files() {  # SDK_DIR
  local file
  for file in "$1"/lib/libSDL3.so "$1"/lib/libSDL3.so.[0-9]*.[0-9]*.[0-9]* "$1"/lib/libSDL3rd.so \
    "$1"/lib/libSDL3rd.so.[0-9]*.[0-9]*.[0-9]*; do
    if [ -f "$file" ] && [ ! -L "$file" ]; then echo "$file"; fi
  done
}
sdl_alias_target() {  # alias file: the soname file it must equal
  case "${1##*/}" in libSDL3rd.so*) echo "${1%/*}/libSDL3rd.so.0" ;; *) echo "${1%/*}/libSDL3.so.0" ;; esac
}

inputs_change() {  # stamp: which inputs differ from the ones the stamp was written for
  local old current added removed name
  old="$(sed -n 's/^patches=//p' "$1")"
  current="$(patch_names)"
  added=""; removed=""
  for name in ${current//,/ }; do case ",$old," in *",$name,"*) ;; *) added="$added $name" ;; esac; done
  for name in ${old//,/ }; do case ",$current," in *",$name,"*) ;; *) removed="$removed $name" ;; esac; done
  if [ -n "$added" ]; then echo "patches added:$added"
  elif [ -n "$removed" ]; then echo "patches removed or renamed:$removed"
  elif [ "$(sed -n 's/^patch_sha256=//p' "$1")" != "$(patch_set_sha)" ]; then echo "a patch changed"
  elif [ "$(sed -n 's/^compiler=//p' "$1")" != "$(compiler)" ]; then echo "compiler changed: $(compiler)"
  else echo "ReXGlue baseline or build settings changed"; fi
}

# What is wrong with the SDK folder itself: another SDK version than the baseline's, or versions that disagree.
sdk_identity_problems() {  # SDK_DIR
  local sdk="$1" package config header versions floor
  # Upstream takes the version from the tags of the source checkout: SDK_VERSION or the SDK_PACKAGE_VERSION floor.
  floor="$(baseline SDK_PACKAGE_VERSION)"
  [ -n "$floor" ] || floor="$SDK_VERSION"
  package="$(sed -n 's/^set(PACKAGE_VERSION "\(.*\)")$/\1/p' "$sdk/lib/cmake/rexglue/rexglueConfigVersion.cmake" 2>/dev/null | head -n 1)"
  config="$(sed -n 's/^set(REXGLUE_VERSION_STRING "\(.*\)")$/\1/p' "$sdk/lib/cmake/rexglue/rexglueConfig.cmake" 2>/dev/null | head -n 1)"
  header="$(sed -n 's/^#define REXGLUE_VERSION_STRING "\(.*\)"$/\1/p' "$sdk/include/rex/version.h" 2>/dev/null | head -n 1)"
  [ -n "$package" ] || echo "  lib/cmake/rexglue/rexglueConfigVersion.cmake does not state a ReXGlue version"
  [ -n "$config" ] || echo "  lib/cmake/rexglue/rexglueConfig.cmake does not state a ReXGlue version"
  [ -n "$header" ] || echo "  include/rex/version.h does not state a ReXGlue version"
  versions="$(printf '%s\n' "$package" "$config" "$header" | sed '/^$/d' | sort -u)"
  if [ "$(printf '%s\n' "$versions" | sed '/^$/d' | wc -l)" -gt 1 ]; then
    echo "  mixed ReXGlue versions in $sdk: package $package, config $config, headers $header"
  elif [ -n "$versions" ] && [ "$versions" != "$SDK_VERSION" ] && [ "$versions" != "$floor" ]; then
    echo "  wrong ReXGlue baseline: $sdk holds ReXGlue $versions; patches/$STACK selects $SDK_VERSION (package $floor)"
  fi
}

check_stamp() {  # SDK_DIR
  local sdk="$1" stamp="$1/$STAMP_NAME" problems=0 lib actual line identity listed leaf
  command -v "$CXX" >/dev/null || { echo "  $CXX not found" >&2; return 1; }
  if [ "$MODULAR" = 1 ]; then
    identity="$(sdk_identity_problems "$sdk")"
    if [ -n "$identity" ]; then echo "$identity" >&2; return 1; fi
  fi
  if [ ! -f "$stamp" ]; then
    if [ "$MODULAR" = 1 ]; then
      echo "  ReXGlue $SDK_VERSION patched runtime is not built yet: $STAMP_NAME is missing in $sdk (run tools/build-patched-rexruntime.sh $sdk)" >&2
    else
      echo "  $STAMP_NAME is missing" >&2
    fi
    return 1
  fi
  while IFS= read -r line; do
    [ -n "$line" ] || continue
    [[ "$line" =~ ^(sdk_version|sdk_commit|inputs_sha256|compiler|patch_sha256|patches|layout)= ]] ||
      [[ "$line" =~ ^[0-9a-f]{64}\ \ [^[:space:]]+$ ]] ||
      { echo "  $STAMP_NAME is invalid: unrecognized line '$line'" >&2; return 1; }
  done < <(tr -d '\r' < "$stamp")
  [ "$(sed -n 's/^sdk_commit=//p' "$stamp")" = "$SDK_COMMIT" ] ||
    { echo "  libraries were not built from ReXGlue $SDK_TAG ($SDK_COMMIT)" >&2; problems=1; }
  [ "$(sed -n 's/^inputs_sha256=//p' "$stamp")" = "$(inputs_sha)" ] ||
    { echo "  libraries were built from other inputs than the current ones ($(inputs_change "$stamp"))" >&2; problems=1; }
  # The stamp and the installed files are read once each: a process per file is slow where forks are (Git for Windows).
  local -A recorded=() installed=()
  local hash path present=()
  while read -r hash path; do recorded["$path"]="$hash"; done < <(tr -d '\r' < "$stamp" | sed -n 's/^\([0-9a-f]\{64\}\)  \(.*\)$/\1 \2/p')
  for path in "${LIBS[@]}" $(header_leaves); do [ ! -f "$sdk/$path" ] || present+=("$path"); done
  if [ "${#present[@]}" -gt 0 ]; then
    while read -r hash path; do installed["${path#\*}"]="$hash"; done < <(cd "$sdk" && sha256sum -- "${present[@]}")
  fi
  for lib in "${LIBS[@]}"; do
    [ -n "${recorded[$lib]:-}" ] || { echo "  $lib is not in $STAMP_NAME" >&2; problems=1; continue; }
    [ -n "${installed[$lib]:-}" ] || { echo "  missing: $lib" >&2; problems=1; continue; }
    [ "${installed[$lib]}" = "${recorded[$lib]}" ] || { echo "  $lib does not match the patched build" >&2; problems=1; }
    if is_patched_lib "$lib" && [ "${installed[$lib]}" = "$(official_sha "$lib")" ]; then
      echo "  $lib is the stock ReXGlue release file" >&2; problems=1
    fi
  done
  for leaf in $(header_leaves); do
    [ -n "${recorded[$leaf]:-}" ] || { echo "  header $leaf is not in $STAMP_NAME" >&2; problems=1; continue; }
    [ -n "${installed[$leaf]:-}" ] || { echo "  missing header: $leaf" >&2; problems=1; continue; }
    [ "${installed[$leaf]}" = "${recorded[$leaf]}" ] || { echo "  header $leaf does not match the patched build" >&2; problems=1; }
  done
  local alias
  while IFS= read -r alias; do
    cmp -s "$alias" "$(sdl_alias_target "$alias")" || { echo "  ${alias#"$sdk"/} is not the rebuilt SDL3 library" >&2; problems=1; }
  done < <(sdl_alias_files "$sdk")
  local known=" ${LIBS[*]} $(header_leaves | tr '
' ' ')"
  for leaf in "${!recorded[@]}"; do
    case "$known" in
      *" $leaf "*) ;;
      *) echo "  $STAMP_NAME lists $leaf, which is not part of this runtime" >&2; problems=1 ;;
    esac
  done
  return "$problems"
}

check_staged() {  # SDK_DIR CONFIG DIR: DIR holds the SDK's runtime libraries of CONFIG, and none of another configuration
  local name other problems=0 expected
  expected="$(rexglue_staged_names "$BASELINE_FILE" "$2")" || fail "unknown configuration '$2'"
  for name in $expected; do
    if [ ! -f "$3/$name" ]; then
      echo "  $name is not next to the program in $3" >&2
      problems=1
    elif ! cmp -s "$1/lib/$name" "$3/$name"; then
      echo "  $name next to the program is not the one in $1" >&2
      problems=1
    fi
  done
  for other in Debug RelWithDebInfo Release; do
    [ "$other" != "$2" ] || continue
    for name in $(rexglue_staged_names "$BASELINE_FILE" "$other"); do
      case " $expected " in *" $name "*) continue ;; esac
      if [ -e "$3/$name" ]; then echo "  mixed configuration artifact in $2 output: $name ($other)" >&2; problems=1; fi
    done
  done
  return "$problems"
}

if [ "${1:-}" = --list ]; then
  printf '%s\n' "${PATCHES[@]}"
  echo "fingerprint $(inputs_sha)"
  exit 0
fi

if [ "${1:-}" = --check ]; then
  SDK="${2:-}"
  [ -n "$SDK" ] || fail "usage: $0 --check SDK_DIR [--config CONFIG] [--staged DIR]"
  shift 2
  CONFIG=Release
  STAGED=""
  while [ $# -gt 0 ]; do
    case "$1" in
      --config) CONFIG="${2:?--config needs a configuration}"; shift ;;
      --staged) STAGED="${2:?--staged needs a folder}"; shift ;;
      *) fail "unexpected argument $1" ;;
    esac
    shift
  done
  case "$CONFIG" in Debug | RelWithDebInfo | Release) ;; *) fail "unknown configuration '$CONFIG'" ;; esac
  problems=0
  if [ "$CONFIG" != Debug ]; then check_stamp "$SDK" || problems=1; fi
  if [ -n "$STAGED" ]; then check_staged "$SDK" "$CONFIG" "$STAGED" || problems=1; fi
  [ "$problems" = 0 ] ||
    fail "$SDK or the build folder does not hold this branch's ReXGlue runtime ($CONFIG); run tools/build-patched-rexruntime.sh $SDK"
  [ "$CONFIG" = Debug ] || echo "ReXGlue patches: current (${#PATCHES[@]} patches, fingerprint $(inputs_sha | cut -c1-12))"
  exit 0
fi

SDK="${1:-}"
[ -n "$SDK" ] && [ -d "$SDK/lib/cmake/rexglue" ] ||
  fail "usage: $0 SDK_DIR [WORK_DIR] (SDK_DIR is the extracted linux-amd64 SDK)"
SRC="$(rexglue_sdk_workspace "$ROOT" "$BASELINE_FILE" "${2:-}")" || exit 1

for tool in git "$CC" "$CXX" cmake ninja sha256sum readelf nm; do
  command -v "$tool" >/dev/null || fail "$tool not found"
done
if [ "$MODULAR" = 1 ]; then
  identity="$(sdk_identity_problems "$SDK")"
  [ -z "$identity" ] || { echo "$identity" >&2; fail "$SDK is not the ReXGlue $SDK_VERSION SDK this stack builds against"; }
fi

if [ -e "$SRC" ] && [ ! -d "$SRC/.git" ] && [ -n "$(ls -A "$SRC" 2>/dev/null)" ]; then
  fail "$SRC is not empty and is not a git checkout; nothing was changed. Remove the WORK_DIR or IM2_SDK_SOURCE override"
fi
if [ ! -d "$SRC/.git" ]; then
  echo "== Fetching ReXGlue $SDK_TAG from $SDK_REPO (network) into $SRC"
  mkdir -p "$(dirname "$SRC")"
  git clone --branch "$SDK_TAG" --depth 1 --recurse-submodules --shallow-submodules --jobs 8 "$SDK_REPO" "$SRC"
fi
COMMIT="$(git -C "$SRC" rev-parse HEAD)"
[ "$COMMIT" = "$SDK_COMMIT" ] ||
  fail "$SRC is at $COMMIT; expected $SDK_TAG $SDK_COMMIT. Nothing was changed. Remove the WORK_DIR or IM2_SDK_SOURCE override so the build uses its own workspace under out/"

echo "== Patch ($(patch_names))"
# Another branch may have left other patches in the tree, in any tracked file.
git -C "$SRC" checkout -- .
# Patches reach into submodule files (SDL3, glslang), which the checkout above does not reset.
git -C "$SRC" submodule foreach --quiet --recursive 'git checkout -- .'
git -C "$SRC" clean -fdq -- src include tests cmake
for name in "${PATCHES[@]}"; do
  git -C "$SRC" apply --check "$PATCH_DIR/$name" || fail "$name no longer applies to ReXGlue $SDK_TAG"
  git -C "$SRC" apply "$PATCH_DIR/$name"
done

echo "== Build ${BUILD_TARGETS[*]} (${BUILD_CONFIGS[*]})"
# -ffile-prefix-map keeps the build folder out of the libraries' log strings; the RUNPATH is the stock libraries'
# instead of the build folder and the empty entries CMake would add.
FLAGS="$BUILD_FLAGS -ffile-prefix-map=$SRC=."
EXTRA=()
[ "$MODULAR" != 1 ] || EXTRA+=(-DREXGLUE_BUILD_TESTS=OFF)
(
  cd "$SRC"
  cmake --preset linux-amd64 "-DCMAKE_C_COMPILER=$CC" "-DCMAKE_CXX_COMPILER=$CXX" \
    "-DCMAKE_C_FLAGS=$FLAGS" "-DCMAKE_CXX_FLAGS=$FLAGS" -DCMAKE_SKIP_RPATH=ON \
    "-DCMAKE_SHARED_LINKER_FLAGS=-pthread -Wl,-rpath,'$LINK_RPATH'" -DCMAKE_EXE_LINKER_FLAGS=-pthread "${EXTRA[@]}" >/dev/null
  for config in "${BUILD_CONFIGS[@]}"; do
    cmake --build out/build/linux-amd64 --config "$config" --target "${BUILD_TARGETS[@]}" --parallel "${IM2_BUILD_JOBS:-4}"
  done
)
for lib in "${LIBS[@]}"; do
  BUILT="$(built_lib "$lib")"
  [ -f "$BUILT" ] || fail "ReXGlue build output is missing $BUILT"
  if is_patched_lib "$lib"; then
    ! stock_match "$lib" "$BUILT" || fail "$(basename "$lib") came out identical to the stock release; the patches were not built in"
  fi
  case "$lib" in *.a) continue ;; esac
  # The RelWithDebInfo debug info names the source folder; only the Release files are packaged.
  if [ "$(lib_config "$lib")" = Release ]; then
    for path in "$SRC" "$SDK" "$ROOT"; do
      ! grep -qaF "$path" "$BUILT" || fail "$(basename "$lib") embeds a local folder ($path)"
    done
  fi
  DYNAMIC="$(readelf -d "$BUILT" 2>/dev/null)"
  grep -qF "[$LINK_RPATH]" <<< "$DYNAMIC" || fail "$(basename "$lib") does not have the RUNPATH $LINK_RPATH"
  # Every library a ReXGlue library needs is one this script installs, or a system library.
  allowed=" $(rexglue_staged_names "$BASELINE_FILE" "$(lib_config "$lib")" | tr '\n' ' ') ${SYSTEM_NEEDED[*]} "
  while IFS= read -r needed; do
    case "$allowed" in
      *" $needed "*) ;;
      *) fail "$(basename "$lib") needs $needed, which is neither a ReXGlue runtime library nor an expected system library" ;;
    esac
  done < <(sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' <<< "$DYNAMIC")
done

rm -f "$SDK/$STAMP_NAME"
# --remove-destination replaces the symbolic links the SDK archive holds instead of writing through them.
for lib in "${LIBS[@]}"; do cp --remove-destination "$(built_lib "$lib")" "$SDK/$lib"; done
while IFS= read -r alias; do cp --remove-destination "$(sdl_alias_target "$alias")" "$alias"; done < <(sdl_alias_files "$SDK")
# The headers the patches change, so the project compiles against what the runtime was built with.
for leaf in $(header_leaves); do
  [ -f "$SRC/$leaf" ] || fail "the patched header is missing in the source tree: $leaf"
  mkdir -p "$(dirname "$SDK/$leaf")"
  cp "$SRC/$leaf" "$SDK/$leaf"
done
{
  echo "sdk_version=$SDK_VERSION"
  echo "sdk_commit=$SDK_COMMIT"
  echo "inputs_sha256=$(inputs_sha)"
  echo "compiler=$(compiler)"
  echo "patch_sha256=$(patch_set_sha)"
  echo "patches=$(patch_names)"
  [ "$MODULAR" != 1 ] || echo "layout=modular"
  for lib in "${LIBS[@]}"; do echo "$(sha "$SDK/$lib")  $lib"; done
  for leaf in $(header_leaves); do echo "$(sha "$SDK/$leaf")  $leaf"; done
} > "$SDK/$STAMP_NAME"
check_stamp "$SDK" || fail "the installed libraries failed their own check"
echo "Patched ReXGlue runtime installed:"
cat "$SDK/$STAMP_NAME"
