#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SOURCE_DIR="$(cd "${SCRIPT_DIR}/../../.." && pwd)"
BINARY=""
VERSION=""
ARCH=""
OUT_DIR="."

usage() {
    cat <<'EOF'
Usage: build-deb.sh --binary <path> --version <ver> [--arch <amd64|arm64>] [--out-dir <dir>] [--source-dir <dir>]
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --binary)
            BINARY="${2:-}"
            shift 2
            ;;
        --version)
            VERSION="${2:-}"
            shift 2
            ;;
        --arch)
            ARCH="${2:-}"
            shift 2
            ;;
        --out-dir)
            OUT_DIR="${2:-}"
            shift 2
            ;;
        --source-dir)
            SOURCE_DIR="${2:-}"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Error: unknown argument: $1" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [[ -z "$BINARY" || ! -f "$BINARY" ]]; then
    echo "Error: --binary must point to an existing file." >&2
    exit 1
fi

VERSION="${VERSION#v}"
if [[ -z "$VERSION" || ! "$VERSION" =~ ^[0-9][A-Za-z0-9.+:~-]*$ ]]; then
    echo "Error: --version must be a valid Debian version (got '${VERSION}')." >&2
    exit 1
fi

if [[ -z "$ARCH" ]]; then
    if command -v dpkg >/dev/null 2>&1; then
        ARCH="$(dpkg --print-architecture)"
    else
        case "$(uname -m)" in
            x86_64|amd64) ARCH="amd64" ;;
            aarch64|arm64) ARCH="arm64" ;;
            *)
                echo "Error: unsupported host architecture: $(uname -m)" >&2
                exit 1
                ;;
        esac
    fi
fi

if [[ "$ARCH" != "amd64" && "$ARCH" != "arm64" ]]; then
    echo "Error: --arch must be 'amd64' or 'arm64' (got '${ARCH}')." >&2
    exit 1
fi

if ! command -v dpkg-deb >/dev/null 2>&1; then
    echo "Error: dpkg-deb is required." >&2
    exit 1
fi

if command -v ldd >/dev/null 2>&1; then
    LDD_OUT="$(ldd "$BINARY" 2>&1 || true)"
    if printf '%s\n' "$LDD_OUT" | grep -qiE 'libgtk|libgdk|libQt[0-9]|libwebkit'; then
        echo "Error: unexpected GUI toolkit dependency in ${BINARY}:" >&2
        printf '%s\n' "$LDD_OUT" >&2
        exit 1
    fi
fi

# Whoever builds the package maintains it; set MAINTAINER="Name <email>" before sharing one.
MAINTAINER="${MAINTAINER:-Farview local build <root@localhost>}"

WORK_DIR="$(mktemp -d)"
STAGE_DIR="${WORK_DIR}/pkg"
SHLIB_DIR="${WORK_DIR}/shlib"
trap 'rm -rf "$WORK_DIR"' EXIT
mkdir -p "$STAGE_DIR" "$SHLIB_DIR"

install -Dm755 "$BINARY" "${STAGE_DIR}/usr/bin/farview"
if command -v strip >/dev/null 2>&1; then
    strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag \
        "${STAGE_DIR}/usr/bin/farview"
fi

install -Dm644 "${SOURCE_DIR}/linux/packaging/farview-host.service" \
    "${STAGE_DIR}/usr/lib/systemd/user/farview-host.service"
install -Dm755 "${SOURCE_DIR}/linux/packaging/farview-boot-login" \
    "${STAGE_DIR}/usr/lib/farview/farview-boot-login"
ln -s ../lib/farview/farview-boot-login "${STAGE_DIR}/usr/bin/farview-boot-login"
install -Dm755 "${SOURCE_DIR}/linux/packaging/waybar-farview.sh" \
    "${STAGE_DIR}/usr/share/farview/waybar-farview.sh"
install -Dm644 "${SOURCE_DIR}/linux/packaging/farview.desktop" \
    "${STAGE_DIR}/usr/share/applications/farview.desktop"

install -dm755 "${STAGE_DIR}/usr/share/farview/web"
cp -a "${SOURCE_DIR}/web/." "${STAGE_DIR}/usr/share/farview/web/"
python3 "${SOURCE_DIR}/scripts/minify-web.py" "${STAGE_DIR}/usr/share/farview/web"

install -dm755 "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps"
ln -s /usr/share/farview/web/icon.svg \
    "${STAGE_DIR}/usr/share/icons/hicolor/scalable/apps/farview.svg"

