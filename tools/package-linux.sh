#!/usr/bin/env bash
# Packages a finished Linux x86_64 Release build as dist/IronMan2Recompiled-v<version>-x86_64.AppImage.
# Local only: nothing is published, tagged or uploaded. Run on Linux, in the Ubuntu 20.04 (glibc 2.31) build environment.
#
#   tools/package-linux.sh [--build-dir DIR] [--out-dir DIR] [--work-dir DIR]
#
# The build comes first and is not done here: tools/build.sh release, which stages the patched ReXGlue runtime libraries
# (the modular v0.13.1 modules, the Vulkan GPU plugin among them) from tools/build-patched-rexruntime.sh next to the
# program. This script puts the
# build into an AppDir, applies the release policy (tools/check-appdir.sh), builds the pinned AppImage runtime
# (tools/build-appimage-runtime.sh) and writes the AppImage and its .sha256. The game's files are never packaged.
# The icon files named below must exist: packaging/icons/app-icon-256.png.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$ROOT/out/build/linux-amd64-release"
OUT_DIR="$ROOT/dist"
WORK="${IM2_WORK:-$HOME/im2-linux-package}"
MAX_GLIBC=2.31
EXE=iron_man_2
# shellcheck source=rexglue-stack.sh
. "$ROOT/tools/rexglue-stack.sh"
STACK="$(rexglue_stack_name "$ROOT")" || exit 1
# The Release runtime libraries that sit next to the program, and the ones in the AppImage.
mapfile -t RUNTIME_LIBS < <(rexglue_staged_names "$ROOT/patches/$STACK/baseline.env" Release)
[ "${#RUNTIME_LIBS[@]}" -gt 0 ] || { echo "ERROR: patches/$STACK/baseline.env lists no runtime libraries" >&2; exit 1; }
APPIMAGETOOL_VERSION=1.9.1
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0

while [ $# -gt 0 ]; do
  case "$1" in
    --build-dir) BIN="$(realpath -m "${2:?--build-dir needs a folder}")"; shift ;;
    --out-dir) OUT_DIR="$(realpath -m "${2:?--out-dir needs a folder}")"; shift ;;
    --work-dir) WORK="$(realpath -m "${2:?--work-dir needs a folder}")"; shift ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

fail() { echo "ERROR: $*" >&2; exit 1; }

download() {  # url file sha256
  if [ ! -f "$2" ] || ! echo "$3  $2" | sha256sum -c --status -; then
    rm -f "$2"
    if command -v wget >/dev/null; then wget -q -O "$2" "$1"; else curl -fsSL -o "$2" "$1"; fi
  fi
  echo "$3  $2" | sha256sum -c --status - || fail "$2 does not match its pinned SHA-256"
}

# Refuses folders that are the repository, the user's home or the filesystem root before anything is removed.
safe_work_dir() {
  local resolved
  resolved="$(realpath -m "$1")"
  case "$resolved" in
    / | "$HOME" | "$ROOT" | "$(dirname "$ROOT")" | "") fail "refusing to use $resolved as a work folder" ;;
  esac
  case "$ROOT/" in "$resolved"/*) fail "refusing to use $resolved: it contains the repository" ;; esac
}
safe_work_dir "$WORK"

VERSION="$(sed -nE 's/^[[:space:]]*project\([[:space:]]*iron_man_2[[:space:]]+VERSION[[:space:]]+([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' "$ROOT/CMakeLists.txt")"
[ -n "$VERSION" ] || fail "project VERSION not found in CMakeLists.txt"
APP_ID="$(sed -nE 's/^[[:space:]]*constexpr char kApplicationId\[\] = "([^"]+)";.*/\1/p' "$ROOT/src/platform.cpp")"
[[ "$APP_ID" =~ ^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)+$ ]] ||
  fail "src/platform.cpp must declare kApplicationId exactly once, as a dotted name on one line (found: '$APP_ID')"
[ -f "$ROOT/packaging/linux/$APP_ID.desktop" ] || fail "packaging/linux/$APP_ID.desktop is missing"
NAME="IronMan2Recompiled-v$VERSION-x86_64"
echo "Iron Man 2 Recompiled $VERSION - Linux AppImage (local only)"

