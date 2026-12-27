<img src="web/icon.svg" width="72" height="72" alt="">

# Farview

Remote desktop for your own Windows, Linux (Wayland) and macOS computers. The computer
you want to control runs a small native host; the computer you sit at only needs
a browser. The two talk directly, over [Tailscale](https://tailscale.com) or your
own local network, with no relay server and no account beyond Tailscale's.

> **Farview is a modified version of [TailRemote](https://github.com/LewisOrton/tailremote)
> by Lewis Orton**, based on 2.5.0 and changed in December 2026. It is not the
> original, and TailRemote's author does not support it. Licence: AGPL-3.0, the
> same as TailRemote. What changed is listed in [NOTICE.md](NOTICE.md).

## Read this first: what has and has not been tested

| | |
| :--- | :--- |
| **Linux** | Builds, tests and installs from the steps below on a clean Ubuntu 24.04. In a virtual machine with a headless Sway, the viewer got video, sent mouse and keyboard input, and unlocked the screen after a reboot with boot login (greetd). **Never run on a real Linux computer**: GNOME, KDE, Hyprland, GDM, SDDM, GPU encoding and audible sound are untested. |
| **Windows** | Builds and packages on GitHub's Windows Server machines, where the unit and web-server tests pass; the silent installer has run under Wine. **Never used on a real Windows desktop**: screen capture, input, UAC, the lock screen and GPU encoding are untested. Work through [docs/WINDOWS-CHECKLIST.md](docs/WINDOWS-CHECKLIST.md) before relying on it. |
| **macOS** | Builds on GitHub's Apple Silicon Mac, where the Swift tests pass. **Never used on a real Mac**: screen capture, input, the macOS permissions, audio and unlock are untested. |
| **Viewer (browser)** | Automated tests, a headless Chromium smoke test, and headless Chrome against the Linux host above. Not tried against a Windows host. |
| **Over Tailscale** | Not tried end to end; a stand-in for `tailscale serve` was used. |

Set it up while you can still reach both computers in person.

## Download and install

Get the files from **[the latest release](../../releases/latest)**. None of them
is code-signed, so Windows and macOS warn you the first time.

**Every computer:** install [Tailscale](https://tailscale.com/download), sign in,
and turn on **MagicDNS** and **HTTPS Certificates** in the
[admin console](https://login.tailscale.com/admin/dns). You only install Farview
on computers you want to control; to connect to one, open its address in a browser.

### Windows 10 or 11 (x64)

1. Download `Farview-2.5.0-windows-x64-setup.exe` and run it. Click **More info**,
   then **Run anyway**.
2. Keep **Allow remote unlock & UAC control** ticked.
3. Right-click the Tailscale icon by the clock, then **Preferences**,
   **Run unattended**.
4. Open Farview. It shows the address and a QR code.

If Windows Defender blocks the installer, do not override it: tell whoever sent
you here.

### macOS 13 or later (Apple Silicon)

1. Download `Farview-macos-arm64.zip`, unzip it and drag **Farview** to Applications.
2. Open it. When macOS blocks it, go to **System Settings > Privacy & Security**
   and click **Open Anyway**.
3. In the same settings page, allow Farview under **Screen Recording** and
   **Accessibility**, then quit and reopen it. It shows the address and a QR code.

### Linux (Ubuntu 24.04 or later, Debian; Wayland, not X11)

Download the `.deb` for your processor (`amd64` for most PCs), then, in the folder
it is in:

```sh
sudo apt install ./farview_2.5.0_amd64.deb
sudo tailscale set --operator="$USER"
systemctl --user enable --now farview-host.service
farview status
```

On Sway, Hyprland and other wlroots desktops, also see [Start it](#start-it).

## What it does

- Screen and system audio, with hardware H.264 / HEVC encoding where available
- Mouse, keyboard, touch and text input
- Clipboard, file upload and download, drag and drop
- Unlocking a locked computer, and getting in after a reboot (opt-in)
- Virtual display, matching the screen to the viewing device
- Wake-on-LAN, including through another computer on the same network
- Tailscale mode (HTTPS, the default) or LAN / VPN mode (plain HTTP)

Which of these a particular computer offers depends on its desktop and hardware.

## What you need

- A host: Windows 10 or 11 (x64); a Linux Wayland desktop (Ubuntu 24.04+,
  Debian, Arch; GNOME, KDE Plasma, Sway, Hyprland; X11 is not supported); or
  macOS 13 or later (untested).
- A viewer: a current browser. Chrome, Edge or another Chromium browser gives the
  most (full keyboard capture, desktop shortcuts).
- Tailscale on both, signed in to the same tailnet, with **MagicDNS** and
  **HTTPS Certificates** turned on in the
  [admin console](https://login.tailscale.com/admin/dns).

Ready-made files are under [Download and install](#download-and-install). The rest of
this page also covers building them yourself.

## Install on Linux

### Ubuntu 24.04+ / Debian

On the computer you want to control, in a copy of this source tree:

```sh
sudo apt install build-essential cmake ninja-build pkg-config python3 dpkg-dev \
  wayland-protocols libwayland-dev libdrm-dev libssl-dev libpam0g-dev \
  libpipewire-0.3-dev libsystemd-dev libei-dev \
  libxkbcommon0 curl libx264-dev      # the last three are needed by the tests

cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
ctest --test-dir linux/build --output-on-failure

./linux/packaging/deb/build-deb.sh --binary linux/build/farview --version 2.5.0 --out-dir dist
sudo apt install ./dist/farview_2.5.0_amd64.deb      # arm64: farview_2.5.0_arm64.deb
```

### Arch

```sh
cd linux/packaging/arch
makepkg -si
```

The Arch package has not been built or installed for this fork.

### Start it

```sh
systemctl --user enable --now farview-host.service
farview status
```

**Sway, Hyprland and other wlroots compositors** do not start enabled services at
login by themselves. Without the matching line below the host is not running
after a reboot, and nothing can connect:

```
# ~/.config/sway/config, below the "include /etc/sway/config.d/*" line
exec systemctl --user start farview-host.service

# ~/.config/hypr/hyprland.conf
exec-once = systemctl --user start farview-host.service
```

`farview` with no arguments opens the panel. More in
[linux/README.md](linux/README.md).

## Install on Windows

### 1. Build the installer

Either **on a Linux machine** (the route that has actually been run). It needs
[llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (the UCRT build),
CMake 3.24+, Ninja, Python 3 with pip, curl and bzip2:

```sh
LLVM_MINGW_ROOT=/path/to/llvm-mingw scripts/cross-build-windows.sh --version 2.5.0
# -> dist/Farview-2.5.0-windows-x64-setup.exe and a portable .zip
```

Or **on Windows** with Visual Studio 2022 C++ Build Tools, CMake 3.24+, Python 3
and a Windows SDK (not run for this fork):

```powershell
.\windows\release.ps1 -Version 2.5.0   # builds, then puts setup.exe and the .zip in dist\
```

### 2. Install

1. If TailRemote is installed, quit it and preferably uninstall it (see
   [Coming from TailRemote](#coming-from-tailremote)).
2. Run `Farview-2.5.0-windows-x64-setup.exe`. The build is **not code-signed**,
   so Windows SmartScreen will warn: *More info*, then *Run anyway*, only for a
   file you built yourself or got from this repository's releases.
3. Farview installs to `C:\Program Files\Farview`, adds the `farview` command,
   and starts with your login.

More in [windows/README.md](windows/README.md).

## Install on macOS

Not yet used on a real Mac. With Xcode 15.3+ (or its Command Line Tools) and CMake,
on the Mac you want to control:

```sh
tailrtc/scripts/build_mbedtls_min.sh
macos/install.sh
```

Then open Farview and grant Screen Recording and Accessibility. Details in
[macos/README.md](macos/README.md).

## First connection over Tailscale

1. On both computers, install Tailscale and sign in to the same tailnet. Turn on
   MagicDNS and HTTPS Certificates in the admin console.
2. On the host:
   - **Windows:** open Farview. The panel shows the address and a QR code.
   - **Linux:** let your user publish the address once, then restart the host:

     ```sh
     sudo tailscale set --operator="$USER"
     systemctl --user restart farview-host.service
     farview status
     ```
   - **macOS:** open Farview. The window shows the address and a QR code.
3. On the viewer, open `https://<host-name>.<your-tailnet>.ts.net:7443` and
   connect.
4. On Linux, the desktop may ask on the host's own screen to approve screen
   sharing and remote input the first time. Be there for that.

There is no password or approval prompt inside Farview in this mode: **whoever
your tailnet lets reach port 7443 can control the computer.** Restrict that with
Tailscale access rules if others share your tailnet. See [SECURITY.md](SECURITY.md).

If the page loads but the picture never appears, something is blocking the media:
allow UDP as well as TCP 7443 from the viewer to the host (Tailscale access
rules, and a Linux firewall such as `sudo ufw allow in on tailscale0`).

### Without Tailscale (LAN / VPN mode)

Turn it on in the panel or with `farview direct on`, then open the link or QR
code it shows. It is **plain HTTP and not encrypted**: use it only on a network
you trust, or inside a VPN.

## Getting in after a reboot

### Windows

1. In the panel, turn **Remote unlock** on and accept the administrator prompt.
   This installs the "Farview Remote Unlock Service", which starts with Windows.
2. So that Tailscale is also up before anyone signs in, run
   `tailscale set --unattended` (or turn on *Run unattended* in the Tailscale
   tray menu).
3. Reboot while you are next to it, and check that you can connect and sign in.

### Linux

The Linux host cannot show the login screen. Instead it can log you in at boot
and lock the session at once, so you unlock it from the viewer:

```sh
systemctl --user enable farview-host.service
sudo farview-boot-login enable --user "$USER"   # KDE: add --session plasma; greetd: --session sway
sudo farview-boot-login status
```

Read the tradeoffs in [linux/README.md](linux/README.md#logging-in-after-a-reboot)
before turning it on. A disk-encryption passphrase still has to be typed at the
machine.

## Viewer shortcuts

### A desktop icon for one computer

Run on the computer you **sit at**, with the other computer's Farview address:

```sh
client/linux/install.sh --url https://pc.example.ts.net:7443
```

```powershell
powershell -ExecutionPolicy RemoteSigned -File client\windows\Install-Farview.ps1 -Url https://pc.example.ts.net:7443
```

This opens it in its own window, and can wake it first. See
[client/README.md](client/README.md).

### Keyboard

In full screen (Chromium browser, HTTPS address), Alt+Tab, the Windows / Super
key, Ctrl+W, Ctrl+T and Esc go to the remote computer.

| To | Press |
| :--- | :--- |
| Come back to your own computer | hold **Esc**, or **Ctrl+Alt+Shift+Q** |
| Send Ctrl+Alt+Del to a Windows host | **Ctrl+Alt+End** |

Ctrl+Alt+Del and Win+L always stay with a Windows viewer.

## Sharing Farview

Farview is free software under the [GNU AGPL-3.0](LICENSE). You may give it to
others and change it. In short (the licence itself is what counts):

- **If you give someone a copy**, give them the licence, [NOTICE.md](NOTICE.md)
  and the source of exactly that version, including your changes and the build
  scripts. Keep the copyright notices.
- **If you change it**, say so, with the date, and do not present it as the
  original TailRemote.
- **If other people use a copy you run over a network** (AGPL section 13), offer
  them its source. Farview is already a modified version, so this applies. Publish
  your source somewhere they can reach, replace the "Source code" paragraph in
  [web/about.html](web/about.html) with a link to it, then rebuild and reinstall.

Before publishing, also say in [SECURITY.md](SECURITY.md) how people can report a
problem to you.

## Updating and removing

There is **no automatic update**. Build a new package and install it over the old
one. (Linux can optionally check a feed that you host; see
[linux/README.md](linux/README.md#updates).)

- Linux: `sudo apt remove farview` or `sudo pacman -R farview`.
- Windows: *Settings > Apps > Farview*. Your settings in `%LOCALAPPDATA%\Farview`
  and `C:\ProgramData\Farview` stay behind.

## Coming from TailRemote

Farview uses its own programs, service, folders, settings and package names, so
it does not overwrite TailRemote. Settings are **not** carried over, and both use
the **same network ports**, so do not run both at once. On Linux, stop
TailRemote's service first:

```sh
systemctl --user disable --now tailremote-host.service
```

## Limitations

- See the testing table above: treat every host as new software.
- Builds are not code-signed.
- Windows is x64 only. Linux arm64 has packaging support but has not been built
  for this fork.
- Wayland only on Linux. What works depends on the compositor.
- No relay: the viewer must reach the host over Tailscale, a VPN or the LAN.
- On Linux, the viewer's one-tap unlock form is GNOME only.
- The Windows virtual display needs the third-party
  [Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver),
  which Farview downloads from GitHub only when you ask it to.

## Developing

```sh
node --test tests/*.test.mjs        # viewer
python3 scripts/minify-web.py --check
python3 tests/web_smoke.py          # needs Chrome or Chromium
ctest --test-dir linux/build --output-on-failure
```

Windows tests: [windows/README.md](windows/README.md#tests). macOS tests:
[macos/README.md](macos/README.md#tests).

## Credits and licence

TailRemote is copyright Lewis Orton; Farview would not exist without it.
[AGPL-3.0](LICENSE), no warranty. [Notice and changes](NOTICE.md) ·
[Third-party licences](THIRD_PARTY_LICENSES.md) · [Security](SECURITY.md) ·
Not affiliated with Tailscale Inc.