install -dm755 "${STAGE_DIR}/usr/share/doc/farview"
cat > "${STAGE_DIR}/usr/share/doc/farview/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: farview
Comment: Farview is a modified version of TailRemote 2.5.0 by Lewis Orton
 (https://github.com/LewisOrton/tailremote), changed in December 2026.
 See NOTICE.md in this directory.

Files: *
Copyright: 2025-2026 Lewis Orton (TailRemote)
  2026 Farview modifications
License: AGPL-3.0-only
 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU Affero General Public License version 3
 as published by the Free Software Foundation.
 .
 The full license text is in LICENSE in this directory. Third-party notices
 are in THIRD_PARTY_LICENSES.md.
EOF
chmod 0644 "${STAGE_DIR}/usr/share/doc/farview/copyright"
for doc in LICENSE NOTICE.md THIRD_PARTY_LICENSES.md README.md; do
    install -m 644 "${SOURCE_DIR}/${doc}" "${STAGE_DIR}/usr/share/doc/farview/${doc}"
done

INSTALLED_SIZE="$(du -sk "${STAGE_DIR}" | awk '{print $1}')"

DLOPEN_DEPENDS="curl, libcurl4t64 | libcurl4, libwayland-cursor0, libxkbcommon0, libcairo2, libpango-1.0-0, libpangocairo-1.0-0, libpam0g"
SHLIBS_DEPENDS=""
if command -v dpkg-shlibdeps >/dev/null 2>&1; then
    mkdir -p "${SHLIB_DIR}/debian"
    cat > "${SHLIB_DIR}/debian/control" <<EOF
Source: farview

Package: farview
Architecture: ${ARCH}
EOF
    SHLIBS_OUT="$(cd "$SHLIB_DIR" && dpkg-shlibdeps -O "${STAGE_DIR}/usr/bin/farview" 2>/dev/null || true)"
    SHLIBS_DEPENDS="$(printf '%s\n' "$SHLIBS_OUT" | sed -n 's/^shlibs:Depends=//p' | head -n 1)"
fi

if [[ -n "$SHLIBS_DEPENDS" ]]; then
    DEPENDS="${SHLIBS_DEPENDS}, ${DLOPEN_DEPENDS}"
else
    DEPENDS="libc6, libssl3t64 | libssl3, libwayland-client0, libx11-6, libxext6, libxtst6, libxfixes3, libxrandr2, libxdamage1, libpipewire-0.3-0t64 | libpipewire-0.3-0, libsystemd0, ${DLOPEN_DEPENDS}"
fi

SW_CODEC_RECOMMENDS="libx264-165 | libx264-164 | libx264-163 | libopenh264-8 | libopenh264-7 | libopenh264-6"
if [[ "$ARCH" == "amd64" ]]; then
    RECOMMENDS="libva2, libva-drm2, mesa-va-drivers, intel-media-va-driver, ${SW_CODEC_RECOMMENDS}, xdg-desktop-portal, wl-clipboard, xclip, zenity, libpulse0"
else
    RECOMMENDS="libva2, libva-drm2, mesa-va-drivers, ${SW_CODEC_RECOMMENDS}, xdg-desktop-portal, wl-clipboard, xclip, zenity, libpulse0"
fi

install -dm755 "${STAGE_DIR}/DEBIAN"
cat > "${STAGE_DIR}/DEBIAN/control" <<EOF
Package: farview
Version: ${VERSION}
Section: net
Priority: optional
Architecture: ${ARCH}
Maintainer: ${MAINTAINER}
Installed-Size: ${INSTALLED_SIZE}
Depends: ${DEPENDS}
Recommends: ${RECOMMENDS}
Suggests: tailscale, libnotify-bin, swaylock
Description: Remote desktop host for Wayland and Xorg over Tailscale
 Pure-C11 remote desktop host for Xorg and Wayland (GNOME, KDE, Hyprland, Sway)
 with hardware-accelerated video encoding and WebRTC streaming.
EOF
chmod 0644 "${STAGE_DIR}/DEBIAN/control"

cat > "${STAGE_DIR}/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "configure" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postinst"

# Removing the package must not leave an automatic login behind.
cat > "${STAGE_DIR}/DEBIAN/prerm" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "remove" ] && [ -z "${DPKG_ROOT:-}" ] && [ -f /etc/farview/boot-login.conf ]; then
    /usr/lib/farview/farview-boot-login disable
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/prerm"

cat > "${STAGE_DIR}/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e

if [ "$1" = "remove" ] || [ "$1" = "purge" ]; then
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
fi
EOF
chmod 0755 "${STAGE_DIR}/DEBIAN/postrm"

mkdir -p "$OUT_DIR"
DEB_PATH="${OUT_DIR}/farview_${VERSION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group -Zxz -z9 -Sextreme "$STAGE_DIR" "$DEB_PATH"

if [[ "$ARCH" == "amd64" ]]; then
    DATA_FILTERS=(--x86 --lzma2=preset=9e,dict=1MiB,lc=4,lp=0,pb=0,mf=bt2,nice=128,depth=1024)
else
    DATA_FILTERS=(--lzma2=preset=9e,dict=1MiB,lc=1,lp=2,pb=2,mf=bt2,nice=64,depth=0)
fi
dpkg-deb --fsys-tarfile "$DEB_PATH" | xz -T1 -c "${DATA_FILTERS[@]}" > "${WORK_DIR}/data.tar.xz"
ar rD "$DEB_PATH" "${WORK_DIR}/data.tar.xz"

DEB_BYTES="$(wc -c < "$DEB_PATH" | tr -d ' ')"
echo "Built ${DEB_PATH} (${DEB_BYTES} bytes)"
