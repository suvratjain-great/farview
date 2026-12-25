# Windows checklist

Farview's Windows host has never run on real Windows. This is the list to work
through once on a real PC.

The split between `Farview.exe` and `FarviewNet.exe` was cross-built and
exercised under Wine. Wine cannot enforce any of the confinement and cannot
capture, send input or show the secure desktop, so **none of the Windows-only
behaviour below has been run**. Keep another way to reach the PC (or sit at it)
while you do this.

You need: the PC under test (an administrator account), a second device on your
tailnet with a browser, and about half an hour. Commands are for PowerShell.

## 1. Install

1. If TailRemote is installed, quit it and preferably uninstall it: both use the
   same ports.
2. Run `Farview-<version>-windows-x64-setup.exe`. It is not signed, so expect a
   SmartScreen warning.
3. In Tailscale, sign in and make sure HTTPS Certificates are enabled. Open the
   panel, turn **Remote unlock** on and accept the UAC prompt.
4. Check that both programs are there:

   ```powershell
   dir "C:\Program Files\Farview\Farview*.exe"
   ```

- [ ] The panel opens and shows an address and QR code.
- [ ] The tray menu has a *Farview · AGPL-3.0* entry that shows the About notice,
      and the page's *About* link opens it too.

## 2. The host's own report

```powershell
farview status
```

Expected, under `Host:`:

```
Network:  tailnet: pid 1234, account S-1-5-19, integrity 4096, sandbox tier 1
```

| Field | Meaning | Expected |
| :--- | :--- | :--- |
| `account` | who the network process runs as | `S-1-5-19` (LOCAL SERVICE). Never `S-1-5-18` (SYSTEM) |
| `integrity` | its integrity level | `4096` (Low) |
| `sandbox tier` | 1 is the full sandbox | `1`. 2, 3 or 4 works but is weaker: **send the log** |

`NOT RUNNING` or `NOT ENFORCED` is a failure: go to section 8.

## 3. Check the token yourself

