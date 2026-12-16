<#
.SYNOPSIS
    Measures tidy.exe at idle: startup time, CPU, memory, handles and threads.

.DESCRIPTION
    Starts tidy.exe --portable from a temp folder, waits for its "ready:" log line,
    lets it settle, then samples CPU time over -Seconds with no file activity.
    SPEC.md section 8 asks for 10 minutes (-Seconds 600) for the report numbers;
    CI uses a shorter window as a regression check.

    -OpenSettings opens the settings window first (the tray menu's "Settings"
    command, posted to Tidy's hidden window) and measures with it open; at the end
    it closes the window and reports memory once more (FR-U3: back to baseline).

    "Private working set" is the figure Task Manager shows as "Memory"; it is read
    from the Win32_PerfFormattedData_PerfProc_Process class, which (unlike
    Get-Counter paths) does not depend on the Windows display language.

.EXAMPLE
    .\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600
.EXAMPLE
    .\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600 -OpenSettings
#>
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [int]$Seconds = 60,
    [int]$SettleSeconds = 5,
    [switch]$OpenSettings
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'TidyTest.psm1') -Force

if (Test-TidyRunningInSession) { throw 'Close the running tidy.exe first; measurements need a fresh instance.' }

function Get-PrivateWorkingSet([int]$ProcessId) {
    $perf = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess=$ProcessId"
    if ($null -eq $perf) { return $null }
    return [int64]$perf.WorkingSetPrivate
}

function Find-SettingsWindow([System.Diagnostics.Process]$Process, [int]$TimeoutSec) {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSec)
    do {
        $hwnd = [TidyNative]::FindWindowW([NullString]::Value, 'Tidy Settings')
        if ($hwnd -ne [IntPtr]::Zero) {
            [uint32]$owner = 0
            $null = [TidyNative]::GetWindowThreadProcessId($hwnd, [ref]$owner)
            if ($owner -eq $Process.Id) { return $hwnd }
        }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    return [IntPtr]::Zero
}

