<#
.SYNOPSIS
    Measures tidy.exe at idle: startup time, CPU, memory, handles and threads.

.DESCRIPTION
    Starts tidy.exe --portable from a temp folder, waits for its "ready:" log line,
    lets it settle, then samples CPU time over -Seconds with no file activity.
    SPEC.md section 8 asks for 10 minutes (-Seconds 600) for the report numbers;
    CI uses a shorter window as a regression check.

    "Private working set" is the figure Task Manager shows as "Memory"; it is read
    from the Win32_PerfFormattedData_PerfProc_Process class, which (unlike
    Get-Counter paths) does not depend on the Windows display language.

.EXAMPLE
    .\tools\measure_idle.ps1 -Exe build\release\bin\tidy.exe -Seconds 600
#>
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [int]$Seconds = 60,
    [int]$SettleSeconds = 5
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

$exeItem = Get-Item -LiteralPath $Exe
$sandbox = New-TidySandbox -Exe $exeItem.FullName -Configured
$process = $null
try {
    $process = Start-Tidy -Exe $sandbox.Exe
    $ready = Wait-TidyLog -Path $sandbox.Log -Text 'ready:' -TimeoutSec 15
    $startupUs = $null
    if ($ready -match 'startup_us=(\d+)') { $startupUs = [int64]$Matches[1] }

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

    $startupText = 'n/a'
    if ($null -ne $startupUs) { $startupText = '{0:N1} ms' -f ($startupUs / 1000.0) }
    $privateWsText = 'n/a'
    if ($null -ne $privateWs) { $privateWsText = '{0:N0} KB' -f ($privateWs / 1KB) }

    $rows = [ordered]@{
        'Executable size'            = '{0:N0} bytes ({1:N1} KB)' -f $exeItem.Length, ($exeItem.Length / 1KB)
        'Startup to ready'           = $startupText
        'Idle window'                = '{0:N0} s (after {1} s settle)' -f $clock.Elapsed.TotalSeconds, $SettleSeconds
        'CPU cycles used in window'  = '{0:N0}' -f $cyclesUsed
        'CPU time used in window'    = '{0:N1} ms (tick-sampled)' -f $cpuUsed.TotalMilliseconds
        'Average CPU (one core)'     = '{0:N3} %' -f $cpuPercent
        'Private working set'        = $privateWsText
        'Working set (incl. shared)' = '{0:N0} KB' -f ($process.WorkingSet64 / 1KB)
        'Private bytes (commit)'     = '{0:N0} KB' -f ($process.PrivateMemorySize64 / 1KB)
        'Handles (start / end)'      = '{0} / {1}' -f $handlesStart, $process.HandleCount
        'Threads (start / end)'      = '{0} / {1}' -f $threadsStart, $process.Threads.Count
    }

    $lines = @('| Metric | Value |', '|---|---|')
    foreach ($key in $rows.Keys) { $lines += "| $key | $($rows[$key]) |" }
    $lines += ''
    $lines += "Raw ready line: ``$ready``"

    # Per-thread view: which thread used the cycles, and which threads came or went.
    # Threads that exited during the window are counted up to their last sample.
    $lines += ''
    $lines += '| Thread | Name | Cycles in window | Present |'
    $lines += '|---|---|---|---|'
    $ids = @($threadsBefore.Keys) + @($threadsAfter.Keys) | Sort-Object -Unique
    foreach ($id in $ids) {
        $before = $threadsBefore[$id]
        $after = $threadsAfter[$id]
        $name = ''
        if ($null -ne $after) { $name = $after.Name } else { $name = $before.Name }
        if (-not $name) { $name = '(unnamed)' }
        if ($null -ne $before -and $null -ne $after) {
            $delta = '{0:N0}' -f ($after.Cycles - $before.Cycles); $present = 'start and end'
        } elseif ($null -ne $after) {
            $delta = '{0:N0}' -f $after.Cycles; $present = 'end only'
        } else {
            $delta = 'n/a (exited)'; $present = 'start only'
        }
        $lines += "| $id | $name | $delta | $present |"
    }
    $table = $lines -join "`n"
    Write-Host $table
    if ($env:GITHUB_STEP_SUMMARY) {
        Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "### Idle measurement`n`n$table`n"
    }

    Stop-Tidy -Process $process -TimeoutSec 10
} finally {
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
