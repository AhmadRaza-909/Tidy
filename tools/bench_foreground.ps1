<#
.SYNOPSIS
    SPEC.md section 10, benchmark 5: effect of EcoQoS and background priority on a
    foreground task while Tidy organizes files across volumes.

.DESCRIPTION
    Foreground task (an external process, timed from start to exit):
      -CompileDir <dir>  a clean rebuild of tidy_core in that configured CMake build
                         folder ("a compile running while files are organized").
                         Needs cl/ninja on PATH (a Visual Studio developer shell). Use a
                         scratch build folder: --clean-first deletes its outputs.
      otherwise          SHA-256 of a -ForegroundMB file, -Rounds times, in a child
                         PowerShell (single core, CPU + memory bandwidth).

    Scenarios: (1) Tidy idle, (2) Tidy moving -Files files of -FileKB to another
    volume with its defaults (EcoQoS + THREAD_MODE_BACKGROUND_BEGIN), (3) the same
    with --no-throttle. The files are prepared in an unwatched staging folder and
    renamed into the watched folder the moment the foreground task starts, so Tidy's
    work overlaps the task. Reports the task's duration and when Tidy finished.

.EXAMPLE
    .\tools\bench_foreground.ps1 -Exe build\release\bin\tidy.exe -OtherVolumeDir D:\temp -CompileDir build\fg
#>
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$OtherVolumeDir,
    [string]$CompileDir = '',
    [int]$Files = 1000,
    [int]$FileKB = 1024,
    [int]$ForegroundMB = 512,
    [int]$Rounds = 3
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'TidyTest.psm1') -Force

$tempRoot = [System.IO.Path]::GetPathRoot([System.IO.Path]::GetTempPath())
$otherRoot = [System.IO.Path]::GetPathRoot((Resolve-Path -LiteralPath $OtherVolumeDir).Path)
if ($tempRoot -ieq $otherRoot) { throw "-OtherVolumeDir must be on another volume than $tempRoot (TEMP)" }

