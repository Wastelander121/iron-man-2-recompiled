#!/usr/bin/env bash
# Checks that generated/default is the output tools/codegen.ps1 recorded for the inputs in this tree. The record
# generated/codegen-inputs.stamp must name the codegen patches of the active stack, the guest image base and entry point
# of src/game_manifest.h, the manifest, the XEX and the manifest's includes at their current hashes, and every generated
# file at its recorded hash. Codegen runs on Windows only: its rexglue line names the Windows tool and is not checked
# here. Exit status: 0 current, 2 stale or unverifiable.
#
#   tools/check-guest-code.sh [ROOT]
set -euo pipefail

ROOT="$(cd "${1:-$(dirname "$0")/..}" && pwd)"
STAMP="$ROOT/generated/codegen-inputs.stamp"
OUTPUT="$ROOT/generated/default"
MANIFEST=iron_man_2_manifest.toml
XEX=game/xex/default.xex
# shellcheck source=rexglue-stack.sh
. "$ROOT/tools/rexglue-stack.sh"
PATCH_DIR="$ROOT/patches/$(rexglue_stack_name "$ROOT")" || exit 2

stale() {
  echo "Guest code: stale ($*)" >&2
  echo 'Run tools\codegen.ps1 on Windows, copy generated/ into this checkout, then build again.' >&2
  exit 2
}
file_sha() { sha256sum "$1" | cut -d' ' -f1; }
text_sha() { printf '%s' "$1" | sha256sum | cut -d' ' -f1; }

[ -f "$OUTPUT/sources.cmake" ] || stale "generated/default is missing"
[ -f "$STAMP" ] || stale "no successful codegen record"
mapfile -t LINES < <(tr -d '\r' < "$STAMP")
[ "${LINES[0]:-}" = schema=3 ] || stale "the codegen record has another format"
[[ "${LINES[1]:-}" =~ ^rexglue=[0-9a-f]{64}$ ]] || stale "the codegen record names no codegen tool"

# The same hash as Get-RuntimeCodegenPatchSha256: the Windows series' patches that change what rexglue reads or emits.
codegen_inputs='^diff --git a/(src/(codegen|rexglue|system|kernel|filesystem|core)/|include/rex/(codegen|system|kernel|filesystem|memory|platform|ppc)/|resources/templates/|cmake/|CMakeLists[.]txt)'
patch_lines=""
while IFS= read -r patch; do
  case "$patch" in *.linux.patch) continue ;; esac
  grep -qiE "$codegen_inputs" "$PATCH_DIR/$patch" || continue
  patch_lines+="${patch_lines:+$'\n'}$patch $(file_sha "$PATCH_DIR/$patch")"
done < <(cd "$PATCH_DIR" && ls -1 -- *.patch | LC_ALL=C sort)
[ "${LINES[2]:-}" = "loader_patches=$(text_sha "$patch_lines")" ] || stale "the codegen patches changed"

GAME_MANIFEST="$ROOT/src/game_manifest.h"
image_base="$(sed -nE 's/.*kImageBase[[:space:]]*=[[:space:]]*(0x[0-9A-Fa-f]{8}).*/\1/p' "$GAME_MANIFEST")"
entry_point="$(sed -nE 's/.*kEntryPoint[[:space:]]*=[[:space:]]*(0x[0-9A-Fa-f]{8}).*/\1/p' "$GAME_MANIFEST")"
xex_sha="$(sed -n '/kXexSha256[[:space:]]*=/,/};/p' "$GAME_MANIFEST" | grep -oE '0x[0-9A-Fa-f]{2}' | cut -c3- |
  tr -d '\n' | tr 'A-F' 'a-f')"
[ "${#xex_sha}" -eq 64 ] && [ -n "$image_base" ] && [ -n "$entry_point" ] || stale "src/game_manifest.h has no guest identity"
[ "${LINES[3]:-}" = "image_base=$image_base" ] && [ "${LINES[4]:-}" = "entry_point=$entry_point" ] ||
  stale "the guest image base or entry point changed"

# The recorded inputs: the manifest, the XEX, then the manifest's includes depth first, as Get-CodegenInputItems lists them.
EXPECTED=("$MANIFEST" "$XEX")
add_includes() {
  local file="$1" include key known
  while IFS= read -r include; do
    [ -n "$include" ] || continue
    key="$(realpath -m --relative-to="$ROOT" "$ROOT/$(dirname "$file")/$include")"
    case "$key" in ../* | /*) stale "$file includes $include, outside the checkout" ;; esac
    for known in "${EXPECTED[@]}"; do [ "$known" = "$key" ] && continue 2; done
    EXPECTED+=("$key")
    [ -f "$ROOT/$key" ] || stale "$key is missing"
    add_includes "$key"
  done < <(sed -nE 's/^[[:space:]]*includes[[:space:]]*=[[:space:]]*\[([^]]*)\].*/\1/p' "$ROOT/$file" |
    grep -oE "[\"'][^\"']+[\"']" | tr -d "\"'" || true)
}
add_includes "$MANIFEST"

index=5
recorded=()
while [ "$index" -lt "${#LINES[@]}" ] && [ "${LINES[$index]}" != "[output]" ]; do
  line="${LINES[$index]}"
  [[ "$line" =~ ^([0-9a-f]{64})\ \ (.+)$ ]] || stale "unreadable input line: $line"
  hash="${BASH_REMATCH[1]}"
  key="${BASH_REMATCH[2]}"
  recorded+=("$key")
  if [ -f "$ROOT/$key" ]; then
    [ "$(file_sha "$ROOT/$key")" = "$hash" ] || stale "$key changed"
  elif [ "$key" != "$XEX" ]; then
    stale "$key is missing"
  fi
  [ "$key" != "$XEX" ] || [ "$hash" = "$xex_sha" ] || stale "$XEX is not the supported XEX"
  index=$((index + 1))
done
[ "$(printf '%s\n' "${recorded[@]}")" = "$(printf '%s\n' "${EXPECTED[@]}")" ] || stale "the manifest's inputs changed"
[ "${LINES[$index]:-}" = "[output]" ] || stale "the codegen record lists no output"

# Every generated file at its recorded hash, and every source that sources.cmake compiles among them.
outputs=()
for line in "${LINES[@]:$((index + 1))}"; do
  [[ "$line" =~ ^([0-9a-f]{64})\ \ ([A-Za-z0-9_.]+)$ ]] || stale "unreadable output line: $line"
  [ -f "$OUTPUT/${BASH_REMATCH[2]}" ] || stale "generated/default/${BASH_REMATCH[2]} is missing"
  [ "$(file_sha "$OUTPUT/${BASH_REMATCH[2]}")" = "${BASH_REMATCH[1]}" ] || stale "generated/default/${BASH_REMATCH[2]} changed"
  outputs+=("${BASH_REMATCH[2]}")
done
listed=" ${outputs[*]} "
[[ "$listed" == *" sources.cmake "* ]] || stale "sources.cmake is not recorded"
while IFS= read -r source; do
  [[ "$listed" == *" $source "* ]] || stale "$source is compiled but not recorded"
done < <(sed -nE 's|^[[:space:]]*\$\{CMAKE_CURRENT_LIST_DIR\}/([A-Za-z0-9_.]+)[[:space:]]*$|\1|p' "$OUTPUT/sources.cmake")
echo "Guest code: current"
