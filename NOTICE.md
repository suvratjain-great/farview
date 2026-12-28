# Notice

**Farview is a modified version of [TailRemote](https://github.com/LewisOrton/tailremote)
by Lewis Orton.** It is not the original, and its author does not support or
endorse it. Please do not report Farview problems to the TailRemote project.

- Based on: TailRemote 2.5.0
- Modified: December 2026
- Licence: GNU Affero General Public License v3.0 ([LICENSE](LICENSE)), the same
  as TailRemote. It comes with no warranty.
- TailRemote is copyright Lewis Orton. Existing copyright and licence notices are
  kept. Third-party notices are in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).

## What was changed (December 2026)

**Name.** The product, its programs, service, folders, registry keys, firewall
rules, packages, settings and environment variables are renamed to Farview, with
a new icon, so that it does not share files or a service with an installed
TailRemote.

**Removed.** The macOS self-updater; the Windows self-updater; every built-in request to
TailRemote's servers (updates, language packs, driver mirror); TailRemote's
release automation, website links, app links, benchmarks and artwork.

**Windows.** All network input is parsed in a separate, unprivileged, sandboxed
process. Turning on LAN mode under Remote unlock needs an administrator. The
PC's own user can no longer reach the served screen or keyboard through the
host. Narrower firewall rules, connection limits, protection of settings and
named objects against other local users. Cross-build from Linux with llvm-mingw.

**Linux.** Stronger checks on local and LAN requests, a long random LAN access
token in place of a short passcode, updates only from a feed you configure, and
opt-in login after a reboot that locks the session at once.

**macOS.** The same Direct Network rules as the other hosts, limits on what the
local key and the Mac's own addresses may do, connection limits, and the files
the current viewer needs. Built and tested automatically; not yet tried on a real Mac.

**Viewer.** A key combination and hints for leaving full-screen keyboard capture, one-click shortcuts for the viewing
machine, a warning on unencrypted connections, language packs served by the host,
and an About line with this notice.

The full history of changes is in the Git log.
