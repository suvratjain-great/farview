# One-click connect

Part of Farview, a modified version of TailRemote by Lewis Orton
([NOTICE.md](../NOTICE.md)). Run these on the machine you **sit at**; they create a shortcut that opens the **other**
machine in its own app window. The address is the link behind the other machine's QR code.

```sh
# Linux (Chrome, Chromium, Edge or Brave)
client/linux/install.sh --url https://pc.example.ts.net:7443
client/linux/install.sh --remove pc
```

```powershell
# Windows (Edge or Chrome). Unblock-File the two scripts first if they came from a download.
powershell -ExecutionPolicy RemoteSigned -File client\windows\Install-Farview.ps1 -Url https://pc.example.ts.net:7443
powershell -ExecutionPolicy RemoteSigned -File client\windows\Install-Farview.ps1 -Remove pc
```

Options (both): a name, the wake target, broadcast address, browser, shared browser profile,
windowed (no full screen on first click) and no desktop icon. See `install.sh --help` or the
header of `Install-Farview.ps1`.

**Wake-on-LAN.** If the machine does not answer, the shortcut runs `farview wake` on the
machine you sit at (it needs Farview installed there and to have seen the other machine
online once). With a MAC address as the wake target and no Farview, it sends the magic
packet itself, which only works on the same network. Tailscale names are used as the wake
target by default; for a `http://IP:port` address pass one explicitly.

**Stored data.** The address, including the access token of a LAN link, is saved in your user
profile (`~/.config/farview`, mode 600, or `%LOCALAPPDATA%\Farview\Viewer`). The shortcut itself does
not contain it.

## Keyboard capture

In full screen, Alt+Tab, the Windows/Super key, Ctrl+W, Ctrl+T, Esc and the rest go to the
remote machine. **Hold Esc** or press **Ctrl+Alt+Shift+Q** to come back.

- Needs a Chromium browser and HTTPS (the Tailscale address). Plain `http://` LAN links
  still work, but system shortcuts stay local.
- Ctrl+Alt+Del and Win+L always stay with a Windows viewer. Ctrl+Alt+End sends
  Ctrl+Alt+Del to a Windows host.
