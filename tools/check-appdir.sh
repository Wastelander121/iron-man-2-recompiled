#!/usr/bin/env bash
# Release policy for an AppDir: the files that must be there, the files and names that must never be shipped, a clean
# RUNPATH, no RenderDoc or Vulkan layer, and the glibc baseline (tools/check-glibc-baseline.sh). Nothing is executed
# from the AppDir; the ELF files are only read with readelf.
#
#   tools/check-appdir.sh [--max-glibc VERSION] [--app-id ID] [--exe NAME] [--forbid-path PATH]... [--root REPO] APPDIR
set -uo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=rexglue-stack.sh
. "$HERE/rexglue-stack.sh"
MAX_GLIBC=2.31
APP_ID=io.github.saulob.iron-man-2-recompiled
EXE=iron_man_2
FORBID_PATHS=()
RUNTIME_LIBS=()
BASELINE_ROOT="$(cd "$HERE/.." && pwd)"

while [ $# -gt 1 ]; do
  case "$1" in
    --max-glibc) MAX_GLIBC="${2:?--max-glibc needs a version}"; shift 2 ;;
    --app-id) APP_ID="${2:?--app-id needs a name}"; shift 2 ;;
    --exe) EXE="${2:?--exe needs a name}"; shift 2 ;;
    --forbid-path) FORBID_PATHS+=("${2:?--forbid-path needs a path}"); shift 2 ;;
    --root) BASELINE_ROOT="${2:?--root needs a folder}"; shift 2 ;;
    *) echo "usage: $0 [--max-glibc VERSION] [--app-id ID] [--exe NAME] [--forbid-path PATH]... [--root REPO] APPDIR" >&2; exit 2 ;;
  esac
done
[ $# -eq 1 ] || { echo "usage: $0 [options] APPDIR" >&2; exit 2; }
APPDIR="$1"
[ -d "$APPDIR" ] && [ ! -L "$APPDIR" ] || { echo "ERROR: $APPDIR is not a folder" >&2; exit 2; }

# The Release runtime libraries the active ReXGlue stack stages next to the program: every module of the modular runtime.
STACK="$(rexglue_stack_name "$BASELINE_ROOT")" || exit 2
mapfile -t RUNTIME_LIBS < <(rexglue_staged_names "$BASELINE_ROOT/patches/$STACK/baseline.env" Release)
[ "${#RUNTIME_LIBS[@]}" -gt 0 ] || { echo "ERROR: patches/$STACK/baseline.env lists no runtime libraries" >&2; exit 2; }

problems=0
problem() { echo "  $*" >&2; problems=$((problems + 1)); }

REQUIRED=(
  AppRun
  "$APP_ID.desktop"
  "usr/bin/$EXE"
  "usr/bin/$EXE.toml"
  "usr/share/doc/$EXE/LICENSE"
  "usr/share/doc/$EXE/README.txt"
  "usr/share/doc/$EXE/ReXGlue-LICENSE.txt"
  "usr/share/doc/$EXE/THIRD-PARTY-LICENSES.txt"
  "usr/share/doc/$EXE/THIRD-PARTY-LICENSES-LINUX.txt"
  "usr/share/icons/hicolor/256x256/apps/$EXE.png"
)
for lib in "${RUNTIME_LIBS[@]}"; do REQUIRED+=("usr/bin/$lib"); done
for rel in "${REQUIRED[@]}"; do
  [ -f "$APPDIR/$rel" ] || problem "missing: $rel"
done
if grep -qsF "@VERSION@" "$APPDIR/usr/share/doc/$EXE/README.txt"; then problem "README.txt has no version"; fi
# The execute bit means something only on a Linux file system.
case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) CHECK_MODE=0 ;; *) CHECK_MODE=1 ;; esac
if [ "$CHECK_MODE" = 1 ]; then
  [ ! -f "$APPDIR/AppRun" ] || [ -x "$APPDIR/AppRun" ] || problem "AppRun is not executable"
  [ ! -f "$APPDIR/usr/bin/$EXE" ] || [ -x "$APPDIR/usr/bin/$EXE" ] || problem "usr/bin/$EXE is not executable"
