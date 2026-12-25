# Linux host

Native C11 Wayland host with PipeWire audio, Wayland/portal capture and input, hardware HEVC/H.264 encoding (NVENC, VA-API, and x264/OpenH264 software fallback), native Wayland Hub UI, clipboard sync (`wl-clipboard`), sleep inhibit, Wake-on-LAN, and optional updates from your own feed.

## Install

- **Arch Linux / Omarchy (x86_64):**
  ```sh
  sudo pacman -U tailremote-*.pkg.tar.zst
  systemctl --user enable --now tailremote-host.service
  ```
- **Ubuntu 24.04+ / Debian (amd64 / arm64):**
  ```sh
  sudo apt install ./tailremote*amd64.deb   # or tailremote*arm64.deb
  systemctl --user enable --now tailremote-host.service
  ```

Enable HTTPS Certificates in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns) (or turn on **LAN / VPN** mode, see below), then run `tailremote status` or open the Hub UI (`tailremote`) to connect.

## LAN / VPN (Direct Network) mode

Off until you turn it on with `tailremote direct on` or in the Hub UI. It is plain HTTP and **not encrypted**, so use it only on a network you trust or inside a VPN.

- Access uses a random 130-bit token, carried in the QR code and share link. Older 6-character passcodes are deleted and turn the mode off.
- Only private, link-local and CGNAT (Tailscale) source addresses are accepted.
- Remote unlock refuses a password over plain LAN HTTP. Use the Tailscale address. `TAILREMOTE_ALLOW_PLAINTEXT_UNLOCK=1` in the service environment overrides this and sends the password in the clear.

## Logging in after a reboot

The viewer can unlock a locked session but cannot use the login screen. If you want to get in after a reboot:

```sh
systemctl --user enable tailremote-host.service
sudo tailremote-boot-login enable --user "$USER"      # KDE/SDDM: add --session plasma; greetd: --session sway
sudo tailremote-boot-login status
sudo tailremote-boot-login disable
```

This logs you in automatically at boot and locks the screen at once. If the lock cannot be confirmed, the session is ended; if the guard cannot run, the automatic login is removed. Viewers are refused until the lock is confirmed. It works with GDM, SDDM and greetd, Wayland only; wlroots compositors need `swaylock`.

The tradeoffs:

- A full-disk-encryption passphrase is still typed at the machine (unless a TPM unlocks the disk).
- The session exists before anyone types a password. Someone at the machine in the seconds before the lock could use it.
- The login keyring / KWallet is not unlocked by an automatic login, and the viewer's unlock form does not unlock it either, so apps may prompt or lack saved secrets.
- The viewer's one-tap unlock form is GNOME only. On KDE and wlroots, type the password into the lock screen shown in the viewer.

## Updates

No update server is built in. Install new packages by hand, or set `TAILREMOTE_UPDATE_URL` to an HTTPS `latest.json` you control; packages must sit under the same directory and list a SHA-256.

## Support Matrix

### Tested & Supported

These environments are actively tested on real x86_64 and ARM64 (`.deb`) setups and receive full bugfix support:

| Environment | Packaging | Capture & Input | Audio | Virtual Display | Hardware Video |
| :--- | :--- | :--- | :---: | :---: | :--- |
| **Hyprland** (Omarchy / Arch) | `.pkg.tar.zst` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **Sway** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **GNOME Wayland** (Ubuntu 24.04+ / Arch) | `.deb` / `.pkg.tar.zst` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**¹ | NVENC / VA-API / SW |
| **KDE Plasma 6 Wayland** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**² | NVENC / VA-API / SW |

<sub>¹ GNOME virtual displays use `xdg-desktop-portal` with live Match Screen resize; requires a one-time local approval (remembered automatically) and an active unlocked session.</sub><br />
<sub>² KDE virtual displays require Plasma 6.5+ (live Match Screen resize requires Plasma 6.8+) and a one-time local approval (remembered automatically).</sub><br />
<sub>System audio uses PipeWire across all supported sessions. Display wake (DPMS) works on Hyprland and Sway; sleep inhibit works everywhere.</sub>

### Best-Effort

May work via standard Wayland protocols, without per-compositor guarantees:

- Other Wayland compositors implementing `xdg-desktop-portal` (`ScreenCast` + `RemoteDesktop`) + PipeWire, or standard `wlroots` screencopy / virtual-pointer / virtual-keyboard protocols (e.g. Niri, River, COSMIC).
- Other Linux distributions (e.g. Fedora, NixOS, openSUSE) built from source with CMake + Ninja.

### Not Supported

- **X11 sessions** (Wayland only).
- Legacy distributions without PipeWire and `xdg-desktop-portal`.

## Requesting New Distros or Compositors

To keep issues organized, please upvote or comment on the pinned **[Linux Support Tracking Issue (#1)](https://github.com/LewisOrton/tailremote/issues/1)** for additional distributions, package formats (`.rpm`, Nix, Flatpak), Wayland compositors, or architectures. Open a separate issue only for concrete bugs on **Tested & Supported** setups above.

## Build from source

Requires CMake 3.20+, Ninja, pkg-config, a C11 compiler, Wayland development headers (`wayland-protocols`), DRM headers (`libdrm-dev` / `libdrm`), OpenSSL (`libssl-dev` / `openssl`), and PAM headers (`libpam0g-dev` / `pam`). Install PipeWire (`libpipewire-0.3-dev`) for audio/portal capture and `libsystemd` (`libsystemd-dev`) for `xdg-desktop-portal` support, plus `libei` (`libei-dev`) for virtual display input (`libxkbcommon` and `wl-clipboard` are runtime dependencies):

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Run the C contract test suite with:

```sh
ctest --test-dir linux/build --output-on-failure
```