$cyclesPerMs = Get-CyclesPerMillisecond   # before Tidy starts, on an idle machine
$exeItem = Get-Item -LiteralPath $Exe
$sandbox = New-TidySandbox -Exe $exeItem.FullName -Configured
$process = $null
try {
    $process = Start-Tidy -Exe $sandbox.Exe
    $ready = Wait-TidyLog -Path $sandbox.Log -Text 'ready:' -TimeoutSec 15
    $startupUs = $null
    if ($ready -match 'startup_us=(\d+)') { $startupUs = [int64]$Matches[1] }

    $sheet = [IntPtr]::Zero
    if ($OpenSettings) {
        $hidden = Get-TidyWindow -Process $process
        if ($hidden -eq [IntPtr]::Zero) { throw 'Tidy window not found' }
        $WM_COMMAND = 0x0111
        $IDM_SETTINGS = 40008
        $null = [TidyNative]::PostMessageW($hidden, $WM_COMMAND, [IntPtr]$IDM_SETTINGS, [IntPtr]::Zero)
        $sheet = Find-SettingsWindow -Process $process -TimeoutSec 10
        if ($sheet -eq [IntPtr]::Zero) { throw 'the settings window did not open' }
    }

    Start-Sleep -Seconds $SettleSeconds
    $process.Refresh()
    $threadsStart = $process.Threads.Count
    $handlesStart = $process.HandleCount
    $cpuStart = $process.TotalProcessorTime
    $threadsBefore = Get-TidyThreadCycles -Process $process
    $cyclesStart = Get-TidyCycles -Process $process
    $clock = [System.Diagnostics.Stopwatch]::StartNew()

    Start-Sleep -Seconds $Seconds

    $cyclesEnd = Get-TidyCycles -Process $process
    $threadsAfter = Get-TidyThreadCycles -Process $process
    $process.Refresh()
    $clock.Stop()
    $cpuUsed = $process.TotalProcessorTime - $cpuStart
    $cyclesUsed = $cyclesEnd - $cyclesStart
    $cpuPercent = 100.0 * $cpuUsed.TotalMilliseconds / $clock.Elapsed.TotalMilliseconds
    $privateWs = Get-PrivateWorkingSet -ProcessId $process.Id
    $privateAfterClose = $null
    if ($OpenSettings) {
        $WM_CLOSE = 0x0010
        $null = [TidyNative]::PostMessageW($sheet, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
        $deadline = [DateTime]::UtcNow.AddSeconds(10)
        while ((Find-SettingsWindow -Process $process -TimeoutSec 0) -ne [IntPtr]::Zero -and [DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds 100
        }
        Start-Sleep -Seconds 2   # the performance counters refresh about once a second
        $privateAfterClose = Get-PrivateWorkingSet -ProcessId $process.Id
    }

    $startupText = 'n/a'
    if ($null -ne $startupUs) { $startupText = '{0:N1} ms' -f ($startupUs / 1000.0) }
    $privateWsText = 'n/a'
    if ($null -ne $privateWs) { $privateWsText = '{0:N0} KB' -f ($privateWs / 1KB) }

    $windowText = 'hidden (tray only)'
    if ($OpenSettings) { $windowText = 'settings window open' }
    $rows = [ordered]@{
        'Window'                     = $windowText
        'Executable size'            = '{0:N0} bytes ({1:N1} KB)' -f $exeItem.Length, ($exeItem.Length / 1KB)
        'Startup to ready'           = $startupText
        'Idle window'                = '{0:N0} s (after {1} s settle)' -f $clock.Elapsed.TotalSeconds, $SettleSeconds
        'CPU cycles used in window'  = '{0:N0} (= {1:N3} ms of CPU at {2:N0} cycles/ms; {3:N5} % of one core)' -f $cyclesUsed, ($cyclesUsed / $cyclesPerMs), $cyclesPerMs, (100.0 * $cyclesUsed / $cyclesPerMs / $clock.Elapsed.TotalMilliseconds)
        'CPU time used in window'    = '{0:N1} ms (tick-sampled)' -f $cpuUsed.TotalMilliseconds
        'Average CPU (one core)'     = '{0:N3} %' -f $cpuPercent
        'Private working set'        = $privateWsText
        'Working set (incl. shared)' = '{0:N0} KB' -f ($process.WorkingSet64 / 1KB)
        'Private bytes (commit)'     = '{0:N0} KB' -f ($process.PrivateMemorySize64 / 1KB)
        'Handles (start / end)'      = '{0} / {1}' -f $handlesStart, $process.HandleCount
        'Threads (start / end)'      = '{0} / {1}' -f $threadsStart, $process.Threads.Count
    }
    if ($null -ne $privateAfterClose) {
        $rows['Private working set after closing the window'] = '{0:N0} KB' -f ($privateAfterClose / 1KB)
    }

    $lines = @('| Metric | Value |', '|---|---|')
    foreach ($key in $rows.Keys) { $lines += "| $key | $($rows[$key]) |" }
    $lines += ''
    $lines += "Raw ready line: ``$ready``"

    # Per-thread view: which thread used the cycles, and which threads came or went.
    # Threads that exited during the window are counted up to their last sample.
    $lines += ''
    $lines += '| Thread | Name | Start address | Cycles in window | Present |'
    $lines += '|---|---|---|---|---|'
    $ids = @($threadsBefore.Keys) + @($threadsAfter.Keys) | Sort-Object -Unique
    foreach ($id in $ids) {
        $before = $threadsBefore[$id]
        $after = $threadsAfter[$id]
        $name = ''
        $start = ''
        if ($null -ne $after) { $name = $after.Name; $start = $after.Start } else { $name = $before.Name; $start = $before.Start }
        if (-not $name) { $name = '(unnamed)' }
        if (-not $start) { $start = '?' }
        if ($null -ne $before -and $null -ne $after) {
            $delta = '{0:N0}' -f ($after.Cycles - $before.Cycles); $present = 'start and end'
        } elseif ($null -ne $after) {
            $delta = '{0:N0}' -f $after.Cycles; $present = 'end only'
        } else {
            $delta = 'n/a (exited)'; $present = 'start only'
        }
        $lines += "| $id | $name | $start | $delta | $present |"
    }
    $table = $lines -join "`n"
    Write-Host $table
    if ($env:GITHUB_STEP_SUMMARY) {
        Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "### Idle measurement ($windowText)`n`n$table`n"
    }

    Stop-Tidy -Process $process -TimeoutSec 10
} finally {
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
