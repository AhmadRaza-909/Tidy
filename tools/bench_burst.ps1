<#
.SYNOPSIS
    SPEC.md section 8/10: burst of 1,000 files and event-to-move latency (p50/p95/p99)
    with the real tidy.exe.

.DESCRIPTION
    Runs tidy.exe --portable --headless with a rule that moves *.txt from <sandbox>\in
    to <sandbox>\out and the default 1.5 s quiet period. Creates -Files small files as
    fast as possible, waits until all are moved, then reads:
      - event_to_move_ms from each "moved" log line (last event -> move done),
      - Tidy's CPU time during the burst (vs wall time, one core), from the exact
        cycle counters converted with a calibration spin; the tick-sampled
        TotalProcessorTime is shown too and under-counts timer-driven work
        (docs/OS_CONCEPTS.md section 17),
      - peak private bytes and private working set growth.

    -IntervalMs > 0 creates the files one at a time with that gap instead, so each
    file's latency shows Tidy's own overhead rather than its place in a queue.
#>
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [int]$Files = 1000,
    [int]$QuietMs = 1500,
    [int]$IntervalMs = 0,
    [string[]]$TidyArgs = @()   # extra tidy.exe arguments, e.g. --no-throttle for an A/B run
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'TidyTest.psm1') -Force

function Percentile([double[]]$Values, [double]$P) {
    if ($Values.Count -eq 0) { return 0 }
    $sorted = $Values | Sort-Object
    $index = [Math]::Min($sorted.Count - 1, [int][Math]::Floor($P * ($sorted.Count - 1) + 0.5))
    return $sorted[$index]
}

function Get-PrivateWorkingSetKB([int]$ProcessId) {
    $perf = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess=$ProcessId"
    return [int64]($perf.WorkingSetPrivate / 1KB)
}

