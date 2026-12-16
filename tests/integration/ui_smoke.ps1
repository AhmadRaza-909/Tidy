<#
.SYNOPSIS
    M4 smoke test of the real UI: settings window and popup open and close, memory
    budgets (SPEC.md section 8: <= 25 MB with the settings window open, back to the
    idle baseline when it is closed, FR-U3).

.DESCRIPTION
    Starts tidy.exe --portable with a finished setup, opens windows by posting the
    same commands the tray menu sends, and measures the private working set (Task
    Manager's "Memory") through Win32_PerfFormattedData_PerfProc_Process.
    Exit code 77 = skipped (a real Tidy is running in this session).
#>
param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot '..\..\tools\TidyTest.psm1') -Force

if (Test-TidyRunningInSession) {
    Write-Host 'SKIP: tidy.exe is already running in this session.'
    exit 77
}

if (-not ('TidyUi' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class TidyUi {
    public delegate bool EnumProc(IntPtr hwnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc proc, IntPtr lParam);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
    public static List<string> VisibleWindows(uint pid) {
        var found = new List<string>();
        EnumWindows((h, l) => {
            uint owner; GetWindowThreadProcessId(h, out owner);
            if (owner == pid && IsWindowVisible(h)) {
                var title = new StringBuilder(256); GetWindowText(h, title, 256);
                var cls = new StringBuilder(256); GetClassName(h, cls, 256);
                found.Add(cls.ToString() + "|" + title.ToString() + "|" + h.ToInt64());
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@
}

function Get-PrivateWorkingSetKB([int]$ProcessId) {
    Start-Sleep -Milliseconds 1500   # the perf counters refresh about once a second
    $perf = Get-CimInstance -ClassName Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess=$ProcessId"
    return [int64]($perf.WorkingSetPrivate / 1KB)
}

function Find-Window([System.Diagnostics.Process]$Process, [string]$TitlePart, [int]$TimeoutSec = 10) {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSec)
    do {
        foreach ($w in [TidyUi]::VisibleWindows([uint32]$Process.Id)) {
            $parts = $w.Split('|')
            if ($parts[1].Contains($TitlePart)) { return [IntPtr][int64]$parts[2] }
        }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    return [IntPtr]::Zero
}

$sandbox = New-TidySandbox -Exe $Exe
$process = $null
try {
    $config = @{ version = 1; setupComplete = $true; folders = @(); cleanup = @() } | ConvertTo-Json
    [System.IO.File]::WriteAllText((Join-Path $sandbox.Dir 'config.json'), $config, (New-Object System.Text.UTF8Encoding($false)))

    $process = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable')
    $null = Wait-TidyLog -Path $sandbox.Log -Text 'ready:' -TimeoutSec 15
    $hidden = Get-TidyWindow -Process $process
    Assert-True ($hidden -ne [IntPtr]::Zero) 'hidden window not found'

    $baseline = Get-PrivateWorkingSetKB $process.Id
    Write-Host "idle private working set: $baseline KB"

    # Settings window (tray menu "Settings": IDM_SETTINGS = 40008).
    $WM_COMMAND = 0x0111
    $null = [TidyUi]::PostMessageW($hidden, $WM_COMMAND, [IntPtr]40008, [IntPtr]::Zero)
    $sheet = Find-Window $process 'Tidy Settings'
    Assert-True ($sheet -ne [IntPtr]::Zero) 'settings window did not appear'
    $open = Get-PrivateWorkingSetKB $process.Id
    Write-Host "settings window open: $open KB"
    Assert-True ($open -le 25 * 1024) "settings window uses $open KB (budget 25 MB)"

    # Close it the way the user does (close box / Esc = WM_CLOSE / Cancel).
    $WM_CLOSE = 0x0010
    $null = [TidyUi]::PostMessageW($sheet, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while ((Find-Window $process 'Tidy Settings' 0) -ne [IntPtr]::Zero -and [DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Milliseconds 100
    }
    Assert-True ((Find-Window $process 'Tidy Settings' 0) -eq [IntPtr]::Zero) 'settings window did not close'
    $closed = Get-PrivateWorkingSetKB $process.Id
    Write-Host "settings window closed: $closed KB"
    # FR-U3: destroyed windows plus a working-set trim bring memory back.
    Assert-True ($closed -le $baseline + 1024) "memory after closing is $closed KB, baseline $baseline KB"

    # Popup via the relaunch path (FR-U4): it may close at once if it cannot
    # become the foreground window on this desktop, so only report it.
    $second = Start-Process -FilePath $sandbox.Exe -ArgumentList '--portable' -PassThru -Wait
    Assert-True ($second.ExitCode -eq 0) "relaunch exit code $($second.ExitCode)"
    $null = Wait-TidyLog -Path $sandbox.Log -Text 'show requested by another launch' -TimeoutSec 10
    $popupSeen = @([TidyUi]::VisibleWindows([uint32]$process.Id) | Where-Object { $_.StartsWith('#32770|') }).Count
    Write-Host "popup windows visible after relaunch: $popupSeen"

    Stop-Tidy -Process $process -TimeoutSec 10
    Assert-True ($process.ExitCode -eq 0) "exit code $($process.ExitCode)"

    # First run: no config.json, so the setup wizard opens (FR-D3). Exiting
    # while it is open must still end the process cleanly.
    Remove-Item -LiteralPath (Join-Path $sandbox.Dir 'config.json') -Force
    $process = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable')
    $wizard = Find-Window $process 'Set up Tidy' 15
    Assert-True ($wizard -ne [IntPtr]::Zero) 'first-run wizard did not appear'
    $fresh = Read-SharedText -Path (Join-Path $sandbox.Dir 'config.json') | ConvertFrom-Json
    Assert-True (-not $fresh.setupComplete) 'first-run config must wait for the wizard'
    Stop-Tidy -Process $process -TimeoutSec 10
    Assert-True ($process.ExitCode -eq 0) "exit code with wizard open: $($process.ExitCode)"

    Write-Host ("PASS: ui smoke (idle {0} KB, settings open {1} KB, after close {2} KB)" -f $baseline, $open, $closed)
} finally {
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
