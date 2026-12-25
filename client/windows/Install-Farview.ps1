<#
Run on the machine you sit at. Adds a Start Menu and desktop shortcut that opens the OTHER
machine's Farview viewer in an app window. No administrator rights needed. Keep this file ASCII.

  powershell -ExecutionPolicy RemoteSigned -File Install-Farview.ps1 -Url https://pc.example.ts.net:7443
  powershell -ExecutionPolicy RemoteSigned -File Install-Farview.ps1 -Remove pc

  -Url            The other machine's Farview address (the link behind its QR code)
  -Name           Label for the shortcut (default: first part of the host name)
  -Wake           Wake it first: a Tailscale machine name or a MAC address
  -Broadcast      Broadcast address for the wake packet
  -Browser        Full path to msedge.exe, chrome.exe or another Chromium browser
  -SharedProfile  Use your normal browser profile instead of a separate one
  -Windowed       Do not switch to full screen on the first click
  -NoDesktopIcon  Start Menu entry only
#>
param(
    [string]$Url,
    [string]$Name,
    [string]$Wake,
    [string]$Broadcast,
    [string]$Browser,
    [string]$Remove,
    [switch]$SharedProfile,
    [switch]$Windowed,
    [switch]$NoDesktopIcon,
    [string]$ConfigDir = (Join-Path $env:LOCALAPPDATA 'Farview\Viewer'),
    [string]$StartMenuDir = [Environment]::GetFolderPath('Programs'),
    [string]$DesktopDir = [Environment]::GetFolderPath('Desktop')
)

$ErrorActionPreference = 'Stop'

function ConvertTo-Slug([string]$Text) {
    return ($Text.ToLowerInvariant() -replace '[^a-z0-9]+', '-').Trim('-')
}

function Get-ShortcutPaths([string]$Label) {
    $paths = @(Join-Path $StartMenuDir "$Label (Farview).lnk")
    if ($DesktopDir) { $paths += Join-Path $DesktopDir "$Label (Farview).lnk" }
    return $paths
}

if ($Remove) {
    $slug = ConvertTo-Slug $Remove
    if (-not $slug) { throw 'Nothing to remove.' }
    $configPath = Join-Path $ConfigDir "$slug.json"
    $label = $Remove
    if (Test-Path -LiteralPath $configPath) {
        $label = (Get-Content -LiteralPath $configPath -Raw | ConvertFrom-Json).name
        Remove-Item -LiteralPath $configPath
    }
    Get-ShortcutPaths $label | Where-Object { Test-Path -LiteralPath $_ } |
        ForEach-Object { Remove-Item -LiteralPath $_ }
    Write-Host "Removed '$slug'. Its browser profile, if any, is left in $ConfigDir\profile-$slug."
    return
}

if (-not $Url) { $Url = Read-Host "Other machine's Farview URL" }
$Url = $Url.Trim()
# The QR code spells the scheme in capitals and uses /T/<token>; its redirect would drop the
# full-screen flag, so store the equivalent ?token= form.
if ($Url -match '^([A-Za-z]+)(://.*)$') { $Url = $Matches[1].ToLowerInvariant() + $Matches[2] }
if ($Url -match '^(https?://[^/?]+)/[Tt]/([A-Za-z0-9]+)$') { $Url = "$($Matches[1])/?token=$($Matches[2])" }
if ($Url -notmatch '^https?://(\[[0-9a-fA-F:.]+\]|[A-Za-z0-9.-]+)(:[0-9]{1,5})?(/[A-Za-z0-9._~/-]*)?(\?[A-Za-z0-9._~=&%-]*)?$') {
    throw 'That does not look like a Farview http(s) URL.'
}
$hostName = $Matches[1]

if (-not $Name) {
    if ($hostName -match '^([0-9.]+|\[.*\])$') { $Name = $hostName } else { $Name = $hostName.Split('.')[0] }
}
$Name = ($Name -replace '[^A-Za-z0-9 _.-]', '').Trim()
$slug = ConvertTo-Slug $Name
if (-not $slug) { throw 'Give the connection a -Name with letters or digits.' }

# A MagicDNS name doubles as the Wake-on-LAN machine name.
if (-not $Wake -and $hostName.EndsWith('.ts.net')) { $Wake = $hostName.Split('.')[0] }
if ($Wake -and $Wake -notmatch '^[A-Za-z0-9._:-]+$') { throw '-Wake must be a machine name or MAC address.' }
if ($Broadcast -and $Broadcast -notmatch '^[0-9.]+$') { throw '-Broadcast must be an IPv4 address.' }

if (-not $Browser) {
    $roots = @($env:ProgramFiles, ${env:ProgramFiles(x86)}, $env:LOCALAPPDATA) | Where-Object { $_ }
    foreach ($relative in 'Google\Chrome\Application\chrome.exe', 'Microsoft\Edge\Application\msedge.exe') {
        foreach ($root in $roots) {
            $candidate = Join-Path $root $relative
            if (-not $Browser -and (Test-Path -LiteralPath $candidate)) { $Browser = $candidate }
        }
    }
}
if (-not $Browser -or -not (Test-Path -LiteralPath $Browser)) {
    throw 'Edge or Chrome was not found. Pass its full path with -Browser.'
}

# A separate profile keeps extensions from swallowing shortcuts.
$profilePath = ''
if (-not $SharedProfile) { $profilePath = Join-Path $ConfigDir "profile-$slug" }

$null = New-Item -ItemType Directory -Force -Path $ConfigDir, $StartMenuDir
$launcher = Join-Path $ConfigDir 'Open-Farview.ps1'
# Rewritten rather than copied, so no downloaded-file mark follows it.
$source = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'Open-Farview.ps1') -Raw
Set-Content -LiteralPath $launcher -Value $source -Encoding Ascii

# Under %LOCALAPPDATA%, so readable by this user only (the URL may carry the access token).
$settings = [ordered]@{
    url = $Url
    name = $Name
    wake = [string]$Wake
    broadcast = [string]$Broadcast
    browser = $Browser
    profile = $profilePath
    fullscreen = -not $Windowed
}
$settings | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $ConfigDir "$slug.json") -Encoding UTF8

$icon = "$Browser,0"
$hostExe = Join-Path $env:ProgramFiles 'Farview\Farview.exe'
if (Test-Path -LiteralPath $hostExe) { $icon = "$hostExe,0" }

$shell = New-Object -ComObject WScript.Shell
$paths = @(Get-ShortcutPaths $Name)
if ($NoDesktopIcon) { $paths = @($paths[0]) }
foreach ($path in $paths) {
    $shortcut = $shell.CreateShortcut($path)
    $shortcut.TargetPath = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $shortcut.Arguments = "-NoProfile -WindowStyle Hidden -ExecutionPolicy RemoteSigned -File `"$launcher`" -Name $slug -ConfigDir `"$ConfigDir`""
    $shortcut.WindowStyle = 7
    $shortcut.IconLocation = $icon
    $shortcut.Description = "Remote desktop to $Name"
    $shortcut.Save()
}

Write-Host "Added '$Name (Farview)' to the Start Menu$(if (-not $NoDesktopIcon) { ' and desktop' })."
if ($Wake) { Write-Host "If it is asleep, it is woken first ($Wake)." }