echo "== Tools"
for tool in sha256sum strip readelf objdump ldd realpath; do
  command -v "$tool" >/dev/null || fail "$tool not found"
done
command -v wget >/dev/null || command -v curl >/dev/null || fail "wget or curl not found"
HOST_GLIBC="$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)"
echo "glibc $HOST_GLIBC"
[ "$(printf '%s\n' "$MAX_GLIBC" "$HOST_GLIBC" | sort -V | tail -1)" = "$MAX_GLIBC" ] ||
  echo "WARNING: this AppImage will need glibc $HOST_GLIBC; release builds use Ubuntu 20.04 (glibc $MAX_GLIBC)" >&2

echo "== Build"
for f in "$EXE" "${RUNTIME_LIBS[@]}" "$EXE.toml"; do
  [ -f "$BIN/$f" ] || fail "the build folder is missing $f ($BIN)"
done
SDK="$ROOT/tools/rexglue/linux-amd64"
[ -d "$SDK" ] || fail "tools/rexglue/linux-amd64 is missing"
bash "$ROOT/tools/build-patched-rexruntime.sh" --check "$SDK" --staged "$BIN" ||
  fail "the build folder does not hold the patched ReXGlue libraries"

echo "== AppDir"
APPDIR="$WORK/AppDir"
DOC="$APPDIR/usr/share/doc/$EXE"
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$DOC"
for f in "${RUNTIME_LIBS[@]}"; do cp -L "$BIN/$f" "$APPDIR/usr/bin/$f"; done
cp "$BIN/$EXE" "$BIN/$EXE.toml" "$APPDIR/usr/bin/"
if [ -d "$BIN/assets" ]; then
  cp -r "$BIN/assets" "$APPDIR/usr/bin/assets"
fi
# Debug sections carry the build machine's folders.
strip --strip-unneeded "$APPDIR/usr/bin/$EXE"
# ReXGlue needs GLIBCXX_3.4.32 (GCC 13); AppRun uses this copy only on systems without it.
for lib in libstdc++.so.6 libgcc_s.so.1; do
  src="$(g++ -print-file-name=$lib 2>/dev/null || true)"
  [ -f "$src" ] || src="/usr/lib/x86_64-linux-gnu/$lib"
  cp -L "$src" "$APPDIR/usr/lib/$lib"
done
grep -q GLIBCXX_3.4.32 "$APPDIR/usr/lib/libstdc++.so.6" || fail "the build machine's libstdc++ is older than GCC 13"
cp "$ROOT/LICENSE" "$ROOT/packaging/licenses/ReXGlue-LICENSE.txt" "$ROOT/packaging/licenses/THIRD-PARTY-LICENSES.txt" \
  "$ROOT/packaging/licenses/THIRD-PARTY-LICENSES-LINUX.txt" "$DOC/"
for component in type2-runtime libfuse squashfuse Zstandard zlib mimalloc musl libgcc; do
  grep -qF "AppImage runtime: $component" "$DOC/THIRD-PARTY-LICENSES-LINUX.txt" ||
    fail "THIRD-PARTY-LICENSES-LINUX.txt has no notice for the AppImage runtime component $component"
done
CXX_COPYRIGHT=/usr/share/doc/libstdc++6/copyright
[ -f "$CXX_COPYRIGHT" ] || fail "missing $CXX_COPYRIGHT (the license of the bundled C++ runtime)"
cp "$CXX_COPYRIGHT" "$DOC/libstdc++-copyright.txt"
sed "s/@VERSION@/$VERSION/g" "$ROOT/packaging/linux/README.txt" > "$DOC/README.txt"
cp "$ROOT/packaging/linux/AppRun" "$ROOT/packaging/linux/$APP_ID.desktop" "$APPDIR/"
ICON="$ROOT/packaging/icons/app-icon-256.png"
[ -f "$ICON" ] || fail "missing $ICON: the .desktop file names an icon that has to be in the AppDir root"
ICON_NAME="$(sed -n 's/^Icon=//p' "$APPDIR/$APP_ID.desktop" | head -1)"
[ "$ICON_NAME" = "$EXE" ] ||
  fail "$APP_ID.desktop must name the icon $EXE, the name the program loads its window icon by (found: '$ICON_NAME')"
