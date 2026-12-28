# Farview Linux host

Part of Farview, a modified version of TailRemote by Lewis Orton
([NOTICE.md](../NOTICE.md)). A native C11 host for Xorg and Wayland, with PipeWire or
PulseAudio sound, X11, wlroots or portal capture and input, NVENC / VA-API / software encoding, a
Wayland panel, clipboard sync, sleep inhibit and Wake-on-LAN.

**This host has not been run on a real Linux computer.** It builds, tests and
installs on a clean Ubuntu 24.04, and worked in a virtual machine with a
headless Sway and greetd (video, input, clipboard, upload, LAN mode, boot
login and unlock). The Xorg path is tested on Ubuntu 22.04 and 24.04 on a
virtual X server, including sound (`tests/e2e/x11_session.mjs`). GNOME, KDE,
Hyprland, GDM, SDDM and a GPU are untested.

## Build and install

See [the main README](../README.md#install-on-linux) for the package list.

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
ctest --test-dir linux/build --output-on-failure
./linux/packaging/deb/build-deb.sh --binary linux/build/farview --version 2.5.2 --out-dir dist
sudo apt install ./dist/farview_2.5.2_amd64.deb
systemctl --user enable --now farview-host.service
```

On Arch, run `makepkg -si` in `linux/packaging/arch`.

The build needs CMake 3.20+, Ninja, pkg-config, a C11 compiler, OpenSSL 3, and
the Wayland, `wayland-protocols`, libdrm, PAM and X11 headers (`libx11-dev
libxext-dev libxtst-dev libxfixes-dev libxrandr-dev libxdamage-dev`). PipeWire, `libsystemd`
and `libei` headers are optional to the build but leave features out when
missing (audio, portal capture and input, unlock, virtual display input), so
install them. The tests also need `libxkbcommon0`, `curl` and an H.264 library
(`libx264-dev`).

On Sway, Hyprland and other wlroots compositors, enabling the service is not
enough: add `exec systemctl --user start farview-host.service` to the Sway config
(Hyprland: `exec-once = ...`). See
[the main README](../README.md#start-it).

## First connection

With Tailscale signed in and HTTPS Certificates enabled:

```sh
sudo tailscale set --operator="$USER"          # lets your user run 'tailscale serve'
systemctl --user restart farview-host.service
farview status                                 # shows the address
```

The host listens on `127.0.0.1:7442`; `tailscale serve` publishes it on HTTPS
port 7443. GNOME and KDE may ask on the host screen to approve screen sharing
and remote input the first time.

## Commands

| Command | |
| :--- | :--- |
| `farview` | open the panel (or run the host when there is no display) |
| `farview start` / `stop` / `status` | control the service; show address and diagnostics |
| `farview direct on` / `off` / `status` | LAN / VPN mode |
| `farview direct token` / `rotate-token` / `port <N>` | its token and port |
| `farview wake <peer\|mac>` | wake another computer |
| `farview --help` | everything else |

Logs: `journalctl --user -u farview-host.service`.

## LAN / VPN (Direct Network) mode

Off until you turn it on with `farview direct on` or in the panel. It is plain
HTTP and **not encrypted**, so use it only on a network you trust or inside a VPN.

- Access uses a random 130-bit token, carried in the QR code and share link.
  Older 6-character passcodes are deleted and turn the mode off.
- Only private, link-local and CGNAT (Tailscale) source addresses are accepted.
- Remote unlock refuses a password over plain LAN HTTP. Use the Tailscale
  address. `FARVIEW_ALLOW_PLAINTEXT_UNLOCK=1` in the service environment
  overrides this and sends the password in the clear.

## Logging in after a reboot

The viewer can unlock a locked session but cannot use the login screen. If you
want to get in after a reboot:

```sh
systemctl --user enable farview-host.service
sudo farview-boot-login enable --user "$USER"      # KDE: add --session plasma; greetd: --session sway
sudo farview-boot-login status
sudo farview-boot-login disable
```

This logs you in automatically at boot and locks the screen at once. If the lock
cannot be confirmed, the session is ended; if the guard cannot run, the automatic
login is removed. Viewers are refused until the lock is confirmed. It is written
for GDM, SDDM and greetd, Wayland only; wlroots compositors need `swaylock`, and
the line in their config that starts the host (above). Removing the package
turns it off.

`disable` refuses, and leaves the lock guard in place, if an automatic login for
that user is still configured afterwards (for example because another tool
rewrote the display manager's file). Remove that setting and run it again.

The tradeoffs:

- A full-disk-encryption passphrase is still typed at the machine (unless a TPM
  unlocks the disk).
- The session exists before anyone types a password. Someone at the machine in
  the seconds before the lock could use it.
- The login keyring / KWallet is not unlocked by an automatic login, and the
  viewer's unlock form does not unlock it either, so apps may prompt or lack
  saved secrets.
- The viewer's one-tap unlock form is GNOME only. On KDE and wlroots, type the
  password into the lock screen shown in the viewer.

Try it with a keyboard and screen attached the first time.

## Updates

No update server is built in. Install new packages by hand. To check a feed you
run yourself, set `FARVIEW_UPDATE_URL` to the HTTPS address of its
`latest.json`; packages must sit under the same directory and list a SHA-256.
`scripts/generate-latest-json.mjs` writes that file from a folder of packages:

```sh
node scripts/generate-latest-json.mjs --version 2.5.2 --dir dist \
  --base-url https://updates.example.com/farview
FARVIEW_UPDATE_URL=https://updates.example.com/farview/latest.json farview update --check
```

The feed is not signed: whoever controls that server can have you install
anything.

## Desktops

The code has paths for these; none has been verified for this fork:

| Desktop | Capture and input | Virtual display |
| :--- | :--- | :--- |
| Hyprland, Sway and other wlroots | Wayland protocols | Hyprland and Sway |
| GNOME | `xdg-desktop-portal` + PipeWire | yes, after a one-time approval |
| KDE Plasma 6 | `xdg-desktop-portal` + PipeWire | Plasma 6.5+ (live resize 6.8+) |

| Any desktop on Xorg | X11 (MIT-SHM, XTEST) | no |

On Xorg, install `xclip` for the clipboard. There the desktop icon turns the
host on and shows its address; the settings window, getting in after a reboot
and virtual displays are Wayland only.