$cyclesPerMs = Get-CyclesPerMillisecond
$sandbox = New-TidySandbox -Exe $Exe
$process = $null
try {
    $in = Join-Path $sandbox.Dir 'in'
    $out = Join-Path $sandbox.Dir 'out'
    New-Item -ItemType Directory -Path $in | Out-Null
    $config = @{
        version = 1; setupComplete = $true; quietPeriodMs = $QuietMs; cleanup = @()
        folders = @(@{ path = $in; enabled = $true })
        rules = @(@{ name = 'Text'; extensions = @('txt'); destination = $out })
    } | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText((Join-Path $sandbox.Dir 'config.json'), $config, (New-Object System.Text.UTF8Encoding($false)))

    $process = Start-Tidy -Exe $sandbox.Exe -Arguments (@('--portable', '--headless') + $TidyArgs)
    $null = Wait-TidyLog -Path $sandbox.Log -Text 'watching 1 folder(s)' -TimeoutSec 15
    Start-Sleep -Seconds 3
    $process.Refresh()
    $baselineWs = Get-PrivateWorkingSetKB $process.Id
    $baselinePrivate = $process.PrivateMemorySize64
    $cpu0 = $process.TotalProcessorTime
    $user0 = $process.UserProcessorTime
    $kernel0 = $process.PrivilegedProcessorTime
    $threads0 = Get-TidyThreadCycles -Process $process
    $cycles0 = Get-TidyCycles -Process $process
    $clock = [System.Diagnostics.Stopwatch]::StartNew()

    for ($i = 0; $i -lt $Files; $i++) {
        [System.IO.File]::WriteAllText((Join-Path $in ("burst-{0:D5}.txt" -f $i)), 'burst')
        if ($IntervalMs -gt 0) { Start-Sleep -Milliseconds $IntervalMs }
    }
    $created = $clock.Elapsed.TotalMilliseconds

    $peakPrivate = $baselinePrivate
    $peakWs = $baselineWs
    $deadline = [DateTime]::UtcNow.AddSeconds(120 + $Files * $IntervalMs / 1000)
    $moved = 0
    while ([DateTime]::UtcNow -lt $deadline) {
        $process.Refresh()
        $peakPrivate = [Math]::Max($peakPrivate, $process.PrivateMemorySize64)
        if ([System.IO.Directory]::Exists($out)) { $moved = @([System.IO.Directory]::GetFiles($out)).Count }
        if ($moved -ge $Files) { break }
        Start-Sleep -Milliseconds 100
    }
    $wallMs = $clock.Elapsed.TotalMilliseconds
    $process.Refresh()
    $cpuMs = ($process.TotalProcessorTime - $cpu0).TotalMilliseconds
    $userMs = ($process.UserProcessorTime - $user0).TotalMilliseconds
    $kernelMs = ($process.PrivilegedProcessorTime - $kernel0).TotalMilliseconds
    $cycles1 = Get-TidyCycles -Process $process
    $threads1 = Get-TidyThreadCycles -Process $process
    $peakWs = [Math]::Max($peakWs, (Get-PrivateWorkingSetKB $process.Id))

    Start-Sleep -Milliseconds 500
    Stop-Tidy -Process $process -TimeoutSec 20   # writes the session summary line
    $latencies = @()
    $moveMs = @()
    $overflows = 0
    $session = ''
    foreach ($line in ((Read-SharedText -Path $sandbox.Log) -split "`r?`n")) {
        if ($line -match 'event_to_move_ms=(\d+)') { $latencies += [double]$Matches[1] }
        if ($line -match '\] (rename|copy\+delete) ([\d.]+) ms') { $moveMs += [double]$Matches[2] }
        if ($line.Contains('change buffer overflowed')) { $overflows++ }
        if ($line -match '\[engine\] (session: .*)$') { $session = $Matches[1] }
    }
    $remaining = @([System.IO.Directory]::GetFiles($in)).Count

    # Which thread used the CPU (exact cycle counts; threads that came and went
    # during the burst are not listed).
    $totalCycles = [double]($cycles1 - $cycles0)
    $threadLines = @('| Thread | Start address | Cycles | Share |', '|---|---|---|---|')
    foreach ($id in ($threads1.Keys | Sort-Object)) {
        $t = $threads1[$id]
        $delta = $t.Cycles
        if ($threads0.ContainsKey($id)) { $delta = $t.Cycles - $threads0[$id].Cycles }
        $label = $t.Name
        if (-not $label) { $label = "$id" }
        $share = 0.0
        if ($totalCycles -gt 0) { $share = 100.0 * $delta / $totalCycles }
        $threadLines += ('| {0} | {1} | {2:N0} | {3:N1} % |' -f $label, $t.Start, $delta, $share)
    }

    $activeMs = [Math]::Max(1.0, $wallMs - $QuietMs)  # Tidy has nothing to do during the quiet period
    $cycleCpuMs = $totalCycles / $cyclesPerMs
    $rows = [ordered]@{
        'Files created / moved / left in source' = "$Files / $moved / $remaining"
        'Creation took' = '{0:N0} ms' -f $created
        'First file created to last file moved' = '{0:N0} ms (includes the {1} ms quiet period)' -f $wallMs, $QuietMs
        'event_to_move p50 / p95 / p99' = '{0} / {1} / {2} ms (quiet period {3} ms)' -f (Percentile $latencies 0.5), (Percentile $latencies 0.95), (Percentile $latencies 0.99), $QuietMs
        'Overhead beyond the quiet period, p50 / p99' = '{0} / {1} ms (target <= 50 ms)' -f ((Percentile $latencies 0.5) - $QuietMs), ((Percentile $latencies 0.99) - $QuietMs)
        'Tidy CPU time during the burst (cycle counters)' = '{0:N0} ms ({1:N0} cycles at {2:N0} cycles/ms)' -f $cycleCpuMs, $totalCycles, $cyclesPerMs
        'Tidy CPU time, tick-sampled (TotalProcessorTime)' = '{0:N0} ms (user {1:N0} ms, kernel {2:N0} ms)' -f $cpuMs, $userMs, $kernelMs
        'Tidy CPU, one core, over the whole burst' = '{0:N1} %' -f (100.0 * $cycleCpuMs / $wallMs)
        'Tidy CPU, one core, while it had work (wall minus quiet period)' = '{0:N1} % (target < 15 %)' -f (100.0 * $cycleCpuMs / $activeMs)
        'Private bytes growth (peak)' = '{0:N0} KB (target <= 10 MB)' -f (($peakPrivate - $baselinePrivate) / 1KB)
        'Private working set before / after' = '{0:N0} KB / {1:N0} KB' -f $baselineWs, $peakWs
        'Move call (mover only) p50 / p95' = '{0} / {1} ms' -f (Percentile $moveMs 0.5), (Percentile $moveMs 0.95)
        'Change-buffer overflows (rescans)' = "$overflows"
        'Engine session line' = $session
    }
    $lines = @('| Metric | Value |', '|---|---|')
    foreach ($k in $rows.Keys) { $lines += "| $k | $($rows[$k]) |" }
    $table = ($lines -join "`n") + "`n`n" + ($threadLines -join "`n")
    Write-Host $table
    $title = "Burst of $Files files"
    if ($IntervalMs -gt 0) { $title = "$Files files, one every $IntervalMs ms" }
    if ($TidyArgs.Count -gt 0) { $title += " (tidy.exe $($TidyArgs -join ' '))" }
    Write-Host "## $title"
    if ($env:GITHUB_STEP_SUMMARY) { Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "### $title`n`n$table`n" }
} finally {
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
