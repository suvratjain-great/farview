#!/usr/bin/env bash
# Opens one remote machine's Farview viewer in an app window, waking the machine first if it
# does not answer. Settings come from install.sh: farview-open.sh <name>
set -u

slug=${1:-}
conf="${XDG_CONFIG_HOME:-$HOME/.config}/farview/$slug.conf"

notify() {
  printf 'farview: %s\n' "$*" >&2
  if command -v notify-send >/dev/null 2>&1; then
    notify-send -a Farview "Farview" "$*" >/dev/null 2>&1 || true
  fi
}

if [[ ! $slug =~ ^[a-z0-9-]+$ || ! -r $conf ]]; then
  notify "No saved connection called '$slug'. Run client/linux/install.sh again."
  exit 1
fi

# The file is read as data, never executed.
url='' name=$slug wake='' broadcast='' browser='' flatpak='' profile='' fullscreen=1
while IFS='=' read -r key value; do
  case $key in
    url) url=$value ;;
    name) name=$value ;;
    wake) wake=$value ;;
    broadcast) broadcast=$value ;;
    browser) browser=$value ;;
    flatpak) flatpak=$value ;;
    profile) profile=$value ;;
    fullscreen) fullscreen=$value ;;
  esac
done <"$conf"

if [[ ! $url =~ ^(https?)://(\[[0-9a-fA-F:.]+\]|[A-Za-z0-9.-]+)(:([0-9]{1,5}))?(/|\?|$) ]]; then
  notify "The saved address for $name is not a valid http(s) URL."
  exit 1
fi
scheme=${BASH_REMATCH[1]}
host=${BASH_REMATCH[2]}
port=${BASH_REMATCH[4]}
[[ -n $port ]] || { [[ $scheme == https ]] && port=443 || port=80; }
# Only the origin is probed, so the access token stays out of the probe.
origin="$scheme://$host:$port"

# Ready means the Farview host answers, not merely that a proxy in front of it does.
host_ready() {
  if command -v curl >/dev/null 2>&1; then
    local code
    code=$(curl --noproxy '*' -s -o /dev/null -w '%{http_code}' --max-time 3 "$origin/" 2>/dev/null) || return 1
    case $code in
      000 | 502 | 503 | 504) return 1 ;;
    esac
    return 0
  fi
  local bare=${host#[}
  bare=${bare%]}
  timeout 3 bash -c 'exec 3<>"/dev/tcp/$1/$2"' _ "$bare" "$port" 2>/dev/null
}

is_mac() { [[ $1 =~ ^([0-9a-fA-F]{2}[:-]){5}[0-9a-fA-F]{2}$ ]]; }

magic_packet() {
  command -v python3 >/dev/null 2>&1 || return 1
  python3 -I - "$1" "${2:-255.255.255.255}" <<'PY'
import socket, sys
mac = bytes.fromhex(sys.argv[1].replace(":", "").replace("-", ""))
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
for _ in range(3):
    s.sendto(b"\xff" * 6 + mac * 16, (sys.argv[2], 9))
PY
}

# Prefer the installed host's own Wake-on-LAN (it can relay through other tailnet machines);
# a plain magic packet is the fallback for a viewer on the same network.
send_wake() {
  [[ -n $wake ]] || return 1
  if command -v tailremote >/dev/null 2>&1; then
    if [[ -n $broadcast ]]; then
      tailremote wake "$wake" --broadcast "$broadcast" >&2 && return 0
    else
      tailremote wake "$wake" >&2 && return 0
    fi
  fi
  is_mac "$wake" && magic_packet "$wake" "$broadcast"
}

if ! host_ready; then
  wait_seconds=${FARVIEW_WAIT:-}
  if [[ -n $wake ]] && send_wake; then
    notify "Waking $name. The window opens when it answers."
    wait_seconds=${wait_seconds:-150}
  else
    notify "$name is not answering yet. Waiting for it."
    wait_seconds=${wait_seconds:-20}
  fi
  started=$SECONDS
  last_wake=$SECONDS
  until host_ready; do
    if ((SECONDS - started >= wait_seconds)); then
      notify "$name did not answer. Opening the window anyway."
      break
    fi
    if ((SECONDS - last_wake >= 30)); then
      send_wake >/dev/null 2>&1 || true
      last_wake=$SECONDS
    fi
    sleep "${FARVIEW_POLL:-2}"
  done
fi

app_url=$url
if [[ $fullscreen == 1 ]]; then
  if [[ $app_url == *\?* ]]; then
    app_url+='&fullscreen=1'
  else
    [[ $app_url =~ ^https?://[^/]+$ ]] && app_url+='/'
    app_url+='?fullscreen=1'
  fi
fi

args=("--app=$app_url" --no-first-run --no-default-browser-check "--class=farview-$slug")
[[ -n $profile ]] && args+=("--user-data-dir=$profile")
# Under Wayland the browser must be a native client, or the compositor keeps the Super key.
[[ -n ${WAYLAND_DISPLAY:-} ]] && args+=(--ozone-platform-hint=auto)

if [[ -n $flatpak ]]; then
  exec flatpak run "$flatpak" "${args[@]}"
fi
if ! command -v "$browser" >/dev/null 2>&1; then
  notify "Browser '$browser' is no longer installed. Run client/linux/install.sh again."
  exit 1
fi
exec "$browser" "${args[@]}"
