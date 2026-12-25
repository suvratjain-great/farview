# Farview Windows host

Part of Farview, a modified version of TailRemote by Lewis Orton
([NOTICE.md](../NOTICE.md)).

**This host has never run on real Windows.** It has been cross-compiled on Linux,
and some of its tests and the silent installer have run under Wine, which cannot
capture the screen, send input, show the secure desktop or enforce the sandbox.
Before relying on it, work through
[docs/WINDOWS-CHECKLIST.md](../docs/WINDOWS-CHECKLIST.md).

## Install and use

Run `Farview-<version>-windows-x64-setup.exe` (or unpack the portable `.zip` and
run `Farview.exe` in the signed-in session). The files are not code-signed.
Install Tailscale, sign in, and enable MagicDNS and HTTPS Certificates, or use
LAN / VPN mode. The panel shows the address to open on the other computer. The
tray menu opens the panel, shows the About notice and quits the host.

| What | Where |
| :--- | :--- |
| Programs | `C:\Program Files\Farview` |
| Settings | `%LOCALAPPDATA%\Farview`; under Remote unlock also `C:\ProgramData\Farview` |
| Service | `Farview` ("Farview Remote Unlock Service"), only with Remote unlock on |
| Event log source | `Farview` |
| Firewall rules | `Farview (UDP)`, `Farview (TCP)`, and `Farview (LAN ...)` in LAN mode |

The `farview` command has `start`, `stop`, `status`, `url`, `direct`, `display`
and `wake`; `farview --help` lists the options. Setup accepts `/VERYSILENT`,
`/SILENT`, `/S`, `/quiet` and `/q`.

## Two processes

`Farview.exe` captures, encodes, injects input, moves files and holds the
settings. What arrives from the network (HTTP, STUN/ICE, DTLS, SRTP/RTCP, SCTP,
SDP) is parsed by `FarviewNet.exe`, which it starts with a restricted,
low-integrity token and talks to only over pipes it hands to that process. Under Remote unlock
the first runs as `SYSTEM` and the second as `LOCAL SERVICE` in session 0. If the
second cannot be started that way, nothing is served: there is no in-process
fallback. Both files must be installed together.

## Video, audio and displays

The code uses Media Foundation for H.264 and hardware HEVC, Desktop Duplication
(with Windows Graphics Capture as an optional fallback, Windows 10 1903+) and
WASAPI loopback audio encoded by the in-tree TailOpus. What is available depends
on the GPU driver and installed media components; Windows N editions need the
Media Feature Pack. A virtual display needs the third-party
[Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver):
on request, Farview downloads a fixed release from GitHub and checks its SHA-256.
The driver is shared by any program that uses it.

## Build

### Cross-build on Linux

```sh
LLVM_MINGW_ROOT=/path/to/llvm-mingw scripts/cross-build-windows.sh --version 2.5.0
```

This builds the programs, `farview.com`, the web files, the portable zip and
`setup.exe` into `dist/`. It needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
(UCRT build), CMake 3.24+, Ninja, Python 3 with pip, curl and bzip2. The first
run downloads the pinned Mbed TLS source and zopfli. The llvm-mingw settings are
in `cmake/`; declarations missing from mingw-w64 headers are in `host/SdkGaps.h`.

### On Windows (not run for this fork)

PowerShell, CMake 3.24+, Visual Studio 2022 C++ Build Tools, a Windows 10/11 SDK
and Python 3:

```powershell
.\windows\build.ps1 -Architecture x64 -Version 2.5.0    # programs only
.\windows\release.ps1 -Version 2.5.0                    # also setup.exe and .zip in dist\
```

## Tests

On Windows:

```powershell
.\windows\build.ps1 -Architecture x64 -UnitTests
ctest --test-dir "$env:LOCALAPPDATA\FarviewBuild\build-x64" -C Release --output-on-failure
```

`-HttpTests` also builds `farview-http-test.exe` for
[the HTTP contract suite](../tests/windows/README.md), and
`tests/gui/windows_ui_smoke.ps1` is a panel smoke test for an interactive session.

The cross-build's `--tests` option builds the same test programs on Linux. Under
Wine, most pass; `test_session_bitrate`, `test_direct_network`,
`test_privileged_boundaries`, `test_input` and `test_software_pipeline` fail
there because Wine lacks what they exercise, and `test_peer_discovery` needs
Windows tools to run. They failed the same way before the rename, so none of
these has been confirmed on any system.

## Performance

`diag\Compare-Farview.ps1` compares this host with TailRemote on one PC (CPU,
memory, GPU engine use, a millisecond clock for glass-to-glass latency) and
prints the per-stage video timings that `net.log` gets when a session ends. It is
not part of the installer, and has not been run.

The second process costs something that a single process does not.
`tests/transfer_bench.py` measures it for file transfers and small requests, and
`tests/ipc_bench/` the pipes alone on Linux; `test_body_flow` and
`fuzz_frame_reader.cpp` cover the code that moves the data.
