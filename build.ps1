<#
.SYNOPSIS
    Configures, builds and tests Tidy with MSVC. This is the one documented build command.

.DESCRIPTION
    Works from any PowerShell window (5.1 or 7): it locates Visual Studio 2022 or its
    Build Tools with vswhere and enters the x64 developer environment itself.

    After the build it checks the executable: size (1 MB target, 2 MB hard limit),
    no C runtime DLL imports (static CRT), and no user32 import in tidy_tests.exe
    (proof that tidy_core has no UI dependency). Then it runs all tests with ctest.

.EXAMPLE
    .\build.ps1                  # Release build and all tests
.EXAMPLE
    .\build.ps1 -Config Debug -Clean
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [switch]$NoTest,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$Root = $PSScriptRoot
$BuildDir = Join-Path $Root ('build\' + $Config.ToLowerInvariant())
$SizeTarget = 1MB
$SizeLimit = 2MB

function Invoke-Native {
    param([Parameter(Mandatory = $true)][string]$File, [string[]]$Arguments = @())
    Write-Host "> $File $($Arguments -join ' ')" -ForegroundColor DarkGray
    & $File @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$File failed with exit code $LASTEXITCODE" }
}

function Enter-MsvcEnvironment {
    if ((Get-Command cl.exe -ErrorAction SilentlyContinue) -and $env:VSCMD_ARG_TGT_ARCH -eq 'x64') {
        return  # already inside an x64 developer shell
    }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) {
        throw 'vswhere.exe not found. Install Visual Studio 2022 Build Tools with the "Desktop development with C++" workload.'
    }
    $requires = @('-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64')
    $vs = & $vswhere -latest -products * -version '[17.0,18.0)' @requires -property installationPath
    if (-not $vs) {
        $vs = & $vswhere -latest -products * @requires -property installationPath
        if (-not $vs) { throw 'No Visual Studio installation with the x64 C++ tools was found.' }
        Write-Warning "Visual Studio 2022 not found; using $vs (SPEC.md expects VS 2022)."
    }
    Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64 -no_logo' | Out-Null
}

function Get-Imports([string]$Path) {
    # Parses `dumpbin /imports` into an ordered map: DLL name -> number of imported functions.
    $result = [ordered]@{}
    $current = $null
    foreach ($line in (& dumpbin.exe /nologo /imports $Path)) {
        if ($line -match '^\s*Summary\s*$') { break }
        if ($line -match '^\s{4}(\S+\.dll)\s*$') { $current = $Matches[1]; $result[$current] = 0; continue }
        if ($null -ne $current -and ($line -match '^\s+[0-9A-Fa-f]+\s+\S+\s*$' -or $line -match '^\s+Ordinal\s+\d+')) {
            $result[$current]++
        }
    }
    return $result
}

function Write-Summary([string]$Text) {
    Write-Host $Text
    if ($env:GITHUB_STEP_SUMMARY) { Add-Content -Path $env:GITHUB_STEP_SUMMARY -Value $Text }
}

Enter-MsvcEnvironment
foreach ($tool in 'cmake', 'ninja', 'cl', 'dumpbin') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "$tool not found after entering the Visual Studio developer environment. Install the 'C++ CMake tools for Windows' component."
    }
}
# cl.exe prints its version banner on stderr; let cmd merge the streams so
# PowerShell does not turn the banner into an error record.
$clVersion = (& cmd.exe /d /c 'cl.exe 2>&1' | Select-Object -First 1)
Write-Host "Compiler: $clVersion"

if ($Clean -and (Test-Path -LiteralPath $BuildDir)) { Remove-Item -LiteralPath $BuildDir -Recurse -Force }

Invoke-Native cmake @('-S', $Root, '-B', $BuildDir, '-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Config")
Invoke-Native cmake @('--build', $BuildDir)

# --- Binary checks ----------------------------------------------------------
$exe = Join-Path $BuildDir 'bin\tidy.exe'
$size = (Get-Item -LiteralPath $exe).Length
$imports = Get-Imports $exe
$summary = @("### tidy.exe ($Config)", '', "Compiler: $clVersion", '',
             ('Size: {0:N0} bytes ({1:N1} KB); target {2:N0} KB, hard limit {3:N0} KB' -f $size, ($size / 1KB), ($SizeTarget / 1KB), ($SizeLimit / 1KB)),
             '', '| Imported DLL | Functions |', '|---|---|')
foreach ($dll in $imports.Keys) { $summary += "| $dll | $($imports[$dll]) |" }
Write-Summary (($summary -join "`n") + "`n")

$crtDlls = @($imports.Keys | Where-Object { $_ -match '^(vcruntime|msvcp|ucrtbase|api-ms-win-crt-)' })
if ($crtDlls.Count -gt 0) { throw "tidy.exe imports C runtime DLLs ($($crtDlls -join ', ')); the CRT must be linked statically (/MT)." }
if ($Config -eq 'Release') {
    if ($size -gt $SizeLimit) { throw ('tidy.exe is {0:N0} bytes, over the 2 MB hard limit.' -f $size) }
    if ($size -gt $SizeTarget) { Write-Warning ('tidy.exe is {0:N0} bytes, over the 1 MB target.' -f $size) }
}

$testExe = Join-Path $BuildDir 'bin\tidy_tests.exe'
if (Test-Path -LiteralPath $testExe) {
    $testImports = Get-Imports $testExe
    if ($testImports.Keys | Where-Object { $_ -ieq 'USER32.dll' }) {
        throw 'tidy_tests.exe imports USER32.dll: tidy_core must not depend on UI code.'
    }
    Write-Host "tidy_core dependency check: tidy_tests.exe imports $($testImports.Keys -join ', ')"
}

# --- Tests ------------------------------------------------------------------
if (-not $NoTest) {
    # --verbose keeps each test's own output (test counts, timings) in the log as evidence.
    Invoke-Native ctest @('--test-dir', $BuildDir, '--verbose', '--no-tests=error')
}

Write-Host "Build OK: $exe" -ForegroundColor Green
