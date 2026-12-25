#!/usr/bin/env bash
# Cross-build the whole Windows product on Linux with llvm-mingw: app, CLI, web
# assets, portable zip and single-file setup.exe. Counterpart of windows/build.ps1
# plus windows/release.ps1 (which stay the MSVC route). Binaries are not signed.
#
# Needs: llvm-mingw (on PATH, or LLVM_MINGW_ROOT), cmake >= 3.24, ninja, python3
# with pip, curl, tar, bzip2.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="2.0.0"
CACHE="${TAILREMOTE_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/tailremote-mingw}"
OUT="$ROOT/dist"
JOBS="${JOBS:-$(nproc)}"
TESTS=OFF

usage() {
    echo "usage: $0 [--version X.Y.Z] [--cache DIR] [--output DIR] [--tests]"
    echo "  --tests   also build the unit tests and the HTTP contract fixture"
    echo "  JOBS=N limits parallelism."
}
while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION="${2:?}"; shift 2 ;;
        --cache) CACHE="${2:?}"; shift 2 ;;
        --output) OUT="${2:?}"; shift 2 ;;
        --tests) TESTS=ON; shift ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
done

if [[ -n "${LLVM_MINGW_ROOT:-}" ]]; then
    export PATH="$LLVM_MINGW_ROOT/bin:$PATH"
fi
for tool in x86_64-w64-mingw32-clang llvm-readobj cmake ninja python3 curl tar bzip2; do
    command -v "$tool" >/dev/null || { echo "Missing required tool: $tool" >&2; exit 1; }
done
LLVM_MINGW_ROOT="$(dirname "$(dirname "$(command -v x86_64-w64-mingw32-clang)")")"
export LLVM_MINGW_ROOT

mkdir -p "$CACHE" "$OUT"
CACHE="$(cd "$CACHE" && pwd)"
OUT="$(cd "$OUT" && pwd)"
TOOLCHAIN="$ROOT/windows/cmake/llvm-mingw-x86_64.cmake"
BUILD="$CACHE/build-x64"

JOBS="$JOBS" "$ROOT/tailrtc/scripts/build_mbedtls_min_mingw.sh" \
    "$TOOLCHAIN" "$CACHE/mbedtls" "$CACHE/mbedtls-work"
export TAILRTC_MBEDTLS_PREFIX="$CACHE/mbedtls"

# zopfli for the portable zip, at the version release.ps1 pins.
PYDEPS="$CACHE/pydeps"
if ! PYTHONPATH="$PYDEPS" python3 -c 'import zopfli' 2>/dev/null; then
    python3 -m pip install --quiet --disable-pip-version-check --target "$PYDEPS" \
        -r "$ROOT/windows/requirements-release.txt"
fi

configure() { # <setup payload or empty>
    cmake -S "$ROOT/windows" -B "$BUILD" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
        -DCMAKE_BUILD_TYPE=Release \
        -DTAILREMOTE_VERSION="$VERSION" \
        -DTAILREMOTE_BUILD_TESTS="$TESTS" \
        -DTAILREMOTE_HTTP_TESTS="$TESTS" \
        -DTAILREMOTE_SETUP_PAYLOAD="$1"
}
configure ""
cmake --build "$BUILD" --parallel "$JOBS"

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/tailremote-stage.XXXXXXXX")"
trap 'rm -rf "$STAGE"' EXIT
BUNDLE="$STAGE/TailRemote"
mkdir -p "$BUNDLE"
cp "$BUILD/TailRemote.exe" "$BUILD/TailRemoteNet.exe" "$BUILD/tailremote.com" "$BUNDLE/"
cp -R "$ROOT/web" "$BUNDLE/Web"
rm -f "$BUNDLE/Web/icon-180.png"
python3 "$ROOT/scripts/minify-web.py" "$BUNDLE/Web"
cp "$ROOT/LICENSE" "$ROOT/THIRD_PARTY_LICENSES.md" "$BUNDLE/"
# These binaries statically link the MinGW-w64 runtime, whose license asks for this notice.
NOTICE="$LLVM_MINGW_ROOT/x86_64-w64-mingw32/share/mingw32/COPYING.MinGW-w64-runtime.txt"
[[ -f "$NOTICE" ]] || { echo "Missing MinGW-w64 runtime license: $NOTICE" >&2; exit 1; }
{ printf '\n---\n\n```text\n'; cat "$NOTICE"; printf '\n```\n'; } >> "$BUNDLE/THIRD_PARTY_LICENSES.md"

ZIP="$OUT/TailRemote-$VERSION-windows-x64.zip"
SETUP="$OUT/TailRemote-$VERSION-windows-x64-setup.exe"
rm -f "$ZIP" "$SETUP"
PYTHONPATH="$PYDEPS" python3 "$ROOT/windows/package_payload.py" zip "$BUNDLE" "$ZIP"
PAYLOAD="$CACHE/payload.trl2"
python3 "$ROOT/windows/package_payload.py" payload "$BUNDLE" "$PAYLOAD"
configure "$PAYLOAD"
cmake --build "$BUILD" --parallel "$JOBS" --target TailRemote.Setup
cp "$BUILD/TailRemote.Setup.exe" "$SETUP"

python3 "$ROOT/scripts/verify-windows-binaries.py" --version "$VERSION" --payload "$PAYLOAD" \
    "$BUILD/TailRemote.exe" "$BUILD/TailRemoteNet.exe" "$BUILD/tailremote.com" "$SETUP"

echo "Binaries:  $BUILD/TailRemote.exe  $BUILD/TailRemoteNet.exe  $BUILD/tailremote.com"
echo "Zip:       $ZIP"
echo "Setup:     $SETUP"
echo "Sizes (bytes): app $(stat -c %s "$BUNDLE/TailRemote.exe"), network process $(stat -c %s "$BUNDLE/TailRemoteNet.exe"), web $(find "$BUNDLE/Web" -type f -printf '%s\n' |
    awk '{n += $1} END {print n}'), zip $(stat -c %s "$ZIP"), setup $(stat -c %s "$SETUP") (soft budget 500000)"
