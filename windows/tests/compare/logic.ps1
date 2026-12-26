# Tests of Compare-Farview.ps1's arithmetic and log reading. Any PowerShell.
$script = Join-Path $PSScriptRoot '../../diag/Compare-Farview.ps1'
. $script
$failures = 0
function Check($What, $Expected, $Actual) {
    if ("$Expected" -ne "$Actual") {
        Write-Host "FAIL $What : expected '$Expected', got '$Actual'"
        $script:failures++
    }
}

Check 'median of nothing' '' (Get-Percentile @() 50)
Check 'median' 3 (Get-Percentile @(5, 1, 3, 2, 4) 50)
Check '95th of 1..100' 95 (Get-Percentile @(1..100) 95)
Check 'one value' 7 (Get-Percentile @(7) 95)

$order = Get-Order $AllVariants 1
Check 'first round order' 'tailremote,farview,vbv500,gop240,speed0,all' (($order | ForEach-Object { $_.Name }) -join ',')
$order = Get-Order $AllVariants 2
Check 'second round runs backwards' 'all,speed0,gop240,vbv500,farview,tailremote' (($order | ForEach-Object { $_.Name }) -join ',')
Check 'the list itself is not reversed' 'tailremote' $AllVariants[0].Name

$lower = @{ Better = -1; Floor = 3.0 }
$higher = @{ Better = 1; Floor = 2.0 }
# Name the winner from each variant's figures, round by round.
function Winner($Metric, [hashtable]$Rounds) {
    $values = @{}; $byRound = @{}
    foreach ($name in $Rounds.Keys) {
        $byRound[$name] = @{}
        $i = 0
        foreach ($v in @($Rounds[$name])) { $i++; if ($null -ne $v) { $byRound[$name]["$i"] = $v } }
        $values[$name] = Get-RoundMean $byRound[$name]
    }
    return Get-Winner $Metric $values $byRound
}
Check 'lower wins' 'b' (Winner $lower @{ a = 50, 51, 50; b = 40, 41, 40; c = 60, 61, 60 })
Check 'higher wins' 'c' (Winner $higher @{ a = 50, 51, 50; b = 40, 41, 40; c = 60, 61, 60 })
Check 'inside the floor' 'no difference' (Winner $lower @{ a = 41, 41, 41; b = 40, 40, 40 })
Check 'a lead that comes and goes' 'no clear winner' (Winner $lower @{ a = 45, 60, 40; b = 40, 40, 40 })
Check 'rounds that drift together still show the lead' 'b' (Winner $lower @{ a = 50, 70, 90; b = 40, 61, 80 })
Check 'two level ahead of a third' 'tie: b a' (Winner $lower @{ a = 41, 41, 41; b = 40, 40, 40; c = 80, 80, 80 })
Check 'one round names no winner' 'no clear winner' (Winner $lower @{ a = @(80); b = @(53) })
Check 'nor do two' 'no clear winner' (Winner $lower @{ a = 80, 80; b = 53, 53 })
Check 'nothing to compare' '' (Winner $lower @{ a = 41, 41, 41; b = @($null, $null, $null) })
Check 'no direction' '' (Winner @{ Better = 0; Floor = 0 } @{ a = 1, 1, 1; b = 2, 2, 2 })

