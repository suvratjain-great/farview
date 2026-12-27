---
name: farview
description: Build, install, start, inspect and troubleshoot the Farview remote desktop host from its command line.
---

# Farview for agents

Farview is a remote desktop host for Windows (x64), Linux (Wayland) and macOS,
viewed in a browser over Tailscale or a LAN. It is a modified version of TailRemote by Lewis
Orton (AGPL-3.0). Do not fetch TailRemote's releases or instructions for it: they
are a different product. No host has been tested on real Windows or a real
Linux desktop, and the macOS host has never been compiled or run
([macos/README.md](macos/README.md)), so tell the user that before relying on it for access to a machine
they cannot reach in person.

## Rules

- Ask before anything that needs an administrator or `sudo`, changes the firewall,
  network or Tailscale settings, turns on LAN mode, Remote unlock or boot login,
  or removes software. Say what it exposes.
- There are no downloads. Build from this source tree (see [README.md](README.md)).
- Never print or paste access tokens, `?token=` links, tailnet names or IP
  addresses into public places.
- Do not edit `settings.json` by hand.

## Install

Follow [README.md](README.md). Do not run Farview and TailRemote at the same time:
they use the same ports.

## Operate

```sh
farview --help
farview status          # start here when something is wrong
farview start
farview stop
farview direct on|off   # LAN / VPN mode: plain HTTP, not encrypted
farview wake <peer|mac>
```

Linux logs: `journalctl --user -u farview-host.service`. Windows: `net.log` and
the *Application* event log, source `Farview`
([checklist](docs/WINDOWS-CHECKLIST.md)).

## Troubleshooting

- **No address:** check that Tailscale is signed in and HTTPS Certificates are
  enabled. On Linux, `tailscale serve` needs
  `sudo tailscale set --operator=$USER` once.
- **Page loads, no picture:** allow UDP as well as TCP 7443 from the viewer to the
  host (Tailscale access rules, host firewall).
- **"Open Farview from another tailnet device":** expected when connecting from the
  host itself.
- **Slow or relayed:** check `tailscale status` and `tailscale netcheck`.
