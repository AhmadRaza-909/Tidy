<#
.SYNOPSIS
    SPEC.md section 10, benchmark 3: Tidy (ReadDirectoryChangesW + IOCP) vs Python
    watchdog vs a naive 1 s polling loop.

.DESCRIPTION
    Each watcher gets its own empty folder and runs for -Seconds. The script waits
    -IdleSeconds (pure idle, CPU sampled from outside), then creates -Files files
    at -IntervalMs intervals. Each tool reports detection latency (file creation to
    notification), its own CPU time and memory as one JSON line.

.EXAMPLE
    .\tools\bench_watchers.ps1 -TidyWatch build\release\bin\tidy_watch.exe
#>
param(
    [Parameter(Mandatory = $true)][string]$TidyWatch,
    [string]$Python = 'python',
    [int]$Files = 200,
    [int]$IntervalMs = 50,
    [int]$IdleSeconds = 20,
    [int]$TailSeconds = 15
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$baselines = Join-Path $PSScriptRoot 'baselines'
$total = $IdleSeconds + [int][Math]::Ceiling($Files * $IntervalMs / 1000.0) + $TailSeconds

function Invoke-Arm([string]$Name, [string]$File, [string[]]$Arguments, [string]$Folder) {
    $info = New-Object System.Diagnostics.ProcessStartInfo($File)
    $info.Arguments = ($Arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $info.UseShellExecute = $false
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.WorkingDirectory = $baselines
    $process = [System.Diagnostics.Process]::Start($info)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    Start-Sleep -Seconds 2   # let the tool start watching
    $process.Refresh()
    $cpu0 = $process.TotalProcessorTime
    Start-Sleep -Seconds $IdleSeconds
    $process.Refresh()
    $idleCpuMs = ($process.TotalProcessorTime - $cpu0).TotalMilliseconds
    for ($i = 0; $i -lt $Files; $i++) {
        [System.IO.File]::WriteAllText((Join-Path $Folder ("bench-{0:D5}.txt" -f $i)), 'x')
        Start-Sleep -Milliseconds $IntervalMs
    }
    $process.WaitForExit(($total + 30) * 1000) | Out-Null
    $json = ($stdout.Result -split "`r?`n" | Where-Object { $_.StartsWith('{') } | Select-Object -Last 1)
    if (-not $json) { throw "$Name produced no result (exit code $($process.ExitCode)): $($stderr.Result)" }
    $result = $json | ConvertFrom-Json
    $result | Add-Member -NotePropertyName idle_cpu_ms -NotePropertyValue ([Math]::Round($idleCpuMs, 1))
    $result | Add-Member -NotePropertyName idle_seconds -NotePropertyValue $IdleSeconds
    return $result
}

$results = @()
$arms = @(
    @{ Name = 'tidy'; File = (Resolve-Path $TidyWatch).Path; Args = { param($d) @($d, '--quiet', '0', '--quiet-output', '--seconds', "$total") } },
    @{ Name = 'python-watchdog'; File = $Python; Args = { param($d) @((Join-Path $baselines 'watchdog_baseline.py'), $d, "$total") } },
    @{ Name = 'poll-1s'; File = $Python; Args = { param($d) @((Join-Path $baselines 'poll_baseline.py'), $d, "$total", '1.0') } }
)
foreach ($arm in $arms) {
    $folder = Join-Path ([System.IO.Path]::GetTempPath()) ('tidy-bench-' + $arm.Name + '-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Path $folder | Out-Null
    try {
        Write-Host "running $($arm.Name)..."
        $results += Invoke-Arm $arm.Name $arm.File (& $arm.Args $folder) $folder
    } catch {
        Write-Warning "$($arm.Name): $_"
    } finally {
        Remove-Item -LiteralPath $folder -Recurse -Force -ErrorAction SilentlyContinue
    }
}

$header = "| Watcher | Files seen | Detect p50 | p95 | p99 | CPU idle $IdleSeconds s | CPU total | Peak working set | Private bytes |"
$lines = @($header, '|---|---|---|---|---|---|---|---|---|')
foreach ($r in $results) {
    $lines += ('| {0} | {1} / {2} | {3} ms | {4} ms | {5} ms | {6} ms | {7} ms | {8:N0} KB | {9:N0} KB |' -f
        $r.tool, $r.files, $Files, $r.detect_p50_ms, $r.detect_p95_ms, $r.detect_p99_ms, $r.idle_cpu_ms, $r.cpu_ms, $r.peak_working_set_kb, $r.private_kb)
}
$table = $lines -join "`n"
Write-Host $table
$results | ConvertTo-Json -Compress | Write-Host
if ($env:GITHUB_STEP_SUMMARY) { Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value "### Watcher comparison`n`n$table`n" }
