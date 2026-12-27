# Farview host for macOS

**This host has not been used on a real Mac yet.** It is TailRemote 2.5.0's macOS
host, renamed, with its updater removed and Farview's safety changes added. It
builds on GitHub's Apple Silicon machines and its Swift tests pass, but screen
capture, input, the macOS permissions, audio and unlock are untested.

## Build and install

On the Mac you want to control (macOS 13 or later), with Xcode 15.3 or later, or
its Command Line Tools (`xcode-select --install`), and CMake
(`brew install cmake`). From the top of the source tree:

```sh
tailrtc/scripts/build_mbedtls_min.sh   # once; downloads and checks Mbed TLS 3.6
macos/install.sh                       # builds, signs, installs
```

`install.sh` puts `Farview.app` in `~/Applications` and links the `farview`
command into `/opt/homebrew/bin`, or `~/.local/bin` if that is not writable.

## Permissions

Open Farview and use the **Grant** buttons, or go to *System Settings > Privacy &
Security*:

- **Screen Recording**, to send the screen;
- **Accessibility**, to control the mouse and keyboard.

Quit and reopen Farview if macOS asks. It may also ask for audio capture (system
sound) and local network access (LAN mode).

With no signing certificate in your keychain the app is signed ad hoc, and macOS
may forget these permissions after each rebuild: remove Farview from the list and
add it again. See also [what this signature does not
protect](../SECURITY.md#macos).

## Connect

Install Tailscale on the Mac and on the viewer, with MagicDNS and HTTPS
Certificates turned on, then open
`https://<mac-name>.<your-tailnet>.ts.net:7443` on the viewer. Farview shows the
address and a QR code.

Without Tailscale, turn on **Direct Network** (in the window, or
`farview direct on`). It is off until you do, and it is **not encrypted**.

## Tests

Needs full Xcode, for XCTest:

```sh
cd macos && swift test
```

## Removing

Turn off Launch at Login and Remote Unlock in the window, run `farview stop`,
then delete `~/Applications/Farview.app`, the `farview` link and
`~/Library/Application Support/Farview`.
