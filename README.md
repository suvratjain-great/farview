<img src="web/icon.svg" width="72" height="72" alt="">

# Farview

Control your computer from another one, in a web browser. For Windows, Mac and Linux.

**Farview is [TailRemote](https://github.com/LewisOrton/tailremote), made faster and safer.**
Your key presses show up on screen sooner, the picture comes back almost at once
after a restart, and your computer is better protected.

## Farview vs TailRemote

| | TailRemote | Farview |
| :--- | :---: | :---: |
| Key press to screen, same network | 53 ms | **20 ms** |
| Key press to screen, over the internet | 115 ms | **75 ms** |
| Picture back after the app restarts | 4.5 s | **0.3 s** |
| Frame rate, CPU and data use | About the same | About the same |
| Local-network passcode | 6 characters | **26 characters** |
| Network code on Windows | Full system rights | **Locked down** |
| Contacts the author's servers | Yes | **No** |
| Linux: get in after a reboot | No | **Yes** |
| Desktop icon for one computer | No | **Yes** |

<sub>Speed was measured with the Linux version on a simulated network ([how](scripts/bench/README.md)).
Windows and Mac speed have not been measured.</sub>

## Install

Do this on the computer you want to control. The one you sit at only needs a browser.

**First:** install [Tailscale](https://tailscale.com/download) on both, sign in, and turn on
[MagicDNS and HTTPS Certificates](https://login.tailscale.com/admin/dns).

Then get your file from **[Downloads](../../releases/latest)**:

### Windows

1. Run `Farview-2.5.2-windows-x64-setup.exe`, then click **More info** and **Run anyway**.
2. Right-click the Tailscale icon by the clock: **Preferences**, **Run unattended**.
3. Open Farview.

If Windows Defender flags it, don't override it. [Report it here](../../issues) instead.

### Mac (Apple Silicon, macOS 13 or later)

1. Unzip `Farview-macos-arm64.zip` and drag **Farview** to Applications.
2. Open it. In **System Settings > Privacy & Security**, click **Open Anyway**.
3. There too, allow **Screen Recording** and **Accessibility**, then reopen Farview.

### Linux (Ubuntu 22.04 or newer, Xorg or Wayland)

Ubuntu 22.04 has its own file, with `ubuntu22.04` in the name.

```sh
sudo apt install ./farview_2.5.2_amd64.deb              # Ubuntu 24.04 or newer
sudo apt install ./farview_2.5.2_ubuntu22.04_amd64.deb  # Ubuntu 22.04
sudo tailscale set --operator="$USER"
systemctl --user enable --now farview-host.service
farview status
```

Sway or Hyprland need [one more line](docs/GUIDE.md#start-it).

## Connect

Farview shows an address like `https://my-pc.my-tailnet.ts.net:7443`.
Open it in a browser on your other computer (Chrome or Edge work best).

To leave full screen, hold **Esc**.

**Keep your Tailscale network private:** anyone on it who can open that address can
control the computer, with no extra password.

## More

[Full guide](docs/GUIDE.md) (features, after a reboot, building, testing) ·
[Security](SECURITY.md)

Built on TailRemote by Lewis Orton ([what changed](NOTICE.md)). Not affiliated with TailRemote or
Tailscale. [AGPL-3.0](LICENSE), no warranty.
