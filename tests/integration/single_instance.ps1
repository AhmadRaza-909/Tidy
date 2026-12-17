<#
.SYNOPSIS
    M0 acceptance test: a second tidy.exe launch signals the running instance and exits.

.DESCRIPTION
    1. Starts tidy.exe --portable from a temp folder and waits for its "ready:" log line.
    2. Launches it again. The second process must exit with code 0 (it posted the
       show request), while the first keeps running and logs the request.
    3. Closes the first instance with WM_CLOSE and checks it exits cleanly with code 0.

    Exit code 77 means "skipped": a real Tidy is already running in this session, and
    the single-instance mutex would send the test's launches to it.
#>
param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot '..\..\tools\TidyTest.psm1') -Force

if (Test-TidyRunningInSession) {
    Write-Host 'SKIP: tidy.exe is already running in this session.'
    exit 77
}

$sandbox = New-TidySandbox -Exe $Exe -Configured
$first = $null
$again = $null
try {
    $first = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable', '--verbose')
    $ready = Wait-TidyLog -Path $sandbox.Log -Text 'ready:' -TimeoutSec 15
    Write-Host "first instance: $ready"
    Assert-True (-not $first.HasExited) 'first instance exited during startup'
    Assert-True ((Get-TidyWindow -Process $first) -ne [IntPtr]::Zero) 'hidden tray window not found'

    # Process.Start + WaitForExit (an event wait on the process handle), not
    # Start-Process -Wait, which adds about a second of its own overhead.
    $info = New-Object System.Diagnostics.ProcessStartInfo($sandbox.Exe, '--portable')
    $info.UseShellExecute = $false
    $timer = [System.Diagnostics.Stopwatch]::StartNew()
    $second = [System.Diagnostics.Process]::Start($info)
    $exited = $second.WaitForExit(5000)
    $timer.Stop()
    Assert-True $exited 'second launch did not exit within 5 s'
    # Kernel timestamps: from process creation to process exit.
    $lifetimeMs = ($second.ExitTime - $second.StartTime).TotalMilliseconds
    Write-Host ("second launch exited with code {0}: process lifetime {1:N1} ms, launch-to-exit as seen by the test {2} ms" -f
                $second.ExitCode, $lifetimeMs, $timer.ElapsedMilliseconds)
    Assert-True ($second.ExitCode -eq 0) "second launch exit code was $($second.ExitCode), expected 0"

    $shown = Wait-TidyLog -Path $sandbox.Log -Text 'show requested by another launch' -TimeoutSec 10
    Write-Host "first instance: $shown"
    Assert-True (-not $first.HasExited) 'first instance exited after the second launch'

    # Exactly one instance wrote a startup line: the second never opened the log.
    $starts = @((Read-SharedText -Path $sandbox.Log) -split "`r?`n" | Where-Object { $_.Contains('starting') })
    Assert-True ($starts.Count -eq 1) "expected 1 'starting' line, found $($starts.Count)"

    Stop-Tidy -Process $first -TimeoutSec 10
    Assert-True ($first.ExitCode -eq 0) "first instance exit code was $($first.ExitCode), expected 0"
    $null = Wait-TidyLog -Path $sandbox.Log -Text '[app] exiting' -TimeoutSec 5

    # After a clean exit the mutex is gone: a new launch becomes the first instance
    # again, which it shows by creating its own tray window.
    $again = Start-Tidy -Exe $sandbox.Exe
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (-not $again.HasExited -and (Get-TidyWindow -Process $again) -eq [IntPtr]::Zero -and
           [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 50
    }
    Assert-True (-not $again.HasExited) "relaunch after exit quit with code $($again.ExitCode)"
    Assert-True ((Get-TidyWindow -Process $again) -ne [IntPtr]::Zero) 'relaunch after exit did not create its window'
    Stop-Tidy -Process $again -TimeoutSec 10
    Assert-True ($again.ExitCode -eq 0) "relaunched instance exit code was $($again.ExitCode), expected 0"

    Write-Host 'PASS: single instance'
} finally {
    foreach ($p in @($first, $again)) {
        if ($null -ne $p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    }
    Remove-TidySandbox -Sandbox $sandbox
}
