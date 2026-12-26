#!/bin/sh
# Everything about diag/Compare-Farview.ps1 that can be checked off Windows:
# that PowerShell parses it, its table arithmetic, a dry run of the host's
# schedule, that the C# target window and probe.js agree (and the window itself,
# under Mono and Xvfb), and the viewer mode against a stand-in host.
#
#   run.sh <path to pwsh>
#
# Needs python3, mono-mcs with System.Windows.Forms, xvfb, xdotool, ImageMagick
# and google-chrome. It cannot check the registry, service or host start/stop
# calls, or Windows PowerShell 5.1.
set -eu
pwsh=$1
here=$(cd "$(dirname "$0")" && pwd)
diag=$here/../../diag
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export POWERSHELL_TELEMETRY_OPTOUT=1 DOTNET_CLI_TELEMETRY_OPTOUT=1

echo "== parse"
"$pwsh" -NoProfile -File "$here/parse.ps1" "$diag"/*.ps1 "$here"/*.ps1 "$here"/../../*.ps1
echo "== logic"
"$pwsh" -NoProfile -File "$here/logic.ps1" >"$out/logic.log" || { cat "$out/logic.log"; exit 1; }
grep -E "identical|faster|passed" "$out/logic.log"
echo "== dry run"
"$pwsh" -NoProfile -File "$diag/Compare-Farview.ps1" Host -DryRun >"$out/dry.log"
test "$(grep -c '^Round' "$out/dry.log")" -eq 24
grep -q 'would set HKCU.*VbvMilliseconds=500' "$out/dry.log"
echo "dry run passed"

mcs="mcs -langversion:5 -warnaserror -r:System.Windows.Forms.dll -r:System.Drawing.dll"
echo "== target picture"
$mcs -out:"$out/render.exe" "$here/render.cs" "$diag/CompareCode.cs" "$diag/CompareTarget.cs"
mono "$out/render.exe" "$out"
python3 -B "$here/codec.py" "$out"
echo "== target window"
$mcs -out:"$out/window.exe" "$here/window.cs" "$diag/CompareCode.cs" "$diag/CompareTarget.cs"
xvfb-run -a -s "-screen 0 1280x720x24" python3 -B "$here/window.py" "$out/window.exe" "$out"
echo "== viewer"
python3 -B "$here/view.py" "$pwsh"
