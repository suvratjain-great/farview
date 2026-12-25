#!/usr/bin/env bash
# Run on the machine you sit at. Adds an app-menu and desktop entry that opens the OTHER
# machine's Farview viewer in an app window. No root needed.
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: install.sh --url URL [options]
       install.sh --remove NAME

  --url URL          The other machine's Farview address (the link behind its QR code)
  --name NAME        Label for the entry (default: first part of the host name)
  --wake PEER|MAC    Wake it first: a Tailscale machine name or a MAC address
  --broadcast IP     Broadcast address for the wake packet
  --browser CMD      Chrome, Chromium, Edge or Brave command to use
  --shared-profile   Use your normal browser profile instead of a separate one
  --windowed         Do not switch to full screen on the first click
  --no-desktop-icon  App menu entry only
EOF
}

fail() {
  printf 'install.sh: %s\n' "$*" >&2
  exit 1
}

url='' name='' wake='' broadcast='' browser='' remove=''
shared=0 fullscreen=1 desktop_icon=1
while (($#)); do
  case $1 in
    --url | --name | --wake | --broadcast | --browser | --remove)
      (($# >= 2)) || fail "$1 needs a value"
      declare "${1#--}=$2"
      shift 2
      ;;
    --shared-profile) shared=1 && shift ;;
    --windowed) fullscreen=0 && shift ;;
    --no-desktop-icon) desktop_icon=0 && shift ;;
    -h | --help) usage && exit 0 ;;
    *) fail "unknown option: $1" ;;
  esac
done

data_home=${XDG_DATA_HOME:-$HOME/.local/share}
config_dir="${XDG_CONFIG_HOME:-$HOME/.config}/farview"
app_dir="$data_home/farview"
menu_dir="$data_home/applications"
desktop_dir=$(command -v xdg-user-dir >/dev/null 2>&1 && xdg-user-dir DESKTOP || true)
[[ -n $desktop_dir ]] || desktop_dir="$HOME/Desktop"

slugify() {
  printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | tr -cs 'a-z0-9' '-' | sed 's/^-*//; s/-*$//'
}

if [[ -n $remove ]]; then
  slug=$(slugify "$remove")
  [[ -n $slug ]] || fail 'nothing to remove'
  rm -f -- "$config_dir/$slug.conf" "$menu_dir/farview-$slug.desktop" "$desktop_dir/farview-$slug.desktop"
  printf "Removed '%s'. Its browser profile, if any, is left in %s/profile-%s.\n" "$slug" "$app_dir" "$slug"
  exit 0
fi

if [[ -z $url && -t 0 ]]; then
  read -r -p "Other machine's Farview URL: " url
fi
[[ -n $url ]] || { usage >&2 && exit 2; }

