<#
.SYNOPSIS
    Guided live demonstration of Tidy in a throw-away folder (docs/DEMO.md).

.DESCRIPTION
    Copies tidy.exe into %TEMP%\TidyDemo, writes a config.json that watches
    %TEMP%\TidyDemo\Downloads and sorts into %TEMP%\TidyDemo\Sorted, and starts Tidy
    with --portable, so your real folders and settings are never touched. Then it walks
    through the scenarios step by step; press Enter to run each one.

    -NoPause runs every step without waiting (CI uses this as an end-to-end check);
    the script then fails if any expected file did not arrive.

    Close your own running Tidy first (tray icon > Exit): only one Tidy runs per session.

.EXAMPLE
    .\tools\demo.ps1 -Exe build\release\bin\tidy.exe
#>
param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [string]$Root = (Join-Path ([System.IO.Path]::GetTempPath()) 'TidyDemo'),
    [switch]$NoPause
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot 'TidyTest.psm1') -Force

if (Test-TidyRunningInSession) { throw 'Tidy is already running. Exit it from its tray icon first.' }

$downloads = Join-Path $Root 'Downloads'
$sorted = Join-Path $Root 'Sorted'
$staging = Join-Path $Root 'staging'
$log = Join-Path $Root 'tidy.log'
$script:failures = 0

function Step([string]$Title, [string]$Explain) {
    Write-Host ''
    Write-Host "== $Title" -ForegroundColor Cyan
    Write-Host $Explain
    if (-not $NoPause) { $null = Read-Host 'Press Enter to run this step' }
}

function Show-Log([int]$Last = 4) {
    $lines = @((Read-SharedText -Path $log) -split "`r?`n" | Where-Object { $_ -match 'moved |waiting|in use|undo|restored' })
    $lines | Select-Object -Last $Last | ForEach-Object { Write-Host "   log: $_" -ForegroundColor DarkGray }
}

function Wait-File([string]$Path, [int]$TimeoutSec = 30) {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSec)
    while (-not (Test-Path -LiteralPath $Path) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 200 }
    if (Test-Path -LiteralPath $Path) { Write-Host "   -> $Path" -ForegroundColor Green }
    else { Write-Host "   (not there yet: $Path)" -ForegroundColor Yellow; $script:failures++ }
}

function Show-Tree {
    Get-ChildItem -LiteralPath $Root -Recurse -File |
        Where-Object { $_.DirectoryName -notlike "$staging*" -and $_.DirectoryName -ne $Root } |
        ForEach-Object { Write-Host ('   ' + $_.FullName.Substring($Root.Length + 1)) }
}

# --- Set up the sandbox -------------------------------------------------------
if (Test-Path -LiteralPath $Root) { Remove-Item -LiteralPath $Root -Recurse -Force }
New-Item -ItemType Directory -Path $downloads, $staging | Out-Null
Copy-Item -LiteralPath $Exe -Destination (Join-Path $Root 'tidy.exe')
$config = [ordered]@{
    version          = 1
    setupComplete    = $true
    startWithWindows = $false
    notifications    = 'each'
    quietPeriodMs    = 1500
    folders          = @(@{ path = $downloads; enabled = $true })
    rules            = @(
        @{ name = 'From GitHub'; sourceDomains = @('github.com'); destination = (Join-Path $sorted 'From {domain}') },
        @{ name = 'Documents'; extensions = @('pdf', 'docx', 'txt'); destination = (Join-Path $sorted 'Documents') },
        @{ name = 'Pictures'; extensions = @('jpg', 'png'); destination = (Join-Path $sorted 'Pictures\{yyyy}-{MM}') },
        @{ name = 'Archives'; extensions = @('zip', '7z'); destination = (Join-Path $sorted 'Archives') }
    )
    cleanup          = @()
}
[System.IO.File]::WriteAllText((Join-Path $Root 'config.json'), ($config | ConvertTo-Json -Depth 5),
    (New-Object System.Text.UTF8Encoding($false)))