ICON_DIR="$APPDIR/usr/share/icons/hicolor/256x256/apps"
mkdir -p "$ICON_DIR"
cp "$ICON" "$APPDIR/$ICON_NAME.png"
cp "$ICON" "$APPDIR/.DirIcon"
cp "$ICON" "$ICON_DIR/$EXE.png"
chmod 755 "$APPDIR/AppRun" "$APPDIR/usr/bin/$EXE"
chmod 644 "$APPDIR/"*.desktop "$APPDIR/"*.png "$APPDIR/.DirIcon" "$APPDIR/usr/bin/"*.so* "$APPDIR/usr/bin/$EXE.toml" \
  "$APPDIR/usr/lib/"* "$DOC/"* "$ICON_DIR/$EXE.png"
bash "$ROOT/tools/build-patched-rexruntime.sh" --check "$SDK" --staged "$APPDIR/usr/bin" ||
  fail "the AppDir does not hold the patched ReXGlue libraries"

echo "== Release check"
bash "$ROOT/tools/check-appdir.sh" --max-glibc "$MAX_GLIBC" --app-id "$APP_ID" --exe "$EXE" \
  --forbid-path "$ROOT" --forbid-path "$WORK" --forbid-path "$HOME" "$APPDIR" ||
  fail "the AppDir holds files that must not be released"
missing="$(ldd "$APPDIR/usr/bin/$EXE" | grep 'not found' || true)"
[ -z "$missing" ] || fail "unresolved libraries: $missing"

echo "== AppImage"
TOOLS="$WORK/tools"
mkdir -p "$TOOLS"
TOOL="$TOOLS/appimagetool-$APPIMAGETOOL_VERSION-x86_64.AppImage"
RUNTIME="$TOOLS/runtime-im2-x86_64"
download "https://github.com/AppImage/appimagetool/releases/download/$APPIMAGETOOL_VERSION/appimagetool-x86_64.AppImage" \
  "$TOOL" "$APPIMAGETOOL_SHA256"
bash "$ROOT/tools/build-appimage-runtime.sh" "$RUNTIME" "$WORK/appimage-runtime"
chmod +x "$TOOL"
mkdir -p "$OUT_DIR"
OUT="$OUT_DIR/$NAME.AppImage"
SHA_OUT="$OUT.sha256"
TMP_OUT="$OUT_DIR/.$NAME.AppImage.$$.tmp"
TMP_SHA="$OUT_DIR/.$NAME.AppImage.sha256.$$.tmp"
BAK_OUT="$OUT_DIR/.$NAME.AppImage.$$.bak"
BAK_SHA="$OUT_DIR/.$NAME.AppImage.sha256.$$.bak"
trap 'rm -f "$TMP_OUT" "$TMP_SHA" "$BAK_OUT" "$BAK_SHA"' EXIT
ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream --runtime-file "$RUNTIME" "$APPDIR" "$TMP_OUT" >/dev/null
chmod 755 "$TMP_OUT"
bash "$ROOT/tools/build-appimage-runtime.sh" --check-image "$TMP_OUT"
printf '%s  %s\n' "$(sha256sum "$TMP_OUT" | cut -d' ' -f1)" "$NAME.AppImage" > "$TMP_SHA"

# The AppImage and its .sha256 are replaced together: the previous pair comes back if either step fails.
[ ! -f "$OUT" ] || cp -p "$OUT" "$BAK_OUT"
[ ! -f "$SHA_OUT" ] || cp -p "$SHA_OUT" "$BAK_SHA"
if ! { mv -f "$TMP_OUT" "$OUT" && mv -f "$TMP_SHA" "$SHA_OUT"; }; then
  if [ -f "$BAK_OUT" ]; then mv -f "$BAK_OUT" "$OUT"; else rm -f "$OUT"; fi
  if [ -f "$BAK_SHA" ]; then mv -f "$BAK_SHA" "$SHA_OUT"; else rm -f "$SHA_OUT"; fi
  fail "could not publish $NAME.AppImage and its .sha256 together"
fi

echo
echo "APPIMAGE READY (nothing was published)"
echo "  AppImage: $OUT ($(du -h "$OUT" | cut -f1))"
echo "  SHA-256:  $(cut -d' ' -f1 "$SHA_OUT")"