fi

# The program loads its window icon from the hicolor folder; the root icon and .DirIcon are what launchers show.
check_png() {  # file label
  local header
  header="$(od -An -N29 -v -tx1 "$1" 2>/dev/null)"
  header="${header//[$' \n']/}"
  case "$header" in
    89504e470d0a1a0a0000000d49484452*) ;;
    *) problem "$2 is not a PNG file"; return ;;
  esac
  local width=$((16#${header:32:8})) height=$((16#${header:40:8})) depth=$((16#${header:48:2})) color=$((16#${header:50:2}))
  [ "$width" = 256 ] && [ "$height" = 256 ] || problem "$2 is ${width}x${height}, not 256x256"
  if [ "$depth" != 8 ] || { [ "$color" != 2 ] && [ "$color" != 6 ]; }; then problem "$2 is not an 8-bit RGB or RGBA PNG"; fi
}
for icon_file in ".DirIcon" "usr/share/icons/hicolor/256x256/apps/$EXE.png"; do
  [ ! -f "$APPDIR/$icon_file" ] || check_png "$APPDIR/$icon_file" "$icon_file"
done

DESKTOP="$APPDIR/$APP_ID.desktop"
if [ -f "$DESKTOP" ]; then
  grep -qxF "StartupWMClass=$APP_ID" "$DESKTOP" || problem "StartupWMClass in $APP_ID.desktop is not $APP_ID"
  grep -qxF "Exec=$EXE" "$DESKTOP" || problem "Exec in $APP_ID.desktop is not $EXE"
  grep -qxF "Type=Application" "$DESKTOP" || problem "$APP_ID.desktop is not Type=Application"
  icon="$(sed -n 's/^Icon=//p' "$DESKTOP" | head -1)"
  if [ -z "$icon" ]; then
    problem "$APP_ID.desktop has no Icon"
  else
    if [ -f "$APPDIR/$icon.png" ]; then
      check_png "$APPDIR/$icon.png" "$icon.png"
    elif [ ! -f "$APPDIR/$icon.svg" ]; then
      problem "the icon $icon is not in the AppDir root"
    fi
  fi
fi

file_magic() {
  local magic
  magic="$(od -An -N4 -v -tx1 "$1" 2>/dev/null)"
  FILE_MAGIC="${magic// /}"
}

ELF_FILES=()
SCAN_ARGS=(-e DEBUG_SAULO -e 'Updater test mode')
for path in "${FORBID_PATHS[@]+"${FORBID_PATHS[@]}"}"; do
  [ -n "$path" ] && SCAN_ARGS+=(-e "$path")
done

while IFS= read -r -d '' item; do
  rel="${item#"$APPDIR"/}"
  base="${item##*/}"
  case "$base" in
    default.xex | DataXENON | game | game-install-temp | game-install-backup | user_data | user_data.migrating | content | \
      cache | logs | saves | profiles | achievements | settings.toml | settings.toml.bak | crash_reports | dumps) problem "forbidden name: $rel" ;;
    *.xex | *.xexp | *.iso | *.log | *.dmp | *.pdb | *.xsh | *.xpso | *.vkpc | *.bak | *.tmp | *.sav | *.rej | *.orig) problem "forbidden file type: $rel" ;;
  esac
  case "${base,,}" in
    *renderdoc* | *vklayer* | *validation* | *.json | implicit_layer.d | explicit_layer.d) problem "RenderDoc or Vulkan layer file: $rel" ;;
  esac
  [ -L "$item" ] && problem "symbolic link: $rel"
  [ -f "$item" ] || continue
  file_magic "$item"
  case "$FILE_MAGIC" in 4c495645 | 50495253 | 434f4e20) problem "Xbox 360 package: $rel" ;; esac
  case "$FILE_MAGIC" in 4d5a*) problem "Windows binary: $rel" ;; esac
  if [ "$FILE_MAGIC" = 7f454c46 ]; then ELF_FILES+=("$item"); fi
  seen="|"
  while IFS= read -r found; do
    case "$seen" in *"|$found|"*) continue ;; esac
    seen="$seen$found|"
    if [ "$found" = DEBUG_SAULO ]; then
      problem "temporary diagnostics (DEBUG_SAULO) in: $rel"
    elif [ "$found" = 'Updater test mode' ]; then
      problem "updater test overrides in: $rel"
    else
      problem "local path in file: $rel ($found)"
    fi
  done < <(grep -aoF "${SCAN_ARGS[@]}" "$item")
