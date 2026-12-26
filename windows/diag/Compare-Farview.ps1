<#
Compares the Farview host with TailRemote, and Farview's encoder switches with
each other, in one run with one table at the end. Windows PowerShell 5.1 or
later. Copy the whole diag folder to both machines.

  1. On the PC being measured:
       .\Compare-Farview.ps1 Host
     A window fills the screen. Leave it there (Esc ends the run).

  2. On another device:
       .\Compare-Farview.ps1 View -Url <the address you open the PC with>
     Edge opens, connects and measures by itself. The host starts when it sees
     the viewer's clicks. Do not touch either machine after that. The table is
     printed on the viewer about fifteen minutes later. A winner is named only
     where the lead is large against how much it changes from round to round.
     Close other programs on both machines first; more rounds (-Rounds 6) can
     find smaller differences.

  3. To keep a setting that won, on the PC:
       .\Compare-Farview.ps1 Apply -Variant <name>       (Reset undoes it)

A viewer on the same PC cannot work: Farview refuses control from its own
machine. What is timed is a click in the viewer until the picture it causes is
on the viewer's screen: input, capture, encoding, network and decoding.

  Timings   Farview's own per-stage timing lines from its log, on the PC
  -DryRun   with Host: print what would be done, and change nothing
If Windows will not run the script:
  powershell -ExecutionPolicy Bypass -File .\Compare-Farview.ps1 Host