Do not rely only on the program's own word. With
[Process Explorer](https://learn.microsoft.com/sysinternals/downloads/process-explorer)
run **as administrator**, find `FarviewNet.exe` (add the columns *User Name*,
*Integrity Level* and *Session*) and open *Properties*:

- [ ] User name `NT AUTHORITY\LOCAL SERVICE`, session `0`.
- [ ] *Security* tab: integrity `Mandatory Label\Low Mandatory Level`.
- [ ] No `BUILTIN\Administrators` group, or only marked *Deny*. No `SYSTEM` group.
- [ ] Privileges: only `SeChangeNotifyPrivilege`.
- [ ] It is in a job (*Job* tab), alone, with *Kill on job close*.
- [ ] `Farview.exe --service` and its child `Farview.exe` still run as
      `NT AUTHORITY\SYSTEM`; `FarviewNet.exe` is a child of the second one.

Process mitigations:

```powershell
$n = Get-Process FarviewNet
Get-ProcessMitigation -Id $n.Id
```

- [ ] `Win32k system calls disabled` (`DisableWin32kSystemCalls`) is ON and
      dynamic code is blocked (tier 1 only).
- [ ] Child process creation is blocked.

It must be the program that listens:

```powershell
Get-NetTCPConnection -State Listen -OwningProcess (Get-Process FarviewNet).Id
Get-NetTCPConnection -State Listen -OwningProcess (Get-Process Farview).Id -ErrorAction SilentlyContinue
Get-NetFirewallApplicationFilter | Where-Object Program -like '*Farview*' | Select-Object Program
```

- [ ] The first shows `127.0.0.1:17581`. The second shows nothing.
- [ ] The firewall rules name `FarviewNet.exe`.

## 4. Everything still works (from the other device)

- [ ] The page at `https://<this-pc>.ts.net:7443` loads with its icon and styling.
- [ ] Picture and sound. Motion is as smooth and latency feels as it did before.
- [ ] Mouse, keyboard, touch and text input; switching displays; changing frame
      rate and bitrate; H.265 and HDR if you use them.
- [ ] Clipboard text in both directions.
- [ ] Upload a file over 1 GB and download one; drag and drop; paste files.
      Note the speed compared with before.
- [ ] A second viewer at the same time.
- [ ] Virtual display, if you use it. Wake-on-LAN from another device.
- [ ] Close the viewer's tab and reconnect several times.

Remote unlock, the part that matters most:

- [ ] Lock the PC (Win+L). The lock screen is visible and you can sign in.
- [ ] Trigger a UAC prompt. You can see it and answer it.
- [ ] *Send Ctrl+Alt+Del* from the viewer works.
- [ ] Sign out, then sign in again from the viewer.
- [ ] Run `tailscale set --unattended`, reboot, connect before anyone signs in,
      and sign in from the viewer.

## 5. LAN mode

With Remote unlock on.

1. In the panel, turn LAN / VPN mode on.
   - [ ] A UAC prompt appears. Declining it leaves LAN mode off.
   - [ ] Accepting it turns LAN mode on.
2. From another device on the LAN, open the address shown.
   - [ ] The link signs you in; picture, input and files work.
   - [ ] `farview status` shows a second line, `Network:  lan: ...`.
3. Turn LAN mode off, then on again.
   - [ ] The UAC prompt appears again, and the `lan` line was gone in between.

`farview direct` from a terminal behaves the same way.

## 6. What this PC's own user may no longer do

These are deliberate. A program running as you must not be able to reach the
SYSTEM host's screen or keyboard.

- [ ] On the PC itself, open its own `https://<this-pc>.ts.net:7443`. Status is
      shown; connecting is refused ("Open Farview from another tailnet
      device").
- [ ] With the local key, management works and control is refused:

  ```powershell
  $key = Get-Content "$env:LOCALAPPDATA\Farview\local.key"
  curl.exe -i -H "X-Farview-Local: $key" http://127.0.0.1:17581/api/status
  curl.exe -i -H "X-Farview-Local: $key" http://127.0.0.1:17581/api/clipboard
  ```

  The first answers `200`, the second `403`.
- [ ] The panel, tray menu and `farview` commands all still work.

## 7. Failure behaviour

In an administrator PowerShell, with a viewer connected:

```powershell
Stop-Process -Name FarviewNet -Force
farview status
```

- [ ] The viewer disconnects and can reconnect within a few seconds.
- [ ] Status shows a new pid and `restarts 1`.

Fail closed (put the file back afterwards):

```powershell
Stop-Service Farview
Rename-Item "C:\Program Files\Farview\FarviewNet.exe" FarviewNet.off
Start-Service Farview
Start-Sleep 10
Get-NetTCPConnection -State Listen -LocalPort 17581 -ErrorAction SilentlyContinue
Stop-Service Farview
Rename-Item "C:\Program Files\Farview\FarviewNet.off" FarviewNet.exe
Start-Service Farview
```

- [ ] Nothing listens on 17581 while the program is missing, and `net.log` says
      why.

## 8. If something fails, send this

1. The output of `farview status`.
2. `net.log` and `net.log.1`:
   - with Remote unlock on: `C:\Program Files\Farview\`
   - otherwise: `%LOCALAPPDATA%\Farview\`
3. Event Viewer, *Windows Logs > Application*, source **Farview** (Windows may
   add "the description for Event ID 1 cannot be found"; the text after it is
   what counts):

   ```powershell
   Get-WinEvent -FilterHashtable @{LogName='Application'; ProviderName='Farview'} -MaxEvents 50 |
     Format-List TimeCreated, Message
   ```

4. The Windows version (`winver`), and the name of any third-party antivirus.
5. Which box above failed and what you saw.

What the common lines mean:

| `net.log` says | Meaning |
| :--- | :--- |
| `network process started: ... sandbox tier 1` | Good. |
| `sandbox tier N: LogonUser(LocalService) failed` or `CreateRestrictedToken failed` | The token could not be built. |
| `sandbox tier N: CreateProcessAsUser failed, error 5` | The account cannot read or run `FarviewNet.exe` where it is installed. |
| `exited at startup with 0xC0000142` / `0xC0000022` | A DLL could not initialise, or access was denied, under that tier. |
| `exited at startup with 0xE000nnnn` | The child could not read its pipe table (Windows error `nnnn`). |
| `network process: cannot ... socket` / `cannot create a media transport` | The tier blocks networking; the next one is tried. |
| `refusing to run the network process: ...` | The host's own check of the token failed. It did not run it. |
| `could not be started; nothing is served over the network from it` | Every tier failed. There is no unsandboxed fallback. |
| `stopped: it stopped responding` / `broke the protocol` | It was killed and restarted. Report it if it repeats. |

The log holds process ids, account SIDs and error codes. It holds no passcodes or
keys.

Without Remote unlock (LOCAL SERVICE is not available to a normal user), repeat
sections 2 and 3 once: the network process runs under your own account with
integrity `4096` and the same restrictions, in your session.