done < <(find "$APPDIR" -mindepth 1 -print0)

# Nothing but the stack's libraries sits beside the program: a library of another runtime would be loaded by name.
while IFS= read -r -d '' item; do
  name="${item##*/}"
  case "$name" in *.so | *.so.*) ;; *) continue ;; esac
  case " ${RUNTIME_LIBS[*]} " in *" $name "*) ;; *) problem "library outside the ReXGlue stack in usr/bin: $name" ;; esac
done < <(find "$APPDIR/usr/bin" -maxdepth 1 -type f -print0 2>/dev/null)

# Only the application's own layout: nothing at the root besides AppRun, the desktop file, icons and usr.
while IFS= read -r -d '' item; do
  case "${item##*/}" in
    AppRun | .DirIcon | usr | "$APP_ID.desktop" | *.png | *.svg) ;;
    *) problem "unexpected root entry: ${item##*/}" ;;
  esac
done < <(find "$APPDIR" -mindepth 1 -maxdepth 1 -print0)

# The program and the libraries find each other through a RUNPATH or RPATH made of $ORIGIN entries only.
declare -A HAS_RUNPATH=()
for file in "${ELF_FILES[@]+"${ELF_FILES[@]}"}"; do
  case "$file" in "$APPDIR"/usr/*) ;; *) continue ;; esac
  rel="${file#"$APPDIR"/}"
  path_entry=""
  while IFS= read -r line; do
    if [[ "$line" =~ \(NEEDED\).*[Rr][Ee][Nn][Dd][Ee][Rr][Dd][Oo][Cc] ]]; then problem "$rel links RenderDoc"; fi
    if [[ "$line" =~ \((RUNPATH|RPATH)\).*\[(.*)\] ]]; then
      HAS_RUNPATH["$rel"]=1
      [ -n "$path_entry" ] || path_entry="${BASH_REMATCH[2]}"
    fi
  done < <(readelf -d -W "$file" 2>/dev/null)
  if [ -n "$path_entry" ]; then
    IFS=: read -ra entries <<< "$path_entry"
    for entry in "${entries[@]}"; do
      case "$entry" in
        '$ORIGIN' | '$ORIGIN/'* | '${ORIGIN}' | '${ORIGIN}/'*) ;;
        *) problem "$rel has the RUNPATH entry '$entry', which is not relative to \$ORIGIN" ;;
      esac
    done
  fi
done
is_elf_listed() {
  local candidate
  for candidate in "${ELF_FILES[@]+"${ELF_FILES[@]}"}"; do
    [ "$candidate" = "$APPDIR/$1" ] && return 0
  done
  return 1
}
for file in "usr/bin/$EXE" "${RUNTIME_LIBS[@]/#/usr/bin/}"; do
  [ -f "$APPDIR/$file" ] || continue
  is_elf_listed "$file" || { problem "$file is not an ELF file"; continue; }
  [ -n "${HAS_RUNPATH[$file]:-}" ] || problem "$file has no RUNPATH"
done

bash "$HERE/check-glibc-baseline.sh" --max "$MAX_GLIBC" "$APPDIR" || problem "the glibc baseline check failed"

if [ "$problems" = 0 ]; then
  echo "  AppDir policy: clean"
  exit 0
fi
echo "  AppDir policy: $problems problem(s)" >&2
exit 1
