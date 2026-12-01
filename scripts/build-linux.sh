#!/usr/bin/env bash
# Builds the WebAssembly artifacts on Linux / macOS.
#
#   ./scripts/build-linux.sh              # importer
#   ./scripts/build-linux.sh --converter  # STEP/IGES -> GLB converter
#
# Installs Emscripten 3.1.69 into ./emsdk on first use, fetches OCCT at the pinned
# commit, builds, copies the artifacts into ./dist and refreshes dist/SHA256SUMS.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EMSDK_DIR="$ROOT/emsdk"
OCCT_DIR="$ROOT/occt"
EMSDK_VERSION="3.1.69"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"

CONVERTER=0
for arg in "$@"; do
  case "$arg" in
    --converter) CONVERTER=1 ;;
    --jobs=*) JOBS="${arg#--jobs=}" ;;
    *) echo "unknown argument: $arg" >&2; exit 2 ;;
  esac
done

if [ "$CONVERTER" = "1" ]; then
  BUILD_DIR="$ROOT/build/wasm-convert"
  BASE_NAME="occt-convert"
  EXTRA_CMAKE=(-DOCCT_BUILD_CONVERTER=ON)
  VARIANT="converter"
else
  BUILD_DIR="$ROOT/build/wasm"
  BASE_NAME="occt-import-js"
  EXTRA_CMAKE=()
  VARIANT="importer"
fi

[ -d "$OCCT_DIR/src" ] || "$ROOT/scripts/fetch-occt.sh"

if [ ! -x "$EMSDK_DIR/upstream/emscripten/emcc" ]; then
  echo "Installing Emscripten SDK $EMSDK_VERSION into $EMSDK_DIR ..."
  [ -d "$EMSDK_DIR" ] || git clone --depth 1 https://github.com/emscripten-core/emsdk.git "$EMSDK_DIR"
  (cd "$EMSDK_DIR" && ./emsdk install "$EMSDK_VERSION" && ./emsdk activate "$EMSDK_VERSION")
fi
# shellcheck disable=SC1091
source "$EMSDK_DIR/emsdk_env.sh" >/dev/null

echo "Configuring $VARIANT build ..."
emcmake cmake -B "$BUILD_DIR" -DEMSCRIPTEN=1 -DCMAKE_BUILD_TYPE=Release "${EXTRA_CMAKE[@]}" "$ROOT"
echo "Compiling $VARIANT ($JOBS jobs) ..."
emmake make -C "$BUILD_DIR" "-j$JOBS"

OUT_DIR="$BUILD_DIR/Release"
DIST="$ROOT/dist"
mkdir -p "$DIST"
for ext in js wasm; do
  src="$OUT_DIR/$BASE_NAME.$ext"
  [ -f "$src" ] || { echo "missing build output $src" >&2; exit 1; }
  cp "$src" "$DIST/$BASE_NAME.$ext"
  echo "dist/$BASE_NAME.$ext  $(sha256sum "$src" | cut -d' ' -f1)  $(stat -c%s "$src" 2>/dev/null || stat -f%z "$src") bytes"
done

( cd "$DIST" && ls -1 | grep -v '^SHA256SUMS$' | LC_ALL=C sort | xargs sha256sum > SHA256SUMS )
echo "wrote dist/SHA256SUMS"
