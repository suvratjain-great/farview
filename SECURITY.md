# Security

Farview gives whoever connects full control of the computer: screen, keyboard,
mouse, clipboard, files and, if you turn it on, the lock screen. Read this before
installing it.

Farview is a modified version of [TailRemote](https://github.com/LewisOrton/tailremote)
by Lewis Orton. It has not had an independent security audit, the Windows host has
never been used on a real Windows desktop, the Linux host has never run on a real Wayland
desktop, and the macOS host has never been used on a real Mac. In particular,
the Windows sandboxing below has only run in automated tests, not as the installed
service;
[docs/WINDOWS-CHECKLIST.md](docs/WINDOWS-CHECKLIST.md) says how.

## Reporting a problem

This is a personal fork with no support team and no security address of its own.
Report problems on the
[Issues page](https://github.com/suvratjain-great/farview/issues). Issues are
public, so for a security hole, open one that only asks for a private way to send
the details. Please do not send Farview problems to the TailRemote project
unless you have reproduced them in unmodified TailRemote.

Do not post crash dumps or memory dumps publicly: they can hold clipboard
contents, paths and session credentials.

## Who can control a host

### Tailscale mode (default)

- The host listens on this computer only; `tailscale serve` publishes it on your
  tailnet at HTTPS port 7443. Video, audio and input travel by WebRTC (DTLS/SRTP).
- **Access control is Tailscale's.** Any device your tailnet lets reach the host
  can control it. Farview adds no password and no approval prompt. If others are
  on your tailnet, or you share the machine with them, restrict it with Tailscale
  access rules.
- Public Tailscale Funnel requests are refused. The host believes the caller's
  address only when the local connection really comes from `tailscaled`.
- A browser on the host itself, opening its own tailnet address, can see status
  but cannot start a session.

### LAN / VPN mode (off until you turn it on)

- **Plain HTTP, not encrypted.** Someone who can watch or alter the network can
  take the access token or session cookie, or tamper with the connection setup
  and read the session. Use it only on a network you trust, or inside a VPN.
  Never forward its port from the internet.
- Access needs a random 130-bit token, carried in the link and QR code. Anyone
  who has the link has control: treat it like a password, and rotate it with
  `farview direct rotate-token` if it leaks.
- Only private, link-local and carrier-grade NAT source addresses are accepted.
  Wrong tokens are rate limited, per address and overall.
- On Linux, unlocking over plain HTTP is refused. Setting
  `FARVIEW_ALLOW_PLAINTEXT_UNLOCK=1` overrides this and sends your password in the
  clear.

## The privileged parts

### Windows

- **Remote unlock** installs a service that runs the host as `SYSTEM` so it can
  show the lock and UAC screens. It needs the standard installer's admin-only
  folder. Turn it off if you do not need it.
- **Network parsing is separated.** HTTP and WebRTC data from the network are
  parsed by `FarviewNet.exe`, which runs under a restricted, low-integrity token
  (`LOCAL SERVICE` under Remote unlock) with no unsandboxed fallback. The main
  host treats what it sends as untrusted. It still parses the JSON bodies of
  authenticated requests, replies from other hosts and the Tailscale command's
  output. A compromised network process could still do what a signed-in viewer
  can, because it relays their input and sees their picture, clipboard and
  session credentials.
- **Other programs on the same PC.** The local management key, and connections
  from the computer's own addresses, can manage and query the host but cannot
  reach its screen, input, clipboard or files. Turning LAN mode on while Remote
  unlock is on needs an administrator. The next point is the exception.
- **Known gap: a program that can reconfigure Tailscale.** If software on this PC
  can add its own `tailscale serve --tcp` forward to port 17581, it can pose as
  another of your devices and control the desktop, including lock and UAC screens
  under Remote unlock. This comes from reading the code; it has not been
  reproduced or closed. `tailscale serve status` should show only HTTPS 7443.
- The installer adds firewall rules for `FarviewNet.exe`.

### macOS

This compiles and its automated tests pass; it has not been tried on a real Mac.

- The host runs as your user. macOS grants Screen Recording and Accessibility to
  the app, not to every program you run.
- The local management key, and connections from the Mac's own addresses, can
  manage and query the host but cannot reach its screen, input, clipboard or
  files. The key can still turn LAN mode on and read the access link, which gives
  control from another device. No administrator approval is asked for.
- **Ad-hoc and development builds do not use the hardened runtime**, so another
  program running as you may be able to load code into Farview and use its
  permissions. `build.sh` turns it on for a Developer ID certificate.
- **Remote Unlock** (opt-in) installs a root background service that types for a
  signed Farview process, including at the login window. It is as TailRemote
  wrote it; turn it off if you do not need it.
- There is no unlock form, and no separate sandboxed process for network data:
  the program that holds the permissions also parses it.
- The Tailscale forwarding gap described under Windows applies here too: whatever
  can add a `tailscale serve --tcp` forward to port 17581 can pose as another of
  your devices.

### Linux

- The host runs as your user, not as root. A program already running as you can
  reach your session with or without Farview.
- Remote unlock checks your password with PAM, throttles wrong attempts, and then
  asks logind to unlock your session.
- **Boot login** (`farview-boot-login`, run with `sudo`) logs you in automatically
  and locks at once. There is a short window in which the session exists before
  it is locked. The other tradeoffs are in
  [linux/README.md](linux/README.md#logging-in-after-a-reboot).
- Farview does not change the Linux firewall.

## Intended behaviour, not vulnerabilities

- Someone allowed to connect can do anything you could do at the computer.
- Files sent from the viewer are not marked as downloaded from the internet.

## What Farview contacts

It has no telemetry, no account and no built-in update server. It talks to your
viewers, to other hosts on your tailnet or LAN (discovery and Wake-on-LAN), and
to the local Tailscale program. It contacts the internet only when:

- you ask it to install the Windows Virtual Display Driver, which it downloads
  from that project's GitHub release and checks against a fixed SHA-256;
- on Linux, you set `FARVIEW_UPDATE_URL` to an update feed you run.

Tailscale itself has its own network behaviour and privacy policy.

## Releases

There are no official downloads. Builds are not code-signed: run only files you
built yourself or got from someone you trust. Only the current source is fixed;
older builds are not patched.
