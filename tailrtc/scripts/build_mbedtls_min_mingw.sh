#!/usr/bin/env bash
# llvm-mingw cross build of the minimal Mbed TLS that build_mbedtls_min.ps1 produces
# for Windows (CNG ALT headers, plus a DTLS-server-only mbedtls_srv).
# Usage: build_mbedtls_min_mingw.sh <toolchain-file> <install-dir> <work-dir>
# Set JOBS to limit parallelism.
set -euo pipefail

[[ $# -eq 3 ]] || { echo "usage: $0 <toolchain-file> <install-dir> <work-dir>" >&2; exit 2; }
TOOLCHAIN="$(realpath "$1")"
INSTALL_DIR="$(realpath -m "$2")"
WORK_DIR="$(realpath -m "$3")"
JOBS="${JOBS:-$(nproc)}"

TAILRTC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CONFIG_FILE="$TAILRTC_DIR/third_party/mbedtls_tailrtc_config.h"
CNG_ALT_DIR="$TAILRTC_DIR/third_party/cng_alt"

MBEDTLS_VERSION="3.6.4"
MBEDTLS_TARBALL="mbedtls-${MBEDTLS_VERSION}.tar.bz2"
MBEDTLS_URL="https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${MBEDTLS_VERSION}/${MBEDTLS_TARBALL}"
MBEDTLS_SHA256="ec35b18a6c593cf98c3e30db8b98ff93e8940a8c4e690e66b41dfc011d678110"

sha256() { sha256sum "$1" | awk '{print $1}'; }

STAMP_FILE="$INSTALL_DIR/.tailrtc-mbedtls-stamp"
EXPECTED_STAMP="$(
    echo "$MBEDTLS_VERSION $MBEDTLS_SHA256 llvm-mingw-x86_64"
    sha256sum "$CONFIG_FILE" "$CNG_ALT_DIR"/*.h "$TOOLCHAIN" "${BASH_SOURCE[0]}" | awk '{print $1}'
    "${LLVM_MINGW_ROOT:+$LLVM_MINGW_ROOT/bin/}x86_64-w64-mingw32-clang" --version | head -n 1
)"
if [[ -f "$INSTALL_DIR/lib/libmbedtls_srv.a" && -f "$STAMP_FILE" &&
      "$(cat "$STAMP_FILE")" == "$EXPECTED_STAMP" ]]; then
    echo "Minimal Mbed TLS ${MBEDTLS_VERSION} is already up to date at $INSTALL_DIR"
    exit 0
fi

mkdir -p "$WORK_DIR"
TARBALL="$WORK_DIR/$MBEDTLS_TARBALL"
if [[ ! -f "$TARBALL" || "$(sha256 "$TARBALL")" != "$MBEDTLS_SHA256" ]]; then
    echo "Downloading Mbed TLS ${MBEDTLS_VERSION}..."
    curl -fsSL --retry 3 --retry-delay 2 -o "$TARBALL.tmp" "$MBEDTLS_URL"
    ACTUAL="$(sha256 "$TARBALL.tmp")"
    if [[ "$ACTUAL" != "$MBEDTLS_SHA256" ]]; then
        rm -f "$TARBALL.tmp"
        echo "SHA-256 mismatch for $MBEDTLS_TARBALL (expected $MBEDTLS_SHA256, got $ACTUAL)" >&2
        exit 1
    fi
    mv "$TARBALL.tmp" "$TARBALL"
fi

SRC_DIR="$WORK_DIR/mbedtls-${MBEDTLS_VERSION}"
rm -rf "$SRC_DIR" "$WORK_DIR/build" "$WORK_DIR/build-srv" "$INSTALL_DIR"
tar -xjf "$TARBALL" -C "$WORK_DIR"
cp "$CONFIG_FILE" "$SRC_DIR/include/mbedtls/mbedtls_config.h"
cp "$CNG_ALT_DIR"/*.h "$SRC_DIR/include/mbedtls/"

# Counterpart of the ps1's /O1 /Ob0 /Gy /Gw /GL plus MSVC's default /GS.
C_FLAGS="-Oz -ffunction-sections -fdata-sections -flto=full -fstack-protector-strong -D_WIN32_WINNT=0x0A00 -DNDEBUG"

configure() { # <build-dir> <extra C flags>
    cmake -S "$SRC_DIR" -B "$1" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
        -DCMAKE_BUILD_TYPE=MinSizeRel \
        -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR" \
        -DCMAKE_INSTALL_LIBDIR=lib \
        -DCMAKE_C_FLAGS_MINSIZEREL="$C_FLAGS $2" \
        -DENABLE_TESTING=OFF \
        -DENABLE_PROGRAMS=OFF \
        -DUSE_STATIC_MBEDTLS_LIBRARY=ON \
        -DUSE_SHARED_MBEDTLS_LIBRARY=OFF \
        -DMBEDTLS_FATAL_WARNINGS=OFF >/dev/null
}

echo "Building minimal Mbed TLS ${MBEDTLS_VERSION}..."
configure "$WORK_DIR/build" ""
cmake --build "$WORK_DIR/build" --parallel "$JOBS"
cmake --install "$WORK_DIR/build" >/dev/null

echo "Building DTLS-server-only libmbedtls_srv.a..."
configure "$WORK_DIR/build-srv" "-DTAILRTC_DTLS_SERVER_ONLY=1"
cmake --build "$WORK_DIR/build-srv" --target mbedtls --parallel "$JOBS"
cp "$WORK_DIR/build-srv/library/libmbedtls.a" "$INSTALL_DIR/lib/libmbedtls_srv.a"

cp "$CONFIG_FILE" "$INSTALL_DIR/include/mbedtls/mbedtls_config.h"
cp "$CNG_ALT_DIR"/*.h "$INSTALL_DIR/include/mbedtls/"
printf '%s\n' "$EXPECTED_STAMP" > "$STAMP_FILE"
rm -rf "$SRC_DIR" "$WORK_DIR/build" "$WORK_DIR/build-srv"
echo "Installed minimal Mbed TLS ${MBEDTLS_VERSION} to $INSTALL_DIR"
