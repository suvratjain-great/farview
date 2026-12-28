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
LLVM_MINGW_ROOT=/path/to/llvm-mingw scripts/cross-build-windows.sh --version 2.5.1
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
.\windows\build.ps1 -Architecture x64 -Version 2.5.1    # programs only
.\windows\release.ps1 -Version 2.5.1                    # also setup.exe and .zip in dist\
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

`diag\Compare-Farview.ps1` compares this host with TailRemote, and its own
encoder switches with each other, and prints one table. Copy the `diag` folder to
both machines (it is not part of the installer):

```powershell
.\Compare-Farview.ps1 Host                           # on the PC being measured
.\Compare-Farview.ps1 View -Url https://pc.example   # on a second device
.\Compare-Farview.ps1 Apply -Variant vbv500          # on the PC, to keep a winner
```

The table's main figure is the time from a click in the viewer to the changed
picture on the viewer's screen. It also has frames, freezes, receiver buffering,
and the host's CPU, memory and GPU engine use. A run takes about fifteen minutes.
Close other programs on both machines first.

A row names a winner only where its lead, round by round, is large against how
much it varies; small gains can go unfound, and `-Rounds 6` finds more of them.
One row can still name a winner by chance, so run twice before relying on it.
The suggestion line uses a stricter test.

`tests/compare/run.sh` checks the script off Windows. It has not been run on
Windows or in Windows PowerShell 5.1.

The switches are `REG_DWORD` values under `SOFTWARE\Farview\Tuning`, in `HKLM`,
or in `HKCU` for a host that does not run as a service. All are unset by default,
which gives the encoder the values TailRemote 2.5.0 gives it.

| Value | Range | Unset |
| --- | --- | --- |
| `VbvMilliseconds` | 50 to 4000 | `bitrate / 2` bytes, which Microsoft documents as 4 s for H.264 |
| `H264KeyframeSeconds` | 1 to 240 | 4 |
| `QualityVsSpeed` | 0 (fastest) to 100 | 50 |

`net.log` gets each session's per-stage video timings and, for each new encoder,
which switches it took. The second process costs something that a single process
does not: `tests/transfer_bench.py` measures that for file transfers and small
requests, and `tests/ipc_bench/` for the pipes alone on Linux.
