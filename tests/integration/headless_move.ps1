<#
.SYNOPSIS
    End-to-end test of the real tidy.exe: config.json -> watch -> move -> history.jsonl,
    then config corruption recovery (M3 acceptance).

.DESCRIPTION
    Runs tidy.exe --portable --headless from a temp folder with a config.json that
    watches <sandbox>\in and moves *.pdf to <sandbox>\out. Exit code 77 = skipped.
#>
param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot '..\..\tools\TidyTest.psm1') -Force

if (Test-TidyRunningInSession) {
    Write-Host 'SKIP: tidy.exe is already running in this session.'
    exit 77
}

function Write-Utf8NoBom([string]$Path, [string]$Text) {
    [System.IO.File]::WriteAllText($Path, $Text, (New-Object System.Text.UTF8Encoding($false)))
}

$sandbox = New-TidySandbox -Exe $Exe
$process = $null
try {
    $in = Join-Path $sandbox.Dir 'in'
    $out = Join-Path $sandbox.Dir 'out'
    New-Item -ItemType Directory -Path $in | Out-Null
    $config = @{
        version       = 1
        setupComplete = $true
        quietPeriodMs = 300
        folders       = @(@{ path = $in; enabled = $true })
        rules         = @(@{ name = 'Docs'; extensions = @('pdf'); destination = $out })
        cleanup       = @()
    } | ConvertTo-Json -Depth 5
    Write-Utf8NoBom (Join-Path $sandbox.Dir 'config.json') $config

    $process = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable', '--headless')
    $watching = Wait-TidyLog -Path $sandbox.Log -Text 'watching 1 folder(s)' -TimeoutSec 15
    Write-Host "tidy: $watching"

    # A browser-style download: partial name first, renamed when complete.
    $partial = Join-Path $in 'invoice.pdf.crdownload'
    Write-Utf8NoBom $partial 'PDF-1.7 content'
    Start-Sleep -Milliseconds 800
    Assert-True (Test-Path -LiteralPath $partial) 'partial download was touched'
    Rename-Item -LiteralPath $partial -NewName 'invoice.pdf'

    $target = Join-Path $out 'invoice.pdf'
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while (-not (Test-Path -LiteralPath $target) -and [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 100
    }
    Assert-True (Test-Path -LiteralPath $target) 'invoice.pdf was not moved to out'
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $in 'invoice.pdf'))) 'invoice.pdf is still in in'
    $moved = Wait-TidyLog -Path $sandbox.Log -Text 'moved ' -TimeoutSec 5
    Write-Host "tidy: $moved"

    $historyPath = Join-Path $sandbox.Dir 'history.jsonl'
    $deadline = [DateTime]::UtcNow.AddSeconds(5)
    while (-not (Test-Path -LiteralPath $historyPath) -and [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 100
    }
    $history = Read-SharedText -Path $historyPath
    Assert-True ($history.Contains('"op":"move"')) 'history.jsonl has no move record'
    Assert-True ($history.Contains('invoice.pdf')) 'history.jsonl does not mention invoice.pdf'

    Stop-Tidy -Process $process -TimeoutSec 10
    Assert-True ($process.ExitCode -eq 0) "exit code $($process.ExitCode)"

    # Corrupt the config: Tidy must start with defaults and keep the broken file.
    Write-Utf8NoBom (Join-Path $sandbox.Dir 'config.json') '{ "version": 1, "rules": [ {"name": '
    $process = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable', '--headless')
    $warning = Wait-TidyLog -Path $sandbox.Log -Text 'could not be read' -TimeoutSec 15
    Write-Host "tidy: $warning"
    $aside = @(Get-ChildItem -LiteralPath $sandbox.Dir -Filter 'config.json.corrupt-*')
    Assert-True ($aside.Count -eq 1) "expected 1 set-aside config, found $($aside.Count)"
    Assert-True (Test-Path -LiteralPath (Join-Path $sandbox.Dir 'config.json')) 'no fresh config.json written'
    $fresh = Read-SharedText -Path (Join-Path $sandbox.Dir 'config.json') | ConvertFrom-Json
    Assert-True (-not $fresh.setupComplete) 'recovered config should wait for setup'
    Stop-Tidy -Process $process -TimeoutSec 10

    Write-Host 'PASS: headless move, history and config recovery'
} finally {
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