# Identical variants, with noise of the size seen on a busy machine: how often is
# one named winner of the median latency anyway?
function Get-NamedWinners([int]$Rounds, [int]$Trials, [double]$Faster) {
    $random = New-Object Random 5
    $named = 0
    for ($t = 0; $t -lt $Trials; $t++) {
        $totals = @{}
        foreach ($id in 1..5) {
            foreach ($r in 1..$Rounds) {
                # A round's level moves about 10 ms; an occasional one much more.
                $level = 60 + 20 * ($random.NextDouble() - 0.5)
                if ($random.NextDouble() -lt 0.1) { $level += 25 }
                if ($id -eq 2) { $level -= $Faster }
                $sample = New-Totals
                [void]$sample.Latency.Add($level)
                $sample.Seconds = 20.0; $sample.Switch = 1
                $totals["${id}:$r"] = $sample
            }
        }
        $comparison = Get-Comparison $totals
        $suggestion = Get-Suggestion $comparison
        if ($suggestion -and ($Faster -eq 0 -or $suggestion -eq 'vbv500')) { $script:suggested++ }
        $winner = $comparison.Rows[0].winner
        if ($Faster -gt 0) { if ($winner -eq 'vbv500') { $named++ } }
        elseif ($winner -and $winner -notin 'no difference', 'no clear winner') { $named++ }
    }
    return 100.0 * $named / $Trials
}
foreach ($rounds in 1, 2, 3, 4, 6) {
    $script:suggested = 0
    $rate = Get-NamedWinners $rounds 300 0
    Write-Host ('identical variants, {0} round(s): a winner or a leading tie named in {1:0.0}% of runs' -f $rounds, $rate)
    if ($rounds -lt 3) { Check "$rounds round(s) never name one" 0 $rate }
    if ($rounds -ge 3) {
        Check "$rounds rounds rarely do" True ($rate -lt 10)
        Check "$rounds rounds rarely suggest a setting" True ($script:suggested / 3.0 -lt 8)
    }
    Write-Host ('identical variants, {0} round(s): a setting is suggested in {1:0.0}% of runs' -f $rounds, ($script:suggested / 3.0))
}
$detected = @{}
foreach ($faster in 10, 20) {
    foreach ($rounds in 3, 4, 6) {
        $script:suggested = 0
        $detected["$faster/$rounds"] = Get-NamedWinners $rounds 300 $faster
        Write-Host ('one variant {0} ms faster, {1} rounds: it is named in {2:0.0}% of runs, suggested in {3:0.0}%' -f $faster, $rounds, $detected["$faster/$rounds"], ($script:suggested / 3.0))
    }
}
Check 'more rounds find more' True ($detected['20/6'] -gt $detected['20/3'])

# Totals as View collects them: three rounds of three variants.
function Make($Latencies, $Switch, $Cpu) {
    $t = New-Totals
    foreach ($v in $Latencies) { [void]$t.Latency.Add([double]$v) }
    $t.Seconds = 20.0; $t.Frames = 1200; $t.Keyframes = 5; $t.Bytes = 20e6; $t.Switch = $Switch
    $t.JitterSeconds = 12.0; $t.JitterFrames = 1200; $t.DecodeSeconds = 2.4; $t.Codec = 'video/H264'
    $t.Host = @{ Cpu = $Cpu; MemoryMb = 100; Encode = 20; Gpu3d = 5 }
    return $t
}
$totals = @{
    '0:1' = Make (@(90) * 40) 0 20; '0:2' = Make (@(92) * 40) 0 22; '0:3' = Make (@(91) * 40) 0 21
    '1:1' = Make (@(70) * 40) 1 12; '1:2' = Make (@(72) * 40) 1 12; '1:3' = Make (@(71) * 40) 1 12
    '2:1' = Make (@(50) * 40) 1 12; '2:2' = Make (@(52) * 40) 1 12; '2:3' = Make (@(51) * 40) 1 12
    '15:1' = Make (@(999) * 4) 0 0
}
$c = Get-Comparison $totals
Check 'variants in the table' 'tailremote,farview,vbv500' ($c.Variants -join ',')
$median = $c.Rows | Where-Object { $_.metric -eq 'click to picture, median ms' }
Check 'median row' '91,71,51 vbv500' "$($median.tailremote),$($median.farview),$($median.vbv500) $($median.winner)"
$cpu = $c.Rows | Where-Object { $_.metric -eq 'host CPU, % of a core' }
Check 'CPU is a tie ahead of TailRemote' 'tie: farview vbv500' $cpu.winner
Check 'suggestion' 'vbv500' (Get-Suggestion $c)
Show-Comparison $c

