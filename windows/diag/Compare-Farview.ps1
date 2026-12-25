<#
Compares the Farview host with TailRemote on this PC, and shows Farview's own
per-stage timings. Windows PowerShell 5.1 or later; no administrator rights
needed, except that Measure wants an elevated prompt when the host runs as a
service.

  .\Compare-Farview.ps1 Clock                  a millisecond clock and moving bar to stream
  .\Compare-Farview.ps1 Measure -Label farview what the host's processes use while you watch
  .\Compare-Farview.ps1 Report                 the runs side by side
  .\Compare-Farview.ps1 Timings                Farview's per-stage timings from its log

Run one host at a time (quit the other): connect a viewer with the same window
size, codec, frame rate and bitrate limit, start Clock, then Measure.
#>
param(
    [ValidateSet('Measure', 'Report', 'Clock', 'Timings')]
    [string]$Mode = 'Report',
    [string]$Label = 'farview',
    [int]$Seconds = 60,
    [string]$Results
)
$ErrorActionPreference = 'Stop'
# Not a parameter default: Windows PowerShell 5.1 can leave $PSScriptRoot empty there.
if (-not $Results) { $Results = Join-Path $PSScriptRoot 'compare-results.csv' }

function Get-HostProcesses {
    # TailRemote, Farview and Farview's network process, whichever are running.
    Get-Process | Where-Object { $_.ProcessName -match '^(TailRemote|Farview|FarviewNet)$' }
}

function Get-GpuUse([int[]]$Ids) {
    # Percent of each GPU engine type used by those processes. The counter names
    # are translated on non-English Windows; then this reports nothing.
    $use = @{}
    try {
        $samples = (Get-Counter '\GPU Engine(*)\Utilization Percentage' -ErrorAction Stop).CounterSamples
    } catch {
        return $null
    }
    foreach ($s in $samples) {
        if ($s.InstanceName -match '^pid_(\d+)_.*engtype_(.+)$' -and ($Ids -contains [int]$Matches[1])) {
            $type = $Matches[2].ToLower() -replace '[^a-z0-9]', ''
            $use[$type] = $use[$type] + $s.CookedValue
        }
    }
    return $use
}

function Measure-Host {
    $found = @(Get-HostProcesses)
    if ($found.Count -eq 0) { throw 'Neither TailRemote nor Farview is running.' }
    $names = ($found | ForEach-Object { '{0}({1})' -f $_.ProcessName, $_.Id }) -join ', '
    if (($found.ProcessName -contains 'TailRemote') -and ($found.ProcessName -match '^Farview')) {
        throw "Both hosts are running ($names). Quit one, so that they do not share the GPU."
    }
    Write-Host "Measuring $names for $Seconds s as '$Label'. Keep the viewer connected and the screen moving."
    $ids = @($found.Id)
    $before = @{}
    foreach ($p in $found) {
        # Another account's processes (the service) need an elevated prompt.
        if ($null -eq $p.TotalProcessorTime) { throw "Cannot read $($p.ProcessName): run this as administrator." }
        $before[$p.Id] = $p.TotalProcessorTime.TotalSeconds
    }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $memory = @()
    $gpu = @()
    while ($clock.Elapsed.TotalSeconds -lt $Seconds) {
        Start-Sleep -Milliseconds 500
        $now = @(Get-Process -Id $ids -ErrorAction SilentlyContinue)
        if ($now.Count -ne $ids.Count) { throw 'A host process exited during the run.' }
        $memory += ($now | Measure-Object PrivateMemorySize64 -Sum).Sum
        $sample = Get-GpuUse $ids
        if ($null -ne $sample) { $gpu += $sample }
    }
    $elapsed = $clock.Elapsed.TotalSeconds
    $cpu = 0.0
    $handles = 0
    $threads = 0
    foreach ($p in @(Get-Process -Id $ids)) {
        $cpu += $p.TotalProcessorTime.TotalSeconds - $before[$p.Id]
        $handles += $p.HandleCount
        $threads += $p.Threads.Count
    }
    function Average($type) {
        if ($gpu.Count -eq 0) { return '' }
        $sum = 0.0
        foreach ($g in $gpu) { $sum += [double]$g[$type] }
        return [math]::Round($sum / $gpu.Count, 2)
    }
    $row = [pscustomobject]@{
        When          = (Get-Date).ToString('s')
        Label         = $Label
        Processes     = $names
        Seconds       = [math]::Round($elapsed)
        CpuPctOfCore  = [math]::Round(100 * $cpu / $elapsed, 2)
        PrivateMB     = [math]::Round((($memory | Measure-Object -Average).Average) / 1MB, 1)
        Handles       = $handles
        Threads       = $threads
        Gpu3DPct      = Average '3d'
        GpuEncodePct  = Average 'videoencode'
        GpuCopyPct    = Average 'copy'
    }
    $row | Export-Csv -Path $Results -Append -NoTypeInformation
    $row | Format-List
    Write-Host "Added to $Results"
}

