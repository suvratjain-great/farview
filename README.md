<img src="web/icon.svg" width="72" height="72" alt="">

# Farview

Control your own computer from another one, in a web browser. Works with Windows,
Mac and Linux, over [Tailscale](https://tailscale.com).

**This is new and has not been used on a real desktop yet.** Set it up while you
can still reach the computer in person.

## Install

Do this on the computer you want to control. The one you sit at only needs a browser.

**First:** install [Tailscale](https://tailscale.com/download) on both, sign in, and turn on
[MagicDNS and HTTPS Certificates](https://login.tailscale.com/admin/dns).

Then get your file from **[Downloads](../../releases/latest)**:

### Windows

1. Run `Farview-2.5.0-windows-x64-setup.exe`, then click **More info** and **Run anyway**.
2. Right-click the Tailscale icon by the clock: **Preferences**, **Run unattended**.
3. Open Farview.

If Defender blocks it, do not override it. Tell whoever sent you here.

### Mac (Apple Silicon, macOS 13 or later)

1. Unzip `Farview-macos-arm64.zip` and drag **Farview** to Applications.
2. Open it. In **System Settings > Privacy & Security**, click **Open Anyway**.
3. There too, allow **Screen Recording** and **Accessibility**, then reopen Farview.

### Linux (Ubuntu 24.04+ or Debian, Wayland)

```sh
sudo apt install ./farview_2.5.0_amd64.deb
sudo tailscale set --operator="$USER"
systemctl --user enable --now farview-host.service
farview status
```

Sway or Hyprland need [one more line](docs/GUIDE.md#start-it).

## Connect

Farview shows an address like `https://my-pc.my-tailnet.ts.net:7443`.
Open it in a browser on your other computer (Chrome or Edge work best).

To leave full screen, hold **Esc**.

**Anyone your Tailscale network lets reach that address can control the computer.**
Farview asks for no password there.

## More

[Full guide](docs/GUIDE.md) (features, after a reboot, building, what is tested) ·
[Security](SECURITY.md)

Farview is a modified version of [TailRemote](https://github.com/LewisOrton/tailremote)
by Lewis Orton ([what changed](NOTICE.md)). Not affiliated with TailRemote or
Tailscale. [AGPL-3.0](LICENSE), no warranty.
