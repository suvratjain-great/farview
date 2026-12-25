# Opens one remote machine's Farview viewer in an app window, waking the machine first if it
# does not answer. Settings come from Install-Farview.ps1. Keep this file ASCII.
param(
    [Parameter(Mandatory = $true)][string]$Name,
    [string]$ConfigDir = (Join-Path $env:LOCALAPPDATA 'Farview\Viewer'),
    [int]$WaitSeconds = 0
)

$ErrorActionPreference = 'Stop'

function Show-Note([string]$Text, [int]$Seconds) {
    Write-Host "farview: $Text"
    try { $null = (New-Object -ComObject WScript.Shell).Popup($Text, $Seconds, 'Farview', 64) } catch {}
}

if ($Name -notmatch '^[a-z0-9-]+$') { Show-Note "Unknown connection '$Name'." 10; exit 1 }
$configPath = Join-Path $ConfigDir "$Name.json"
if (-not (Test-Path -LiteralPath $configPath)) {
    Show-Note "No saved connection called '$Name'. Run Install-Farview.ps1 again." 10
    exit 1
}
$config = Get-Content -LiteralPath $configPath -Raw | ConvertFrom-Json

$uri = $null
if (-not [Uri]::TryCreate([string]$config.url, [UriKind]::Absolute, [ref]$uri) -or
    ($uri.Scheme -ne 'http' -and $uri.Scheme -ne 'https')) {
    Show-Note "The saved address for $($config.name) is not a valid http(s) URL." 10
    exit 1
}
# Only the origin is probed, so the access token stays out of the probe.
$origin = $uri.GetLeftPart([UriPartial]::Authority) + '/'

# Windows PowerShell 5.1 can default to TLS 1.0, which the host's HTTPS address refuses.
# 0 means "let Windows choose", which already includes TLS 1.2.
if ([int][Net.ServicePointManager]::SecurityProtocol -ne 0) {
    [Net.ServicePointManager]::SecurityProtocol =
        [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
}

# Ready means the Farview host answers, not merely that a proxy in front of it does.
function Test-HostReady {
    try {
        $request = [System.Net.HttpWebRequest]::Create($origin)
        $request.Timeout = 3000
        $request.AllowAutoRedirect = $false
        $request.Proxy = $null
        $response = $request.GetResponse()
        $code = [int]$response.StatusCode
        $response.Close()
    } catch {
        $failure = $_.Exception
        while ($failure -and -not ($failure -is [System.Net.WebException])) { $failure = $failure.InnerException }
        if (-not $failure -or -not $failure.Response) { return $false }
        $code = [int]$failure.Response.StatusCode
        $failure.Response.Close()
    }
    return @(502, 503, 504) -notcontains $code
}

function Find-Farview {
    $command = Get-Command 'farview' -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
    $path = Join-Path $env:ProgramFiles 'Farview\Farview.exe'
    if (Test-Path -LiteralPath $path) { return $path }
    return $null
}

function Send-MagicPacket([string]$Mac, [string]$Broadcast) {
    $bytes = [byte[]]($Mac -split '[:-]' | ForEach-Object { [Convert]::ToByte($_, 16) })
    $packet = [byte[]](@(255) * 6 + ($bytes * 16))
    if (-not $Broadcast) { $Broadcast = '255.255.255.255' }
    # A limited broadcast leaves through one adapter only, so send from each of them.
    $locals = [System.Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() |
        Where-Object { $_.OperationalStatus -eq 'Up' -and $_.NetworkInterfaceType -ne 'Loopback' } |
        ForEach-Object { $_.GetIPProperties().UnicastAddresses } |
        Where-Object { $_.Address.AddressFamily -eq 'InterNetwork' }
    $sent = $false
    foreach ($local in $locals) {
        try {
            $client = New-Object System.Net.Sockets.UdpClient(
                (New-Object System.Net.IPEndPoint($local.Address, 0)))
            $client.EnableBroadcast = $true
            $null = $client.Send($packet, $packet.Length, $Broadcast, 9)
            $client.Close()
            $sent = $true
        } catch {}
    }
    return $sent
}

# Prefer the installed host's own Wake-on-LAN (it can relay through other tailnet machines);
# a plain magic packet is the fallback for a viewer on the same network.
function Send-Wake {
    $target = [string]$config.wake
    if (-not $target) { return $false }
    $cli = Find-Farview
    if ($cli) {
        $arguments = @('wake', $target)
        if ($config.broadcast) { $arguments += @('--broadcast', [string]$config.broadcast) }
        # Piping makes PowerShell wait even though the program is a GUI executable.
        try {
            $ErrorActionPreference = 'Continue'
            & $cli @arguments 2>&1 | Out-String | Write-Host
            if ($LASTEXITCODE -eq 0) { return $true }
        } catch {}
    }
    if ($target -match '^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$') {
        return Send-MagicPacket $target ([string]$config.broadcast)
    }
    return $false
}

if (-not (Test-HostReady)) {
    if (Send-Wake) {
        if ($WaitSeconds -le 0) { $WaitSeconds = 150 }
        Show-Note "Waking $($config.name). The window opens when it answers." 4
    } else {
        if ($WaitSeconds -le 0) { $WaitSeconds = 20 }
        Show-Note "$($config.name) is not answering yet. Waiting for it." 4
    }
    $started = Get-Date
    $lastWake = $started
    while (-not (Test-HostReady)) {
        if (((Get-Date) - $started).TotalSeconds -ge $WaitSeconds) {
            Show-Note "$($config.name) did not answer. Opening the window anyway." 6
            break
        }
        if (((Get-Date) - $lastWake).TotalSeconds -ge 30) {
            $null = Send-Wake
            $lastWake = Get-Date
        }
        Start-Sleep -Seconds 2
    }
}

$appUrl = [string]$config.url
if ($config.fullscreen) {
    if ($appUrl.Contains('?')) {
        $appUrl += '&fullscreen=1'
    } else {
        if ($uri.AbsolutePath -eq '/' -and -not $appUrl.EndsWith('/')) { $appUrl += '/' }
        $appUrl += '?fullscreen=1'
    }
}

if (-not (Test-Path -LiteralPath $config.browser)) {
    Show-Note "The browser is no longer installed. Run Install-Farview.ps1 again." 10
    exit 1
}
$browserArgs = @("--app=`"$appUrl`"", '--no-first-run', '--no-default-browser-check')
if ($config.profile) { $browserArgs += "--user-data-dir=`"$($config.profile)`"" }
Start-Process -FilePath $config.browser -ArgumentList $browserArgs