# The QR code spells the scheme in capitals and uses /T/<token>; its redirect would drop the
# full-screen flag, so store the equivalent ?token= form.
if [[ $url =~ ^([A-Za-z]+)(://.*)$ ]]; then
  url="$(printf '%s' "${BASH_REMATCH[1]}" | tr '[:upper:]' '[:lower:]')${BASH_REMATCH[2]}"
fi
if [[ $url =~ ^(https?://[^/?]+)/[Tt]/([A-Za-z0-9]+)$ ]]; then
  url="${BASH_REMATCH[1]}/?token=${BASH_REMATCH[2]}"
fi
url_re='^https?://(\[[0-9a-fA-F:.]+\]|[A-Za-z0-9.-]+)(:[0-9]{1,5})?(/[A-Za-z0-9._~/-]*)?(\?[A-Za-z0-9._~=&%-]*)?$'
[[ $url =~ $url_re ]] || fail 'that does not look like a Farview http(s) URL'
host=${BASH_REMATCH[1]}

if [[ -z $name ]]; then
  if [[ $host =~ ^[0-9.]+$ || $host == \[* ]]; then name=$host; else name=${host%%.*}; fi
fi
name=$(printf '%s' "$name" | tr -cd 'A-Za-z0-9 _.-')
slug=$(slugify "$name")
[[ -n $slug ]] || fail 'give the connection a --name with letters or digits'

# A MagicDNS name doubles as the Wake-on-LAN machine name.
if [[ -z $wake && $host == *.ts.net ]]; then wake=${host%%.*}; fi
[[ $wake =~ ^[A-Za-z0-9._:-]*$ ]] || fail '--wake must be a machine name or MAC address'
[[ $broadcast =~ ^[0-9.]*$ ]] || fail '--broadcast must be an IPv4 address'

flatpak=''
if [[ -z $browser ]]; then
  for candidate in google-chrome google-chrome-stable chromium chromium-browser \
    microsoft-edge microsoft-edge-stable brave-browser; do
    if command -v "$candidate" >/dev/null 2>&1; then
      browser=$candidate
      break
    fi
  done
  if [[ -z $browser ]] && command -v flatpak >/dev/null 2>&1; then
    for candidate in com.google.Chrome org.chromium.Chromium com.microsoft.Edge com.brave.Browser; do
      if flatpak info "$candidate" >/dev/null 2>&1; then
        flatpak=$candidate
        browser=flatpak
        break
      fi
    done
  fi
  [[ -n $browser ]] || fail 'install Chrome, Chromium or Edge first (Firefox cannot open app windows or capture the keyboard)'
fi
browser_path=$(command -v "$browser") || fail "browser not found: $browser"
[[ $browser == flatpak ]] || browser=$browser_path

# A separate profile keeps extensions from swallowing shortcuts and makes sure the launch
# flags apply even while your everyday browser is running.
profile=''
if ((!shared)); then
  if [[ -n $flatpak ]]; then
    profile="$HOME/.var/app/$flatpak/data/farview-$slug"
  elif [[ $browser_path == /snap/* ]] || { [[ $browser_path == */chromium-browser ]] && grep -qs '/snap/bin/chromium' "$browser_path"; }; then
    # Snap confinement cannot write to hidden folders in $HOME.
    profile="$HOME/snap/chromium/common/farview-$slug"
  else
    profile="$app_dir/profile-$slug"
  fi
fi

source_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
mkdir -p -- "$app_dir" "$menu_dir"
install -m 755 -- "$source_dir/farview-open.sh" "$app_dir/farview-open.sh"
icon=preferences-desktop-remote-desktop
if [[ -r $source_dir/../../web/icon.svg ]]; then
  install -m 644 -- "$source_dir/../../web/icon.svg" "$app_dir/icon.svg"
  icon="$app_dir/icon.svg"
fi

# The URL may carry the access token, so the file is private to this user.
(
  umask 077
  mkdir -p -- "$config_dir"
  rm -f -- "$config_dir/$slug.conf"
  printf '%s\n' "url=$url" "name=$name" "wake=$wake" "broadcast=$broadcast" \
    "browser=$browser" "flatpak=$flatpak" "profile=$profile" "fullscreen=$fullscreen" \
    >"$config_dir/$slug.conf"
)

entry="$menu_dir/farview-$slug.desktop"
cat >"$entry" <<EOF
[Desktop Entry]
Type=Application
Name=$name (Farview)
Comment=Remote desktop to $name
Exec="$app_dir/farview-open.sh" $slug
Icon=$icon
Terminal=false
Categories=Network;RemoteAccess;
StartupWMClass=farview-$slug
EOF
chmod 644 "$entry"
if ((desktop_icon)) && [[ -d $desktop_dir ]]; then
  cp -f -- "$entry" "$desktop_dir/farview-$slug.desktop"
  chmod 755 "$desktop_dir/farview-$slug.desktop"
  # GNOME asks for confirmation unless the launcher is marked trusted.
  command -v gio >/dev/null 2>&1 &&
    gio set "$desktop_dir/farview-$slug.desktop" metadata::trusted true >/dev/null 2>&1 || true
fi

printf "Added '%s (Farview)' to the app menu%s.\n" "$name" "$( ((desktop_icon)) && [[ -d $desktop_dir ]] && printf ' and desktop')"
[[ -z $wake ]] || printf 'If it is asleep, it is woken first (%s).\n' "$wake"