function Show-Report {
    if (-not (Test-Path $Results)) { throw "No results yet: run Measure first ($Results)." }
    $rows = Import-Csv $Results
    $rows | Format-Table Label, When, Seconds, CpuPctOfCore, PrivateMB, Handles, Threads, Gpu3DPct, GpuEncodePct, GpuCopyPct -AutoSize
    Write-Host 'Average per label:'
    $rows | Group-Object Label | ForEach-Object {
        $g = $_.Group
        [pscustomobject]@{
            Label        = $_.Name
            Runs         = $_.Count
            CpuPctOfCore = [math]::Round(($g | Measure-Object CpuPctOfCore -Average).Average, 2)
            PrivateMB    = [math]::Round(($g | Measure-Object PrivateMB -Average).Average, 1)
        }
    } | Format-Table -AutoSize
}

function Show-Clock {
    Add-Type -AssemblyName System.Windows.Forms, System.Drawing
    $form = New-Object Windows.Forms.Form
    $form.Text = 'Latency clock (close to stop)'
    $form.ClientSize = New-Object Drawing.Size(900, 320)
    $form.TopMost = $true
    $form.GetType().GetProperty('DoubleBuffered', [Reflection.BindingFlags]'Instance,NonPublic').SetValue($form, $true, $null)
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $font = New-Object Drawing.Font('Consolas', 96, [Drawing.FontStyle]::Bold)
    $form.Add_Paint({
        param($sender, $e)
        $ms = $watch.ElapsedMilliseconds
        $e.Graphics.Clear([Drawing.Color]::Black)
        $e.Graphics.DrawString(('{0:000000}' -f ($ms % 1000000)), $font, [Drawing.Brushes]::White, 40, 40)
        $x = [int](($ms % 2000) * $form.ClientSize.Width / 2000)
        $e.Graphics.FillRectangle([Drawing.Brushes]::Lime, $x, 240, 60, 60)
    })
    $form.Show()
    Write-Host 'Put this screen and the viewer''s screen side by side and photograph both clocks.'
    Write-Host 'The difference between the numbers is the glass-to-glass latency. One photo is only good to'
    Write-Host 'about a refresh or two, so take twenty and average.'
    while ($form.Visible) {
        $form.Invalidate()
        [Windows.Forms.Application]::DoEvents()
        Start-Sleep -Milliseconds 4
    }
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
        Select-String -Path $log -Pattern 'video session \d+:' | Select-Object -Last 12 | ForEach-Object { $_.Line }
    }
    Write-Host ''
    Write-Host 'capture to encoder output: capture, colour conversion and encode (TailRemote has the same stages).'
    Write-Host 'host to network process:   what the sandbox adds to each frame.'
    Write-Host 'packetising:               before the pacer and the network (TailRemote has the same stage).'
}

switch ($Mode) {
    'Measure' { Measure-Host }
    'Report' { Show-Report }
    'Clock' { Show-Clock }
    'Timings' { Show-Timings }
}