#>
param(
    [Parameter(Position = 0)]
    [ValidateSet('Help', 'Host', 'View', 'Apply', 'Reset', 'Timings', 'Controller')]
    [string]$Mode = 'Help',
    [string]$Url,
    # Only if TailRemote is opened with a different address (LAN mode codes).
    [string]$TailRemoteUrl,
    [ValidateSet('farview', 'vbv500', 'gop240', 'speed0', 'all')]
    [string]$Variant,
    # Measure only these. Default: all of them.
    [string[]]$Only,
    [ValidateRange(1, 7)][int]$Rounds = 4,
    [ValidateRange(3, 120)][int]$MeasureSeconds = 20,
    [ValidateRange(1, 60)][int]$SettleSeconds = 6,
    [ValidateRange(5, 120)][int]$HostSwitchSeconds = 30,
    # For an install outside Program Files, such as the portable zip.
    [string]$FarviewDir,
    [string]$TailRemoteDir,
    # Where View writes every number. Default: next to this script.
    [string]$Results,
    # View: the Chromium browser to drive, and extra arguments for it.
    [string]$Browser,
    [string[]]$BrowserArguments,
    # Controller only: the window's process, to stop when it goes.
    [int]$ParentPid,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$onWindows = $env:OS -eq 'Windows_NT'
# Not parameter defaults: Windows PowerShell 5.1 can leave $PSScriptRoot empty there.
if (-not $Results) { $Results = Join-Path $PSScriptRoot 'compare-results.json' }
# "a,b" arrives as one string through powershell -File, as the controller gets it.
$Only = @($Only | Where-Object { $_ } | ForEach-Object { $_ -split ',' })

# The order is the numbering in the code block, the same on both machines.
$AllVariants = @(
    @{ Id = 0; Name = 'tailremote'; Product = 'TailRemote'; Set = @{} }
    @{ Id = 1; Name = 'farview'; Product = 'Farview'; Set = @{} }
    @{ Id = 2; Name = 'vbv500'; Product = 'Farview'; Set = @{ VbvMilliseconds = 500 } }
    @{ Id = 3; Name = 'gop240'; Product = 'Farview'; Set = @{ H264KeyframeSeconds = 240 } }
    @{ Id = 4; Name = 'speed0'; Product = 'Farview'; Set = @{ QualityVsSpeed = 0 } }
    @{ Id = 5; Name = 'all'; Product = 'Farview'; Set = @{ VbvMilliseconds = 500; H264KeyframeSeconds = 240; QualityVsSpeed = 0 } }
)
foreach ($name in $Only) {
    if (@($AllVariants | ForEach-Object { $_.Name }) -notcontains $name) { throw "Unknown variant: $name" }
}
# The number shown while the host waits for the viewer; no variant has it.
$Waiting = 15
$TuningNames = 'VbvMilliseconds', 'H264KeyframeSeconds', 'QualityVsSpeed'
$TuningPath = 'SOFTWARE\Farview\Tuning'
$StatePath = 'SOFTWARE\Farview\Compare'

# --- Small things ------------------------------------------------------------

function Test-Admin {
    if (-not $onWindows) { return $false }
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    return (New-Object Security.Principal.WindowsPrincipal $identity).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Open-Hive([string]$Hive) {
    $which = if ($Hive -eq 'HKLM') { [Microsoft.Win32.RegistryHive]::LocalMachine } else { [Microsoft.Win32.RegistryHive]::CurrentUser }
    return [Microsoft.Win32.RegistryKey]::OpenBaseKey($which, [Microsoft.Win32.RegistryView]::Registry64)
}

function Get-Tuning([string]$Hive) {
    $values = @{}
    if ($DryRun) { return $values }
    $key = (Open-Hive $Hive).OpenSubKey($TuningPath)
    if ($key) {
        foreach ($name in $TuningNames) {
            $value = $key.GetValue($name)
            if ($null -ne $value) { $values[$name] = $value }
        }
        $key.Close()
    }
    return $values
}

# Leaves exactly $Values set.
function Set-Tuning([string]$Hive, [hashtable]$Values) {
    if ($DryRun) {
        $text = ($Values.Keys | Sort-Object | ForEach-Object { '{0}={1}' -f $_, $Values[$_] }) -join ' '
        if (-not $text) { $text = '(none)' }
        Write-Host "  would set $Hive\$TuningPath to $text"
        return
    }
    $key = (Open-Hive $Hive).CreateSubKey($TuningPath)
    foreach ($name in $TuningNames) {
        if ($Values.ContainsKey($name)) { $key.SetValue($name, [int]$Values[$name], [Microsoft.Win32.RegistryValueKind]::DWord) }
        else { $key.DeleteValue($name, $false) }
    }
    $key.Close()
}

# --- The two hosts -----------------------------------------------------------

function Get-Product([string]$Name, [string]$Directory) {
    $product = @{ Name = $Name; Installed = $false; Service = $false; Cli = $null; Log = @() }
    if ($DryRun -and -not $onWindows) {
        $product.Installed = $true
        $product.Cli = "$Name.com"
        return $product
    }
    # With administrator rights, run nothing from a folder that a program
    # without them could have chosen: Program Files only, as Windows reports it.
    $candidates = @(Join-Path ([Environment]::GetFolderPath('ProgramFiles')) $Name)
    if (-not (Test-Admin)) {
        if ($Directory) { $candidates = @($Directory) + $candidates }
        $running = Get-Process -Name $Name -ErrorAction SilentlyContinue | Where-Object { $_.Path } | Select-Object -First 1
        if ($running) { $candidates += Split-Path $running.Path }
    }
    foreach ($directory in $candidates) {
        $cli = Join-Path $directory ($Name.ToLower() + '.com')
        if (Test-Path $cli) {
            $product.Installed = $true
            $product.Cli = $cli
            break
        }
    }
    $service = Get-Service -Name $Name -ErrorAction SilentlyContinue
    if ($service -and $service.StartType -ne 'Disabled') { $product.Service = $true }
    return $product
}

function Test-ProductRunning([string]$Name) {
    if ($DryRun) { return $false }
    $service = Get-Service -Name $Name -ErrorAction SilentlyContinue
    if ($service -and $service.Status -eq 'Running') { return $true }
    return [bool](Get-Process -Name $Name -ErrorAction SilentlyContinue)
}

# Stops the other host and starts the wanted one. Each process of this script
# acts only on the hosts it may: the elevated one on services, the other on the
# rest, so that nothing user-mode is ever started with administrator rights.
function Switch-Host([string]$Want, [hashtable]$Products, [string]$Scope) {
    foreach ($product in $Products.Values) {
        if ($product.Name -eq $Want -or -not $product.Installed) { continue }
        if ($Scope -ne 'all' -and $Scope -ne $(if ($product.Service) { 'service' } else { 'user' })) { continue }
        if ($DryRun) { Write-Host "  would stop $($product.Name)"; continue }
        if (Test-ProductRunning $product.Name) { & $product.Cli stop | Out-Null }
    }
    $wanted = $Products[$Want]
    if (-not $wanted -or -not $wanted.Installed) { return }
    if ($Scope -ne 'all' -and $Scope -ne $(if ($wanted.Service) { 'service' } else { 'user' })) { return }
    if ($DryRun) { Write-Host "  would start $Want"; return }
    # Both listen on the same local port: wait for the other one to be gone.
    $other = if ($Want -eq 'Farview') { 'TailRemote' } else { 'Farview' }
    for ($i = 0; $i -lt 60 -and (Test-ProductRunning $other); $i++) { Start-Sleep -Milliseconds 250 }
    if (Test-ProductRunning $Want) { return }
    if ($wanted.Service) { Start-Service -Name $Want }
    else { & $wanted.Cli start | Out-Null }
}

# 1: the log confirms the variant's switches; 2: the encoder refused one;
# 3: no new encoder line, or one that says something else.
function Test-SwitchLog([datetime]$Since, [hashtable]$Set, [string[]]$Logs) {
    if ($DryRun) { return 1 }
    $last = $null
    foreach ($log in $Logs) {
        if (-not (Test-Path $log)) { continue }
        foreach ($line in (Get-Content -Path $log -Tail 200 -ErrorAction SilentlyContinue)) {
            if ($line -match '^(\S+Z) \[\d+\] encoder switches: codec=(\w+) vbv=(\S+) gop=(\S+) speed=(\S+) refused=(\d+)') {
                $when = [datetime]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture,
                    [Globalization.DateTimeStyles]::AdjustToUniversal)
                if ($when -ge $Since) {
                    $last = @{ Codec = $Matches[2]; Vbv = $Matches[3]; Gop = $Matches[4]; Speed = $Matches[5]; Refused = [int]$Matches[6] }
                }
            }
        }
    }
    if (-not $last) { return 3 }
    if ($last.Refused -gt 0) { return 2 }
    $expected = {
        param($name)
        if ($Set.ContainsKey($name)) { [string]$Set[$name] } else { 'default' }
    }
    $gop = if ($last.Codec -eq 'h265') { 'n/a' } else { & $expected 'H264KeyframeSeconds' }
    if ($last.Vbv -eq (& $expected 'VbvMilliseconds') -and $last.Gop -eq $gop -and $last.Speed -eq (& $expected 'QualityVsSpeed')) { return 1 }
    return 3
}

# --- What the host's processes use -------------------------------------------

function Get-GpuUse([int[]]$Ids) {
    # Percent of each GPU engine type used by those processes. The counter names
    # are translated on non-English Windows; then this reports nothing.
    $use = @{}
    try { $samples = (Get-Counter '\GPU Engine(*)\Utilization Percentage' -ErrorAction Stop).CounterSamples }
    catch { return $null }
    foreach ($s in $samples) {
        if ($s.InstanceName -match '^pid_(\d+)_.*engtype_(.+)$' -and ($Ids -contains [int]$Matches[1])) {
            $type = $Matches[2].ToLower() -replace '[^a-z0-9]', ''
            $use[$type] = $use[$type] + $s.CookedValue
        }
    }
    return $use
}

function Measure-Product([string]$Name, [int]$Seconds, [scriptblock]$Alive) {
    $result = @{ CpuTenths = 0; MemoryMb = 0; Encode = 0; Gpu3d = 0 }
    if ($DryRun) { Write-Host "  would measure $Name for $Seconds s"; return $result }
    $names = @($Name)
    if ($Name -eq 'Farview') { $names += 'FarviewNet' }
    $before = @{}
    foreach ($p in @(Get-Process -Name $names -ErrorAction SilentlyContinue)) {
        if ($null -ne $p.TotalProcessorTime) { $before[$p.Id] = $p.TotalProcessorTime.TotalSeconds }
    }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $memory = @()
    $gpu = @()
    while ($clock.Elapsed.TotalSeconds -lt $Seconds) {
        & $Alive
        Start-Sleep -Milliseconds 500
        $now = @(Get-Process -Name $names -ErrorAction SilentlyContinue)
        if ($now.Count -eq 0) { continue }
        $memory += ($now | Measure-Object PrivateMemorySize64 -Sum).Sum
        $sample = Get-GpuUse @($now.Id)
        if ($null -ne $sample) { $gpu += $sample }
    }
    $elapsed = $clock.Elapsed.TotalSeconds
    $cpu = 0.0
    foreach ($p in @(Get-Process -Name $names -ErrorAction SilentlyContinue)) {
        if ($before.ContainsKey($p.Id)) { $cpu += $p.TotalProcessorTime.TotalSeconds - $before[$p.Id] }
    }
    $result.CpuTenths = [int][math]::Round(1000 * $cpu / $elapsed)
    if ($memory.Count) { $result.MemoryMb = [int](($memory | Measure-Object -Average).Average / 1MB) }
    if ($gpu.Count) {
        foreach ($pair in @(@('Encode', 'videoencode'), @('Gpu3d', '3d'))) {
            $sum = 0.0
            foreach ($g in $gpu) { $sum += [double]$g[$pair[1]] }
            $result[$pair[0]] = [int][math]::Round($sum / $gpu.Count)
        }
    }
    return $result
}

# --- The schedule, run by the process that may change the settings -----------

function Get-Order([object[]]$Variants, [int]$Round) {
    # Every other round runs backwards, so that a drift over the run cancels.
    $order = [object[]]$Variants.Clone()
    if ($Round % 2 -eq 0) { [array]::Reverse($order) }
    return $order
}

# $Publish receives the numbers for the code block and the wanted host.
function Invoke-Schedule([object[]]$Variants, [hashtable]$Products, [string]$Hive, [string]$Scope,
                         [scriptblock]$Publish, [scriptblock]$Alive, [datetime]$RunStart) {
    $saved = Get-Tuning $Hive
    $started = 'Farview'
    if ((Test-ProductRunning 'TailRemote') -and -not (Test-ProductRunning 'Farview')) { $started = 'TailRemote' }
    $active = $started
    $last = @{ Valid = 0; Variant = 0; Round = 0; CpuTenths = 0; MemoryMb = 0; Encode = 0; Gpu3d = 0 }
    $show = {
        param($variant, $phase, $round, $switchState)
        & $Publish @{
            Code = @($variant.Id, $phase, $round, $switchState, $last.Valid, $last.Variant, $last.Round,
                     $last.CpuTenths, $last.MemoryMb, $last.Encode, $last.Gpu3d)
            Want = $variant.Product
        }
    }
    $wait = {
        param($seconds)
        $seconds = if ($DryRun) { 0 } else { $seconds }
        $until = (Get-Date).AddSeconds($seconds)
        while ((Get-Date) -lt $until) { & $Alive; Start-Sleep -Milliseconds 500 }
    }
    try {
        for ($round = 1; $round -le $Rounds; $round++) {
            foreach ($variant in (Get-Order $Variants $round)) {
                Write-Host "Round $round of $Rounds : $($variant.Name)"
                $since = [datetime]::UtcNow.AddSeconds(-1)
                & $show $variant 0 $round 0
                Set-Tuning $Hive $variant.Set
                $switched = $variant.Product -ne $active
                if ($switched) {
                    Switch-Host $variant.Product $Products $Scope
                    $active = $variant.Product
                }
                & $wait $(if ($switched) { $HostSwitchSeconds } else { $SettleSeconds })
                $logs = $Products[$variant.Product].Log
                # Settings that did not change make no new encoder and no new
                # line: then the newest line of this run is the current one.
                $from = if ($switched) { $since } else { $RunStart }
                $state = 0
                if ($variant.Product -eq 'Farview') { $state = Test-SwitchLog $from $variant.Set $logs }
                & $show $variant 1 $round $state
                $used = Measure-Product $variant.Product $MeasureSeconds $Alive
                if ($state -eq 3) {
                    # The viewer may have connected late. Say what is known now.
                    $state = Test-SwitchLog $from $variant.Set $logs
                    & $show $variant 1 $round $state
                    & $wait 2
                }
                if ($state -eq 2) { Write-Warning "The encoder refused a switch of $($variant.Name); see net.log." }
                if ($state -eq 3) { Write-Warning "net.log does not confirm the switches of $($variant.Name). Is the viewer connected?" }
                $last = @{ Valid = 1; Variant = $variant.Id; Round = $round; CpuTenths = $used.CpuTenths
                           MemoryMb = $used.MemoryMb; Encode = $used.Encode; Gpu3d = $used.Gpu3d }
            }
        }
        & $show $Variants[0] 2 $Rounds 0
        & $wait 10
    } finally {
        Set-Tuning $Hive $saved
        Switch-Host $started $Products $Scope
    }
}

# --- Host mode ---------------------------------------------------------------

function Get-Plan {
    $products = @{
        Farview    = Get-Product 'Farview' $FarviewDir
        TailRemote = Get-Product 'TailRemote' $TailRemoteDir
    }
    if (-not $products.Farview.Installed) { throw 'Farview was not found. Start it, or pass -FarviewDir.' }
    $variants = @($AllVariants)
    if ($Only) { $variants = @($AllVariants | Where-Object { $Only -contains $_.Name }) }
    if (-not $products.TailRemote.Installed) {
        Write-Warning 'TailRemote was not found (-TailRemoteDir): comparing Farview variants only.'
        $variants = @($variants | Where-Object { $_.Product -ne 'TailRemote' })
    }
    $anyService = $products.Farview.Service -or $products.TailRemote.Service
    # A host that runs as SYSTEM reads its switches from HKLM only.
    $hive = if ($products.Farview.Service) { 'HKLM' } else { 'HKCU' }
    if ($onWindows -and -not $DryRun) {
        $logs = @((Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Farview\net.log'),
                  (Join-Path $env:LOCALAPPDATA 'Farview\net.log'))
        if ($products.Farview.Service) { $products.Farview.Log = @($logs[0]) } else { $products.Farview.Log = @($logs[1]) }
        if ($hive -eq 'HKCU' -and (Get-Tuning 'HKLM').Count) {
            throw 'Encoder switches are set in HKLM and would override the test. Run this from an administrator prompt: .\Compare-Farview.ps1 Reset'
        }
    }
    return @{ Products = $products; Variants = $variants; Service = $anyService; Hive = $hive }
}

function Get-ControllerArguments {
    # Numbers and names from fixed lists only: this is run elevated, and takes no
    # path from the caller.
    $arguments = "-NoProfile -ExecutionPolicy $(Get-ExecutionPolicy) -File `"$PSCommandPath`" Controller" +
        " -Rounds $Rounds -MeasureSeconds $MeasureSeconds -SettleSeconds $SettleSeconds" +
        " -HostSwitchSeconds $HostSwitchSeconds -ParentPid $PID"
    if ($Only) { $arguments += ' -Only ' + ($Only -join ',') }
    return $arguments
}

function Start-Comparison {
    $plan = Get-Plan
    $products = $plan.Products
    $minutes = [math]::Ceiling($Rounds * ($plan.Variants.Count * ($MeasureSeconds + $SettleSeconds) + 2 * $HostSwitchSeconds) / 60)
    Write-Host "Variants: $(($plan.Variants | ForEach-Object { $_.Name }) -join ', '); $Rounds rounds, about $minutes minutes."
    if ($DryRun) {
        Write-Host "Dry run. Switches would be written to $($plan.Hive); service-managed host: $($plan.Service)."
        if (-not ('FarviewCompare.Code' -as [type])) { Add-Type -Path (Join-Path $PSScriptRoot 'CompareCode.cs') }
        $publish = {
            param($state)
            $c = $state.Code
            $bits = [FarviewCompare.Code]::Encode($c[0], $c[1], $c[2], $c[3], $c[4], $c[5], $c[6], $c[7], $c[8], $c[9], $c[10])
            Write-Host ("  code block: variant {0} phase {1} round {2} ({3} cells), host {4}" -f $c[0], $c[1], $c[2], $bits.Count, $state.Want)
        }
        Invoke-Schedule $plan.Variants $products $plan.Hive 'all' $publish { } ([datetime]::UtcNow)
        if ($plan.Service) { Write-Host "  would elevate: powershell.exe $(Get-ControllerArguments)" }
        return
    }

    Add-Type -Path (Join-Path $PSScriptRoot 'CompareCode.cs'), (Join-Path $PSScriptRoot 'CompareTarget.cs') `
        -ReferencedAssemblies System.Windows.Forms, System.Drawing
    $window = [FarviewCompare.Target]::Start()
    $render = {
        param($code)
        $window.SetCode([FarviewCompare.Code]::Encode($code[0], $code[1], $code[2], $code[3], $code[4], $code[5],
            $code[6], $code[7], $code[8], $code[9], $code[10]))
    }
    $alive = { if ($window.Gone) { throw 'The target window was closed.' } }
    $runStart = [datetime]::UtcNow
    $connected = $null
    try {
        & $render @($Waiting, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0)
        if ($plan.Service) {
            Write-Host 'A host runs as a service: the next prompt asks for the rights to change it.'
            # One bit to the elevated half: the viewer is there.
            $connected = New-Object Threading.EventWaitHandle($false, [Threading.EventResetMode]::ManualReset, "Local\FarviewCompare-$PID")
            $child = Start-Process -FilePath (Join-Path $PSHOME 'powershell.exe') -Verb RunAs -ArgumentList (Get-ControllerArguments) -PassThru
        }
        Write-Host 'Now, on the other device: .\Compare-Farview.ps1 View -Url <address of this PC>'
        Write-Host 'Waiting for its clicks...'
        while ($window.Clicks -lt 3) { & $alive; Start-Sleep -Milliseconds 300 }
        Write-Host 'The viewer is connected and its input arrives. Hands off both machines.'
        if (-not $plan.Service) {
            Invoke-Schedule $plan.Variants $products $plan.Hive 'all' { param($state) & $render $state.Code } $alive $runStart
        } else {
            [void]$connected.Set()
            $active = $null
            $seen = ''
            while (-not $child.HasExited) {
                & $alive
                $key = (Open-Hive 'HKLM').OpenSubKey($StatePath)
                $text = ''
                if ($key) { $text = [string]$key.GetValue('State'); $key.Close() }
                if ($text -and $text -ne $seen -and $text -match '^(Farview|TailRemote)((,\d+){11})$') {
                    $seen = $text
                    $want = $Matches[1]
                    & $render @($Matches[2].TrimStart(',') -split ',' | ForEach-Object { [int]$_ })
                    # A host that is not a service is switched from here, unelevated.
                    if ($want -ne $active) { Switch-Host $want $products 'user'; $active = $want }
                }
                Start-Sleep -Milliseconds 300
            }
            if ($products.TailRemote.Installed -and -not $products.Farview.Service) { Switch-Host 'Farview' $products 'user' }
            Write-Host 'If the Farview tray icon is gone, start Farview from the Start menu.'
        }
        Write-Host 'Done. The table is on the viewer.'
    } finally {
        $window.Shut()
        if ($connected) { $connected.Dispose() }
    }
}

# The elevated half: the schedule, the settings and the services. It publishes
# its state where only administrators can write, and reads nothing back.
function Start-Controller {
    if (-not (Test-Admin)) { throw 'The controller needs administrator rights.' }
    $plan = Get-Plan
    Add-Type -AssemblyName System.ServiceProcess
    $parent = $ParentPid
    $alive = { if ($parent -and -not (Get-Process -Id $parent -ErrorAction SilentlyContinue)) { throw 'The window was closed.' } }
    $publish = {
        param($state)
        $key = (Open-Hive 'HKLM').CreateSubKey($StatePath)
        $key.SetValue('State', ($state.Want + ',' + ($state.Code -join ',')), [Microsoft.Win32.RegistryValueKind]::String)
        $key.Close()
    }
    $runStart = [datetime]::UtcNow
    try {
        $connected = [Threading.EventWaitHandle]::OpenExisting("Local\FarviewCompare-$parent")
        while (-not $connected.WaitOne(500)) { & $alive }
        Invoke-Schedule $plan.Variants $plan.Products $plan.Hive 'service' $publish $alive $runStart
    } finally {
        (Open-Hive 'HKLM').DeleteSubKey($StatePath, $false)
    }
}

# --- View mode: drive the browser --------------------------------------------

function Find-Browser {
    if ($Browser) { return $Browser }
    foreach ($candidate in @(
            (Join-Path ${env:ProgramFiles(x86)} 'Microsoft\Edge\Application\msedge.exe'),
            (Join-Path $env:ProgramFiles 'Microsoft\Edge\Application\msedge.exe'),
            (Join-Path $env:ProgramFiles 'Google\Chrome\Application\chrome.exe'))) {
        if (Test-Path $candidate) { return $candidate }
    }
    throw 'No Edge or Chrome found: pass -Browser <path>.'
}

$script:cdpId = 0
function Invoke-Cdp([Net.WebSockets.ClientWebSocket]$Socket, [string]$Method, [hashtable]$Parameters) {
    $script:cdpId++
    $message = @{ id = $script:cdpId; method = $Method; params = $Parameters } | ConvertTo-Json -Depth 8 -Compress
    $bytes = [Text.Encoding]::UTF8.GetBytes($message)
    $limit = New-Object Threading.CancellationTokenSource 30000
    $Socket.SendAsync((New-Object 'ArraySegment[byte]' -ArgumentList @(, $bytes)),
        [Net.WebSockets.WebSocketMessageType]::Text, $true, $limit.Token).GetAwaiter().GetResult() | Out-Null
    $buffer = New-Object byte[] 65536
    $segment = New-Object 'ArraySegment[byte]' -ArgumentList @(, $buffer)
    while ($true) {
        $text = New-Object IO.MemoryStream
        do {
            $received = $Socket.ReceiveAsync($segment, $limit.Token).GetAwaiter().GetResult()
            if ($received.MessageType -eq [Net.WebSockets.WebSocketMessageType]::Close) { throw 'The browser closed.' }
            $text.Write($buffer, 0, $received.Count)
        } until ($received.EndOfMessage)
        $reply = [Text.Encoding]::UTF8.GetString($text.ToArray()) | ConvertFrom-Json
        if ($reply.id -eq $script:cdpId) {
            if ($reply.error) { throw "$Method : $($reply.error.message)" }
            return $reply.result
        }
    }
}

function New-Totals {
    return @{ Latency = New-Object Collections.ArrayList; Misses = 0; Seconds = 0.0; Frames = 0; Keyframes = 0
              Bytes = 0.0; DecodeSeconds = 0.0; JitterSeconds = 0.0; JitterFrames = 0; Freezes = 0
              FreezeSeconds = 0.0; Lost = 0; Codec = ''; Switch = 0; Host = $null }
}

# Adds one poll of probe.js to the totals, kept by "variant:round".
function Add-Poll([hashtable]$Totals, $Poll, $Previous) {
    $get = {
        param($variant, $round)
        $key = "${variant}:$round"
        if (-not $Totals.ContainsKey($key)) { $Totals[$key] = New-Totals }
        return $Totals[$key]
    }
    foreach ($click in @($Poll.events)) {
        if ($null -eq $click) { continue }
        $t = & $get $click.variant $click.round
        if ($click.ms -lt 0) { $t.Misses++ } else { [void]$t.Latency.Add([double]$click.ms) }
    }
    $code = $Poll.code
    if ($null -eq $code) { return }
    if ($code.lastValid -eq 1) {
        $t = & $get $code.lastVariant $code.lastRound
        $t.Host = @{ Cpu = $code.cpuTenths / 10.0; MemoryMb = $code.memoryMb; Encode = $code.gpuEncodePct; Gpu3d = $code.gpu3dPct }
    }
    if ($code.phase -ne 1) { return }
    $t = & $get $code.variant $code.round
    if ($code.switchState -ne 0) { $t.Switch = $code.switchState }
    # Receiver statistics count only between two polls of the same measurement.
    if (-not $Previous -or -not $Previous.code -or -not $Poll.stats -or -not $Previous.stats) { return }
    $was = $Previous.code
    if ($was.phase -ne 1 -or $was.variant -ne $code.variant -or $was.round -ne $code.round -or
        $Previous.stats.connection -ne $Poll.stats.connection) { return }
    $a = $Previous.stats
    $b = $Poll.stats
    $t.Seconds += ($Poll.now - $Previous.now) / 1000.0
    $t.Frames += $b.frames - $a.frames
    $t.Keyframes += $b.keyframes - $a.keyframes
    $t.Bytes += $b.bytes - $a.bytes
    $t.DecodeSeconds += $b.decodeSeconds - $a.decodeSeconds
    $t.JitterSeconds += $b.jitterSeconds - $a.jitterSeconds
    $t.JitterFrames += $b.jitterFrames - $a.jitterFrames
    $t.Freezes += $b.freezes - $a.freezes
    $t.FreezeSeconds += $b.freezeSeconds - $a.freezeSeconds
    $t.Lost += $b.lost - $a.lost
    $t.Codec = $b.codec
}

# --- The table ---------------------------------------------------------------

function Get-Percentile([double[]]$Values, [double]$Percent) {
    if ($Values.Count -eq 0) { return $null }
    $sorted = @($Values | Sort-Object)
    $at = [math]::Ceiling($Percent / 100.0 * $sorted.Count) - 1
    return $sorted[[math]::Max(0, [math]::Min($sorted.Count - 1, $at))]
}

# Better: -1 lower wins, 1 higher wins, 0 no winner. Floor: the smallest
# difference that means anything, in the metric's unit.
$Metrics = @(
    @{ Name = 'click to picture, median ms'; Better = -1; Floor = 3.0; Get = { param($t) Get-Percentile $t.Latency 50 } }
    @{ Name = 'click to picture, 95% ms'; Better = -1; Floor = 8.0; Get = { param($t) Get-Percentile $t.Latency 95 } }
    @{ Name = 'clicks timed'; Better = 0; Floor = 0; Get = { param($t) $t.Latency.Count } }
    @{ Name = 'clicks not seen in 1.5 s'; Better = -1; Floor = 2; Get = { param($t) $t.Misses } }
    @{ Name = 'frames decoded per s'; Better = 1; Floor = 2.0; Get = { param($t) if ($t.Seconds) { $t.Frames / $t.Seconds } } }
    @{ Name = 'freezes per minute'; Better = -1; Floor = 1.0; Get = { param($t) if ($t.Seconds) { 60 * $t.Freezes / $t.Seconds } } }
    @{ Name = 'frozen ms per minute'; Better = -1; Floor = 200.0; Get = { param($t) if ($t.Seconds) { 60000 * $t.FreezeSeconds / $t.Seconds } } }
    @{ Name = 'receiver buffer ms'; Better = -1; Floor = 3.0; Get = { param($t) if ($t.JitterFrames) { 1000 * $t.JitterSeconds / $t.JitterFrames } } }
    @{ Name = 'decode ms per frame'; Better = -1; Floor = 1.0; Get = { param($t) if ($t.Frames) { 1000 * $t.DecodeSeconds / $t.Frames } } }
    @{ Name = 'video Mbit/s'; Better = 0; Floor = 0; Get = { param($t) if ($t.Seconds) { $t.Bytes * 8 / $t.Seconds / 1e6 } } }
    @{ Name = 'key frames per minute'; Better = 0; Floor = 0; Get = { param($t) if ($t.Seconds) { 60 * $t.Keyframes / $t.Seconds } } }
    @{ Name = 'packets lost'; Better = -1; Floor = 5; Get = { param($t) $t.Lost } }
    @{ Name = 'host CPU, % of a core'; Better = -1; Floor = 2.0; Get = { param($t) if ($t.Host) { $t.Host.Cpu } } }
    @{ Name = 'host private memory MB'; Better = -1; Floor = 5.0; Get = { param($t) if ($t.Host) { $t.Host.MemoryMb } } }
    @{ Name = 'host GPU encode %'; Better = -1; Floor = 3.0; Get = { param($t) if ($t.Host) { $t.Host.Encode } } }
    @{ Name = 'host GPU 3D %'; Better = -1; Floor = 3.0; Get = { param($t) if ($t.Host) { $t.Host.Gpu3d } } }
)

# The rounds of one variant taken together.
function Join-Totals([object[]]$Parts) {
    $all = New-Totals
    $hosts = @($Parts | Where-Object { $_.Host } | ForEach-Object { $_.Host })
    foreach ($p in $Parts) {
        foreach ($v in $p.Latency) { [void]$all.Latency.Add($v) }
        foreach ($k in 'Misses', 'Seconds', 'Frames', 'Keyframes', 'Bytes', 'DecodeSeconds', 'JitterSeconds', 'JitterFrames', 'Freezes', 'FreezeSeconds', 'Lost') {
            $all[$k] += $p[$k]
        }
        if ($p.Codec) { $all.Codec = $p.Codec }
        # The worst of the rounds: one unconfirmed round spoils the variant.
        if ($p.Switch -gt $all.Switch) { $all.Switch = $p.Switch }
    }
    if ($hosts.Count) {
        $all.Host = @{}
        foreach ($k in 'Cpu', 'MemoryMb', 'Encode', 'Gpu3d') {
            $sum = 0.0
            foreach ($h in $hosts) { $sum += $h[$k] }
            $all.Host[$k] = $sum / $hosts.Count
        }
    }
    return $all
}

# The mean of a variant's figures, round by round. Pooling the clicks instead
# would let one good round stand for both.
function Get-RoundMean([hashtable]$ByRound) {
    return (@($ByRound.Values) | Measure-Object -Average).Average
}

# A setting is worth keeping only if it is clearly ahead of Farview's default in
# one of the two latency figures and not clearly behind in the other, stays level
# on freezes and unanswered clicks, and the host confirmed it. The lead has to
# pass the stricter test: several switches and two figures are several chances
# for one to look ahead by luck.
function Get-Suggestion([hashtable]$Comparison) {
    $joined = $Comparison.Joined
    $parts = $Comparison.Parts
    if (-not $joined.ContainsKey('farview')) { return $null }
    $median = $Metrics[0]
    $tail = $Metrics[1]
    $gains = @{}
    foreach ($name in $Comparison.Variants) {
        if ($name -eq 'farview' -or $name -eq 'tailremote' -or $joined[$name].Switch -ne 1) { continue }
        $delta = @{}
        $wins = 0
        $losses = 0
        foreach ($metric in $median, $tail) {
            $base = Get-ByRound $metric $parts['farview']
            $mine = Get-ByRound $metric $parts[$name]
            $delta[$metric.Name] = (Get-RoundMean $base) - (Get-RoundMean $mine)
            if (Test-Clear $mine $base $metric -Strict) { $wins++ }
            if (Test-Clear $base $mine $metric) { $losses++ }
        }
        if ($wins -and -not $losses -and $joined[$name].Freezes -le $joined['farview'].Freezes -and
            $joined[$name].Misses -le $joined['farview'].Misses + 2) {
            $gains[$name] = $delta[$median.Name] + $delta[$tail.Name]
        }
    }
    if (-not $gains.Count) { return $null }
    return @($gains.Keys | Sort-Object -Property @{ Expression = { $gains[$_] } } -Descending)[0]
}

# One metric's figure for each round of a variant.
function Get-ByRound($Metric, [hashtable]$Rounds) {
    $values = @{}
    foreach ($round in $Rounds.Keys) {
        $value = & $Metric.Get $Rounds[$round]
        if ($null -ne $value) { $values[$round] = $value }
    }
    return $values
}

# Whether A was clearly ahead of B: taken round by round, the mean lead must pass
# the metric's floor and be large against its own standard error (one-sided 95%,
# or 99% where -Strict, Student's t). Under three rounds a busy moment passes for
# a difference.
function Test-Clear([hashtable]$A, [hashtable]$B, $Metric, [switch]$Strict) {
    $leads = @($A.Keys | Where-Object { $B.ContainsKey($_) } | ForEach-Object { ($A[$_] - $B[$_]) * $Metric.Better })
    $n = $leads.Count
    if ($n -lt 3) { return $false }
    $mean = ($leads | Measure-Object -Average).Average
    $squares = 0.0
    foreach ($lead in $leads) { $squares += ($lead - $mean) * ($lead - $mean) }
    $error = [math]::Sqrt($squares / ($n - 1) / $n)
    $quantiles = if ($Strict) { @(6.96, 4.54, 3.75, 3.36, 3.14) } else { @(2.92, 2.35, 2.13, 2.02, 1.94) }
    $t = $quantiles[[math]::Min($n, 7) - 3]
    return $mean -gt [math]::Max([double]$Metric.Floor, $t * $error)
}

# The best variant, if it is clearly ahead of the next; the leading few, if they
# cannot be told apart and each is clearly ahead of the one after them.
function Get-Winner($Metric, [hashtable]$Values, [hashtable]$ByRound) {
    if ($Metric.Better -eq 0) { return '' }
    $ranked = @($Values.Keys | Where-Object { $null -ne $Values[$_] } | Sort-Object -Property @{ Expression = { $Values[$_] * -$Metric.Better } }, @{ Expression = { $_ } })
    if ($ranked.Count -lt 2) { return '' }
    $best = $ranked[0]
    $level = @($best)
    while ($level.Count -lt $ranked.Count -and -not (Test-Clear $ByRound[$best] $ByRound[$ranked[$level.Count]] $Metric)) {
        $level += $ranked[$level.Count]
    }
    if ($level.Count -eq $ranked.Count) {
        if ([math]::Abs($Values[$best] - $Values[$ranked[-1]]) -le $Metric.Floor) { return 'no difference' }
        return 'no clear winner'
    }
    foreach ($name in $level) {
        if (-not (Test-Clear $ByRound[$name] $ByRound[$ranked[$level.Count]] $Metric)) { return 'no clear winner' }
    }
    if ($level.Count -gt 1) { return 'tie: ' + ($level -join ' ') }
    return $best
}

function Get-Comparison([hashtable]$Totals) {
    $present = @($AllVariants | Where-Object { $id = $_.Id; @($Totals.Keys | Where-Object { $_ -like "${id}:*" -and $Totals[$_].Latency.Count }).Count })
    $joined = @{}
    $parts = @{}
    foreach ($v in $present) {
        $rounds = @{}
        foreach ($key in @($Totals.Keys | Where-Object { $_ -like "$($v.Id):*" })) { $rounds[($key -split ':')[1]] = $Totals[$key] }
        $parts[$v.Name] = $rounds
        $joined[$v.Name] = Join-Totals @($rounds.Values)
    }
    $rows = @()
    foreach ($metric in $Metrics) {
        $values = @{}
        $byRound = @{}
        foreach ($v in $present) {
            $values[$v.Name] = & $metric.Get $joined[$v.Name]
            $byRound[$v.Name] = Get-ByRound $metric $parts[$v.Name]
        }
        $row = New-Object Collections.Specialized.OrderedDictionary
        $row['metric'] = $metric.Name
        foreach ($v in $present) {
            $value = $values[$v.Name]
            $row[$v.Name] = if ($null -eq $value) { '-' } else { '{0:0.#}' -f $value }
        }
        $row['winner'] = Get-Winner $metric $values $byRound
        $rows += [pscustomobject]$row
    }
    foreach ($extra in 'codec', 'switches seen by host') {
        $row = New-Object Collections.Specialized.OrderedDictionary
        $row['metric'] = $extra
        foreach ($v in $present) {
            $t = $joined[$v.Name]
            $row[$v.Name] = if ($extra -eq 'codec') { ($t.Codec -replace '^video/', '') }
                            else { @('n/a', 'yes', 'REFUSED', 'NOT SEEN')[$t.Switch] }
        }
        $row['winner'] = ''
        $rows += [pscustomobject]$row
    }
    return @{ Rows = $rows; Variants = @($present | ForEach-Object { $_.Name }); Joined = $joined; Parts = $parts }
}

function Show-Comparison([hashtable]$Comparison) {
    $columns = @('metric') + $Comparison.Variants + @('winner')
    $widths = @{}
    foreach ($c in $columns) {
        $widths[$c] = $c.Length
        foreach ($row in $Comparison.Rows) { $widths[$c] = [math]::Max($widths[$c], ([string]$row.$c).Length) }
    }
    $line = { param($cells) ($columns | ForEach-Object { ([string]$cells.$_).PadRight($widths[$_]) }) -join '  ' }
    $head = New-Object psobject
    foreach ($c in $columns) { $head | Add-Member NoteProperty $c $c }
    Write-Host ''
    Write-Host (& $line $head)
    foreach ($row in $Comparison.Rows) { Write-Host (& $line $row) }
    Write-Host ''
    Write-Host 'A winner in a single row can still be chance, more so on a busy machine. Run twice before relying on one.'
    $joined = $Comparison.Joined
    $few = @($Comparison.Variants | Where-Object { $joined[$_].Latency.Count -lt 30 })
    if ($few.Count) { Write-Warning "Too few clicks to rely on for: $($few -join ', '). Run again." }
    $short = @($Comparison.Variants | Where-Object { $Comparison.Parts[$_].Count -lt 3 }).Count
    if ($short) { Write-Host 'Fewer than three rounds for some variants: no winner can be named for them.' }
    $missing = @($AllVariants | ForEach-Object { $_.Name } | Where-Object { $Comparison.Variants -notcontains $_ })
    if ($missing.Count) { Write-Host "Not measured: $($missing -join ', ')." }
    if (@($Comparison.Variants | Where-Object { $joined[$_].Codec -match '265' }).Count) {
        Write-Host 'The viewer used H.265: gop240 only affects H.264, so it repeats the default here.'
    }
    if ($joined.ContainsKey('farview')) {
        $better = Get-Suggestion $Comparison
        if ($short) { Write-Host 'Suggestion: none. Run again with three rounds or more.' }
        elseif ($better) { Write-Host "Suggestion: on the PC, .\Compare-Farview.ps1 Apply -Variant $better   (then check the picture looks right)" }
        else { Write-Host 'Suggestion: keep the default settings; no switch beat them by more than the noise.' }
    }
}

function Save-Results([hashtable]$Totals, [string]$Path) {
    $out = @{}
    foreach ($key in $Totals.Keys) {
        $t = $Totals[$key]
        $copy = @{}
        foreach ($k in $t.Keys) { $copy[$k] = $t[$k] }
        $copy.Latency = @($t.Latency)
        $out[$key] = $copy
    }
    $out | ConvertTo-Json -Depth 5 | Set-Content -Path $Path -Encoding UTF8
}

function Start-Viewing {
    if (-not $Url) { throw 'Pass -Url, the address you open the PC with.' }
    $executable = Find-Browser
    $userData = Join-Path ([IO.Path]::GetTempPath()) ('farview-compare-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $userData | Out-Null
    $arguments = @("--user-data-dir=`"$userData`"", '--remote-debugging-port=0', '--no-first-run', '--no-default-browser-check',
        '--disable-background-timer-throttling', '--disable-renderer-backgrounding', '--disable-backgrounding-occluded-windows',
        '--window-size=1600,1000') + @($BrowserArguments | Where-Object { $_ }) + @('about:blank')
    $process = Start-Process -FilePath $executable -ArgumentList $arguments -PassThru
    $socket = $null
    $totals = @{}
    try {
        $portFile = Join-Path $userData 'DevToolsActivePort'
        for ($i = 0; $i -lt 100 -and -not (Test-Path $portFile); $i++) { Start-Sleep -Milliseconds 200 }
        if (-not (Test-Path $portFile)) { throw 'The browser did not start its debugging port.' }
        Start-Sleep -Milliseconds 500
        $port = [int](Get-Content $portFile)[0]
        $targets = (Invoke-WebRequest -UseBasicParsing -Uri "http://127.0.0.1:$port/json/list").Content | ConvertFrom-Json
        $page = $targets | Where-Object { $_.type -eq 'page' } | Select-Object -First 1
        $socket = New-Object Net.WebSockets.ClientWebSocket
        $socket.ConnectAsync([uri]$page.webSocketDebuggerUrl, [Threading.CancellationToken]::None).GetAwaiter().GetResult() | Out-Null
        Invoke-Cdp $socket 'Page.enable' @{} | Out-Null
        $probe = Get-Content -Raw -Path (Join-Path $PSScriptRoot 'probe.js')
        Invoke-Cdp $socket 'Page.addScriptToEvaluateOnNewDocument' @{ source = $probe } | Out-Null

        $addresses = @($Url)
        if ($TailRemoteUrl) { $addresses += $TailRemoteUrl }
        $next = 0
        Invoke-Cdp $socket 'Page.navigate' @{ url = $addresses[0] } | Out-Null
        Write-Host 'Waiting for the picture of the target window...'
        $previous = $null
        $label = ''
        $seenAt = Get-Date
        $codeAt = $null
        $finished = 0
        $deadline = (Get-Date).AddMinutes(60)
        while ((Get-Date) -lt $deadline -and $finished -lt 3) {
            Start-Sleep -Milliseconds 1000
            if ($socket.State -ne [Net.WebSockets.WebSocketState]::Open) { throw 'The browser closed.' }
            if ($codeAt -and ((Get-Date) - $codeAt).TotalSeconds -gt 150) {
                Write-Warning 'The host stopped showing the target window; reporting what was measured.'
                break
            }
            $poll = $null
            try {
                $poll = (Invoke-Cdp $socket 'Runtime.evaluate' @{
                        expression = 'window.__compare ? window.__compare.poll() : null'; awaitPromise = $true; returnByValue = $true
                    }).result.value
            } catch { Write-Verbose "poll: $_" }
            if ($poll -and $poll.code) {
                $seenAt = Get-Date
                $codeAt = Get-Date
                Add-Poll $totals $poll $previous
                $previous = $poll
                if ($poll.code.phase -eq 2) { $finished++ }
                elseif ($poll.code.variant -eq $Waiting) {
                    if ($label -ne 'waiting') { Write-Host '  connected; clicking until the host starts'; $label = 'waiting' }
                    $unseen = 0
                    foreach ($key in @($totals.Keys | Where-Object { $_ -like "${Waiting}:*" })) { $unseen += $totals[$key].Misses }
                    if ($unseen -eq 5) { Write-Warning 'Clicks are not changing the picture. Is control from this device allowed?' }
                } elseif ($poll.code.phase -eq 1) {
                    $name = ($AllVariants | Where-Object { $_.Id -eq $poll.code.variant }).Name
                    $now = "round $($poll.code.round): $name"
                    if ($now -ne $label) { Write-Host "  measuring $now"; $label = $now }
                }
            } else {
                if ($poll) { Add-Poll $totals $poll $null }
                $previous = $null
                # The host is being switched, or never connected: load again.
                if (((Get-Date) - $seenAt).TotalSeconds -gt 9) {
                    $next = ($next + 1) % $addresses.Count
                    Invoke-Cdp $socket 'Page.navigate' @{ url = $addresses[$next] } | Out-Null
                    $seenAt = Get-Date
                }
            }
        }
    } finally {
        if ($socket) {
            try { Invoke-Cdp $socket 'Browser.close' @{} | Out-Null } catch { Write-Verbose "close: $_" }
            $socket.Dispose()
        }
        if (-not $process.HasExited) {
            if (-not $process.WaitForExit(5000)) { $process.Kill() }
        }
        # The profile holds the sign-in cookie of the host.
        for ($i = 0; $i -lt 10 -and (Test-Path $userData); $i++) {
            Remove-Item -Recurse -Force $userData -ErrorAction SilentlyContinue
            if (Test-Path $userData) { Start-Sleep -Milliseconds 500 }
        }
        if (Test-Path $userData) { Write-Warning "Delete $userData : it holds your sign-in to the host." }
        if ($totals.Count) {
            Save-Results $totals $Results
            Show-Comparison (Get-Comparison $totals)
            Write-Host "Every number: $Results"
        }
    }
    if (-not @($totals.Keys | Where-Object { $_ -notlike "${Waiting}:*" }).Count) {
        throw 'Nothing was measured: the target window never appeared in the viewer, or the host did not start.'
    }
}

# --- Apply, Reset, Timings ---------------------------------------------------

function Set-Kept([hashtable]$Values) {
    $farview = Get-Product 'Farview' $FarviewDir
    if ($farview.Service -and -not $DryRun -and -not (Test-Admin)) {
        throw 'The host runs as a service: run this from an administrator prompt.'
    }
    $hive = if ($farview.Service) { 'HKLM' } else { 'HKCU' }
    Set-Tuning $hive $Values
    Write-Host 'Done. A connected viewer picks it up within a second.'
}

function Reset-Settings {
    Set-Tuning 'HKCU' @{}
    if ($DryRun -or (Test-Admin)) {
        Set-Tuning 'HKLM' @{}
        if (-not $DryRun) { (Open-Hive 'HKLM').DeleteSubKey($StatePath, $false) }
    } elseif ((Get-Tuning 'HKLM').Count) {
        throw 'Switches are also set in HKLM: run Reset from an administrator prompt.'
    }
    Write-Host 'Encoder switches cleared.'
}

function Show-Timings {
    # Written when a session ends: disconnect the viewer first.
    $logs = @(
        (Join-Path $env:ProgramFiles 'Farview\net.log'),
        (Join-Path $env:LOCALAPPDATA 'Farview\net.log')
    ) | Where-Object { Test-Path $_ }
    if (-not $logs) { throw 'No Farview net.log found. Connect a viewer once, then disconnect.' }
    foreach ($log in $logs) {
        Write-Host "== $log"
        Select-String -Path $log -Pattern 'video session \d+:|encoder switches:' | Select-Object -Last 20 | ForEach-Object { $_.Line }
    }
    Write-Host ''
    Write-Host 'capture to encoder output: capture, colour conversion and encode (TailRemote has the same stages).'
    Write-Host 'host to network process:   what the sandbox adds to each frame.'
    Write-Host 'packetising:               before the pacer and the network (TailRemote has the same stage).'
}

# Dot-sourced, as by test/run.ps1: define the functions and do nothing.
if ($MyInvocation.InvocationName -eq '.') { return }

switch ($Mode) {
    'Host' { Start-Comparison }
    'Controller' { Start-Controller }
    'View' { Start-Viewing }
    'Apply' {
        if (-not $Variant) { throw 'Pass -Variant: farview, vbv500, gop240, speed0 or all.' }
        Set-Kept (@($AllVariants | Where-Object { $_.Name -eq $Variant })[0].Set)
    }
    'Reset' { Reset-Settings }
    'Timings' { Show-Timings }
    default {
        $text = Get-Content -Raw -Path $PSCommandPath
        Write-Host $text.Substring(2, $text.IndexOf('#>') - 2)
    }
}