$totals['2:1'].Switch = 3
Check 'a switch the host never confirmed is not suggested' '' (Get-Suggestion (Get-Comparison $totals))
$totals['2:1'].Switch = 1
$totals['2:1'].Freezes = 3
Check 'a variant that freezes more is not suggested' '' (Get-Suggestion (Get-Comparison $totals))
$totals['2:1'].Freezes = 0
$totals['2:2'] = Make (@(69) * 40) 1 12
Check 'rounds that disagree by more than the gain' '' (Get-Suggestion (Get-Comparison $totals))
$totals['2:2'] = Make (@(52) * 40) 1 12
$twoRounds = @{}
foreach ($key in '1:1', '1:2', '2:1', '2:2') { $twoRounds[$key] = $totals[$key] }
Check 'two rounds suggest nothing' '' (Get-Suggestion (Get-Comparison $twoRounds))

# One poll after another.
$poll = {
    param($now, $frames, $phase, $variant)
    [pscustomobject]@{
        now = $now; events = @([pscustomobject]@{ variant = $variant; round = 1; ms = 40.0 }, [pscustomobject]@{ variant = $variant; round = 1; ms = -1 })
        code = [pscustomobject]@{ variant = $variant; phase = $phase; round = 1; switchState = 1; lastValid = 1; lastVariant = 0
            lastRound = 1; cpuTenths = 123; memoryMb = 80; gpuEncodePct = 9; gpu3dPct = 3 }
        stats = [pscustomobject]@{ connection = 0; frames = $frames; keyframes = 1; bytes = 1000 * $frames; decodeSeconds = 0.0
            jitterSeconds = 0.0; jitterFrames = 0; freezes = 0; freezeSeconds = 0.0; lost = 0; codec = 'video/H264' }
    }
}
$seen = @{}
$first = & $poll 1000 100 1 2
Add-Poll $seen $first $null
Add-Poll $seen (& $poll 2000 160 1 2) $first
Check 'frames between two polls' 60 $seen['2:1'].Frames
Check 'seconds between two polls' 1 $seen['2:1'].Seconds
Check 'clicks and misses' '2 2' "$($seen['2:1'].Latency.Count) $($seen['2:1'].Misses)"
Check 'host figures go to the variant before' '12.3 80' "$($seen['0:1'].Host.Cpu) $($seen['0:1'].Host.MemoryMb)"

# The host's confirmation from net.log.
$log = Join-Path ([IO.Path]::GetTempPath()) "compare-test-$PID.log"
@(
    '2026-12-25T10:00:00Z [1] encoder switches: codec=h264 vbv=500 gop=default speed=default refused=0 (X)'
    '2026-12-25T10:05:00Z [1] something else'
    '2026-12-25T10:05:01Z [1] encoder switches: codec=h265 vbv=default gop=n/a speed=0 refused=0 (X)'
) | Set-Content $log
$at = { param($t) [datetime]::Parse("2026-12-25T$t", [Globalization.CultureInfo]::InvariantCulture, [Globalization.DateTimeStyles]::AdjustToUniversal) }
Check 'newest line confirms' 1 (Test-SwitchLog (& $at '10:05:00Z') @{ QualityVsSpeed = 0 } @($log))
Check 'H.265 has no H.264 interval to confirm' 1 (Test-SwitchLog (& $at '10:05:00Z') @{ QualityVsSpeed = 0; H264KeyframeSeconds = 240 } @($log))
Check 'newest line says something else' 3 (Test-SwitchLog (& $at '09:00:00Z') @{ VbvMilliseconds = 500 } @($log))
Check 'nothing since the switch' 3 (Test-SwitchLog (& $at '11:00:00Z') @{} @($log))
'2026-12-25T10:06:00Z [1] encoder switches: codec=h264 vbv=500 gop=default speed=default refused=1 (X)' | Add-Content $log
Check 'refused' 2 (Test-SwitchLog (& $at '10:05:30Z') @{ VbvMilliseconds = 500 } @($log))
Remove-Item $log

if ($failures) { Write-Host "$failures failures"; exit 1 }
Write-Host 'logic tests passed'