$work = Join-Path ([System.IO.Path]::GetTempPath()) ('tidy-fg-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $work | Out-Null

if ($CompileDir) {
    $cmake = (Get-Command cmake -ErrorAction Stop).Source
    $taskFile = $cmake
    $taskArgs = '--build "' + (Resolve-Path -LiteralPath $CompileDir).Path + '" --clean-first --target tidy_core'
    $taskName = 'clean rebuild of tidy_core (cl.exe, all cores)'
} else {
    $big = Join-Path $work 'foreground.bin'
    $stream = [System.IO.File]::Create($big)
    $chunk = New-Object byte[] (1MB)
    (New-Object System.Random 7).NextBytes($chunk)
    for ($i = 0; $i -lt $ForegroundMB; $i++) { $stream.Write($chunk, 0, $chunk.Length) }
    $stream.Dispose()
    $taskFile = (Get-Process -Id $PID).Path   # the same PowerShell that runs this script
    $taskArgs = "-NoProfile -NonInteractive -Command `"1..$Rounds | ForEach-Object { `$null = Get-FileHash -LiteralPath '$big' -Algorithm SHA256 }`""
    $taskName = "$Rounds x SHA-256 of $ForegroundMB MB"
}

function Start-Foreground {
    $info = New-Object System.Diagnostics.ProcessStartInfo($taskFile)
    $info.Arguments = $taskArgs
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::Start($info)
    $null = $process.StandardOutput.ReadToEndAsync()
    $null = $process.StandardError.ReadToEndAsync()
    return $process
}

function Invoke-Scenario([string]$Name, [string[]]$ExtraArgs, [bool]$Organize) {
    $sandbox = New-TidySandbox -Exe $Exe
    $in = Join-Path $sandbox.Dir 'in'
    $staging = Join-Path $sandbox.Dir 'staging'
    $out = Join-Path $OtherVolumeDir ('tidy-fg-out-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Path $in, $staging | Out-Null
    $config = @{
        version = 1; setupComplete = $true; quietPeriodMs = 300; cleanup = @()
        folders = @(@{ path = $in; enabled = $true })
        rules = @(@{ name = 'Bin'; extensions = @('bin'); destination = $out })
    } | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText((Join-Path $sandbox.Dir 'config.json'), $config, (New-Object System.Text.UTF8Encoding($false)))
    $fileNames = @()   # not $names: PowerShell variables ignore case, and $Name is the scenario
    if ($Organize) {
        $payload = New-Object byte[] ($FileKB * 1KB)
        (New-Object System.Random 11).NextBytes($payload)
        for ($i = 0; $i -lt $Files; $i++) {
            $fileName = 'f{0:D5}.bin' -f $i
            [System.IO.File]::WriteAllBytes((Join-Path $staging $fileName), $payload)
            $fileNames += $fileName
        }
    }
    $process = Start-Tidy -Exe $sandbox.Exe -Arguments (@('--portable', '--headless') + $ExtraArgs)
    try {
        $null = Wait-TidyLog -Path $sandbox.Log -Text 'watching 1 folder(s)' -TimeoutSec 15
        Start-Sleep -Seconds 2
        $clock = [System.Diagnostics.Stopwatch]::StartNew()
        $task = Start-Foreground
        foreach ($fileName in $fileNames) {  # same-volume renames: the files "arrive" at once
            [System.IO.File]::Move((Join-Path $staging $fileName), (Join-Path $in $fileName))
        }
        $tidyMs = 0
        $foregroundMs = 0
        $deadline = [DateTime]::UtcNow.AddSeconds(600)
        while ([DateTime]::UtcNow -lt $deadline) {
            if ($foregroundMs -eq 0 -and $task.HasExited) { $foregroundMs = $clock.Elapsed.TotalMilliseconds }
            if ($Organize -and $tidyMs -eq 0 -and (Test-Path -LiteralPath $out) -and
                @([System.IO.Directory]::GetFiles($out)).Count -ge $Files) {
                $tidyMs = $clock.Elapsed.TotalMilliseconds
            }
            if ($foregroundMs -gt 0 -and ($tidyMs -gt 0 -or -not $Organize)) { break }
            Start-Sleep -Milliseconds 50
        }
        if ($foregroundMs -eq 0) { throw "$Name : the foreground task did not finish" }
        if ($task.ExitCode -ne 0) { throw "$Name : the foreground task failed with exit code $($task.ExitCode)" }
        if ($Organize -and $tidyMs -eq 0) { throw "$Name : Tidy did not move all $Files files" }
        Stop-Tidy -Process $process -TimeoutSec 30
        return [pscustomobject]@{ Scenario = $Name; ForegroundMs = [Math]::Round($foregroundMs); TidyMs = [Math]::Round($tidyMs) }
    } finally {
        if (-not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
        Remove-TidySandbox -Sandbox $sandbox
        Remove-Item -LiteralPath $out -Recurse -Force -ErrorAction SilentlyContinue
    }
}

try {
    Write-Host "foreground task: $taskName"
    $null = Start-Foreground | ForEach-Object { $_.WaitForExit(); $_ }  # warm caches once
    $results = @()
    for ($round = 1; $round -le 2; $round++) {   # two passes; the table shows each
        $results += Invoke-Scenario 'Tidy idle (no files)' @() $false
        $results += Invoke-Scenario 'Tidy organizing, EcoQoS + background mode (default)' @() $true
        $results += Invoke-Scenario 'Tidy organizing, --no-throttle' @('--no-throttle') $true
    }
    $lines = @("| Scenario | Foreground task: $taskName | Tidy moved $Files x $FileKB KB to another volume after |", '|---|---|---|')
    foreach ($r in $results) {
        $tidy = '-'
        if ($r.TidyMs -gt 0) { $tidy = '{0:N0} ms' -f $r.TidyMs }
        $lines += ('| {0} | {1:N0} ms | {2} |' -f $r.Scenario, $r.ForegroundMs, $tidy)
    }
    $table = $lines -join "`n"
    Write-Host $table
    if ($env:GITHUB_STEP_SUMMARY) { Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "### Foreground impact`n`n$table`n" }
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