$process = Start-Tidy -Exe (Join-Path $Root 'tidy.exe') -Arguments @('--portable')
try {
    $ready = Wait-TidyLog -Path $log -Text 'ready:' -TimeoutSec 15
    Write-Host "Tidy is running from $Root"
    Write-Host "   log: $ready" -ForegroundColor DarkGray

    Step '1. A browser download' ('A .crdownload file grows for 3 seconds, then the "browser" renames it. ' +
        'Tidy ignores the partial file and moves report.pdf 1.5 s after the rename.')
    $partial = Join-Path $downloads 'report.pdf.crdownload'
    $stream = [System.IO.File]::Open($partial, 'Create', 'Write', 'Read')
    $chunk = New-Object byte[] (256KB)
    for ($i = 0; $i -lt 6; $i++) { $stream.Write($chunk, 0, $chunk.Length); $stream.Flush(); Start-Sleep -Milliseconds 500 }
    $stream.Dispose()
    Rename-Item -LiteralPath $partial -NewName 'report.pdf'
    Wait-File (Join-Path $sorted 'Documents\report.pdf')
    Show-Log 1

    Step '2. A file that is still open' ('Another program holds photo.png open without sharing for 6 seconds. ' +
        'Tidy sees it is in use, waits (1.5 s, 3 s, 6 s, ...) and moves it once it is released.')
    $photo = Join-Path $downloads 'photo.png'
    $held = [System.IO.File]::Open($photo, 'Create', 'ReadWrite', 'None')
    $held.Write($chunk, 0, $chunk.Length)
    Start-Sleep -Seconds 6
    Write-Host "   still in Downloads while open: $(Test-Path -LiteralPath $photo)"
    $held.Dispose()
    Wait-File (Join-Path $sorted ('Pictures\{0:yyyy}-{0:MM}\photo.png' -f (Get-Date)))
    Show-Log 2

    Step '3. Never overwrite' 'A second report.pdf arrives. The first one stays; the new one becomes "report (1).pdf".'
    [System.IO.File]::WriteAllText((Join-Path $downloads 'report.pdf'), 'a different report')
    Wait-File (Join-Path $sorted 'Documents\report (1).pdf')

    Step '4. Where did it come from?' ('tool.zip carries a Zone.Identifier stream (the "Mark of the Web") saying it ' +
        'was downloaded from github.com. The "From GitHub" rule matches it before the Archives rule.')
    $zip = Join-Path $staging 'tool.zip'
    [System.IO.File]::WriteAllBytes($zip, [byte[]](0x50, 0x4B, 0x05, 0x06) + (New-Object byte[] 18))
    Set-Content -LiteralPath $zip -Stream 'Zone.Identifier' -Value "[ZoneTransfer]`r`nZoneId=3`r`nReferrerUrl=https://github.com/`r`nHostUrl=https://codeload.github.com/example/tool.zip"
    Get-Content -LiteralPath $zip -Stream 'Zone.Identifier' | ForEach-Object { Write-Host "   stream: $_" -ForegroundColor DarkGray }
    Move-Item -LiteralPath $zip -Destination $downloads   # a rename keeps the stream
    Wait-File (Join-Path $sorted 'From github.com\tool.zip')

    Step '5. A burst of 300 files' 'Three hundred text files appear at once. All are moved, none is lost or moved twice.'
    for ($i = 0; $i -lt 300; $i++) { [System.IO.File]::WriteAllText((Join-Path $downloads ("notes-{0:D3}.txt" -f $i)), "note $i") }
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        Start-Sleep -Milliseconds 250
        $count = @(Get-ChildItem -LiteralPath (Join-Path $sorted 'Documents') -Filter 'notes-*.txt').Count
    } while ($count -lt 300 -and [DateTime]::UtcNow -lt $deadline)
    Write-Host "   moved: $count of 300; left in Downloads: $(@(Get-ChildItem -LiteralPath $downloads -File).Count)" -ForegroundColor Green
    if ($count -ne 300) { $script:failures++ }

    Step '6. Undo' ('Click the Tidy tray icon: the popup lists the latest moves with Undo buttons. ' +
        'Undo one, or use Settings > Activity > "Undo all from the last N minutes". Then press Enter here.')
    Show-Tree

    Step '7. Hide and recover' ('Right-click the tray icon > Hide tray icon. Tidy keeps working. ' +
        'Press Ctrl+Alt+T, or start tidy.exe again, to get the popup back; it offers "Show the tray icon again".')

    Step '8. Cost' 'Tidy has been idle since the last step. Its numbers right now:'
    $process.Refresh()
    $perf = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess=$($process.Id)"
    Write-Host ('   private working set (Task Manager "Memory"): {0:N0} KB' -f ($perf.WorkingSetPrivate / 1KB))
    Write-Host ('   threads: {0}; handles: {1}; CPU time so far: {2:N0} ms' -f $process.Threads.Count, $process.HandleCount, $process.TotalProcessorTime.TotalMilliseconds)
    $c1 = Get-TidyCycles -Process $process
    $t1 = Get-TidyThreadCycles -Process $process
    Start-Sleep -Seconds 10
    $c2 = Get-TidyCycles -Process $process
    $t2 = Get-TidyThreadCycles -Process $process
    Write-Host ('   CPU cycles used in the next 10 s, whole process: {0:N0}' -f ($c2 - $c1))
    foreach ($id in $t2.Keys) {
        $t = $t2[$id]
        if (-not $t1.ContainsKey($id)) { continue }
        $owner = 'Windows thread pool'
        if ($t.Start -like 'tidy.exe*') { $owner = 'Tidy' }
        $label = $t.Name
        if (-not $label) { $label = "thread $id" }
        Write-Host ('     {0,-14} {1,-22} {2,12:N0} cycles  ({3})' -f $label, $t.Start, ($t.Cycles - $t1[$id].Cycles), $owner)
    }

    Step 'Done' 'Press Enter to exit Tidy and delete the demo folder.'
} finally {
    if (-not $process.HasExited) {
        try { Stop-Tidy -Process $process -TimeoutSec 10 } catch { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    }
    Remove-Item -LiteralPath $Root -Recurse -Force -ErrorAction SilentlyContinue
}
if ($script:failures -gt 0) { throw "$($script:failures) demo step(s) did not produce the expected result" }
Write-Host 'Demo complete: every step produced the expected result.' -ForegroundColor Green
