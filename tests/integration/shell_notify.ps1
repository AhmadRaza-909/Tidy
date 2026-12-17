<#
.SYNOPSIS
    Tidy tells Explorer about its moves (no "ghost" desktop icons until F5).

.DESCRIPTION
    Registers for shell change notifications on a sandbox folder the way Explorer's
    views do (SHChangeNotifyRegister), but at shell level only: that level carries
    the notifications programs send with SHChangeNotify, not the file system's own
    change events. Then runs tidy.exe --portable --headless, lets it move a file out
    of the watched folder, and checks that Explorer was told: one "renamed"
    notification from the old path to the new one (or "deleted" plus "created").

    As a control, a file moved by this script (MoveFileEx, no SHChangeNotify) must
    not produce shell-level notifications; that shows the events came from Tidy.
    Exit code 77 = skipped (a real Tidy is running, or no Explorer shell).
#>
param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Import-Module (Join-Path $PSScriptRoot '..\..\tools\TidyTest.psm1') -Force

if (Test-TidyRunningInSession) {
    Write-Host 'SKIP: tidy.exe is already running in this session.'
    exit 77
}
if (-not (Get-Process -Name explorer -ErrorAction SilentlyContinue)) {
    Write-Host 'SKIP: no Explorer shell in this session.'
    exit 77
}

Add-Type -AssemblyName System.Windows.Forms
if (-not ('TidyShellWatch' -as [type])) {
    Add-Type -ReferencedAssemblies System.Windows.Forms -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

public sealed class TidyShellWatch : NativeWindow, IDisposable {
    [StructLayout(LayoutKind.Sequential)]
    struct Entry { public IntPtr pidl; [MarshalAs(UnmanagedType.Bool)] public bool recursive; }

    [DllImport("shell32.dll")] static extern uint SHChangeNotifyRegister(IntPtr hwnd, int sources, int events, uint msg, int count, ref Entry entry);
    [DllImport("shell32.dll")] static extern bool SHChangeNotifyDeregister(uint id);
    [DllImport("shell32.dll")] static extern IntPtr SHChangeNotification_Lock(IntPtr change, uint processId, out IntPtr pidls, out int eventId);
    [DllImport("shell32.dll")] static extern bool SHChangeNotification_Unlock(IntPtr handle);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)] static extern bool SHGetPathFromIDListW(IntPtr pidl, StringBuilder path);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)] static extern IntPtr ILCreateFromPathW(string path);
    [DllImport("shell32.dll")] static extern void ILFree(IntPtr pidl);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint GetLongPathNameW(string shortPath, StringBuilder longPath, uint size);

    // %TEMP% is often an 8.3 path (C:\Users\RUNNER~1\...); the shell reports long names.
    public static string LongPath(string path) {
        var text = new StringBuilder(1024);
        return GetLongPathNameW(path, text, 1024) != 0 ? text.ToString() : path;
    }

    const int ShellLevel = 0x0002;     // SHCNRF_ShellLevel: SHChangeNotify events only
    const int NewDelivery = 0x8000;    // SHCNRF_NewDelivery
    const int AllEvents = 0x7FFFFFFF;  // SHCNE_ALLEVENTS
    const uint Message = 0x0400 + 77;  // WM_USER + 77

    readonly IntPtr pidl;
    readonly uint id;
    public readonly List<string> Events = new List<string>();

    public TidyShellWatch(string folder) {
        CreateHandle(new CreateParams());
        pidl = ILCreateFromPathW(folder);
        var entry = new Entry { pidl = pidl, recursive = true };
        id = SHChangeNotifyRegister(Handle, ShellLevel | NewDelivery, AllEvents, Message, 1, ref entry);
    }

    public bool Registered { get { return id != 0; } }

    protected override void WndProc(ref Message m) {
        if (m.Msg == Message) {
            IntPtr pidls;
            int eventId;
            IntPtr locked = SHChangeNotification_Lock(m.WParam, (uint)m.LParam.ToInt64(), out pidls, out eventId);
            if (locked != IntPtr.Zero) {
                string first = PathOf(Marshal.ReadIntPtr(pidls));
                string second = PathOf(Marshal.ReadIntPtr(pidls, IntPtr.Size));
                Events.Add(eventId.ToString("x") + "|" + first + "|" + second);
                SHChangeNotification_Unlock(locked);
            }
            return;
        }
        base.WndProc(ref m);
    }

    static string PathOf(IntPtr item) {
        if (item == IntPtr.Zero) return "";
        var text = new StringBuilder(1024);
        return SHGetPathFromIDListW(item, text) ? text.ToString() : "?";
    }

    public void Dispose() {
        if (id != 0) SHChangeNotifyDeregister(id);
        if (pidl != IntPtr.Zero) ILFree(pidl);
        DestroyHandle();
    }
}
'@
}

$SHCNE_RENAMEITEM = 0x1
$SHCNE_CREATE = 0x2
$SHCNE_DELETE = 0x4

function Wait-Pumping([TidyShellWatch]$Watch, [scriptblock]$Done, [int]$TimeoutMs) {
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    while ($clock.ElapsedMilliseconds -lt $TimeoutMs) {
        [System.Windows.Forms.Application]::DoEvents()
        if (& $Done) { return $true }
        Start-Sleep -Milliseconds 25
    }
    [System.Windows.Forms.Application]::DoEvents()
    return [bool](& $Done)
}

function Find-Event([TidyShellWatch]$Watch, [int]$EventId, [string]$Path, [string]$Second = '') {
    foreach ($e in $Watch.Events) {
        $parts = $e.Split('|')
        if (([Convert]::ToInt32($parts[0], 16) -band $EventId) -ne 0 -and $parts[1] -ieq $Path -and
            ($Second -eq '' -or $parts[2] -ieq $Second)) { return $true }
    }
    return $false
}

function Test-Told([TidyShellWatch]$Watch, [string]$From, [string]$To) {
    return (Find-Event $Watch $SHCNE_RENAMEITEM $From $To) -or
           ((Find-Event $Watch $SHCNE_DELETE $From) -and (Find-Event $Watch $SHCNE_CREATE $To))
}

$sandbox = New-TidySandbox -Exe $Exe
$process = $null
$watch = $null
try {
    $root = [TidyShellWatch]::LongPath($sandbox.Dir)
    $in = Join-Path $root 'in'
    $out = Join-Path $root 'out'
    $control = Join-Path $root 'control'
    New-Item -ItemType Directory -Path $in, $out, $control | Out-Null
    $config = @{
        version = 1; setupComplete = $true; quietPeriodMs = 300; cleanup = @()
        folders = @(@{ path = $in; enabled = $true })
        rules = @(@{ name = 'Docs'; extensions = @('pdf'); destination = $out })
    } | ConvertTo-Json -Depth 5
    [System.IO.File]::WriteAllText((Join-Path $sandbox.Dir 'config.json'), $config, (New-Object System.Text.UTF8Encoding($false)))

    $watch = New-Object TidyShellWatch($root)
    if (-not $watch.Registered) {
        Write-Host 'SKIP: SHChangeNotifyRegister failed (no shell notification service).'
        exit 77
    }

    # Control: a move without SHChangeNotify must not show up at shell level.
    $controlFrom = Join-Path $control 'plain.txt'
    $controlTo = Join-Path $control 'plain-moved.txt'
    [System.IO.File]::WriteAllText($controlFrom, 'x')
    [System.IO.File]::Move($controlFrom, $controlTo)
    $null = Wait-Pumping $watch { $false } 1500
    $controlEvents = @($watch.Events | Where-Object { $_ -like '*plain*' }).Count
    Write-Host "control (plain MoveFileEx): $controlEvents shell-level notification(s)"
    $watch.Events.Clear()

    $process = Start-Tidy -Exe $sandbox.Exe -Arguments @('--portable', '--headless')
    $null = Wait-TidyLog -Path $sandbox.Log -Text 'watching 1 folder(s)' -TimeoutSec 15
    $source = Join-Path $in 'report.pdf'
    $target = Join-Path $out 'report.pdf'
    [System.IO.File]::WriteAllText($source, 'PDF-1.7')
    $null = Wait-TidyLog -Path $sandbox.Log -Text 'moved ' -TimeoutSec 15
    Assert-True (Test-Path -LiteralPath $target) 'report.pdf was not moved'

    $ok = Wait-Pumping $watch { Test-Told $watch $source $target } 5000
    foreach ($e in $watch.Events) { Write-Host "  notification: $e" }
    Assert-True $ok "Explorer was not told about the move from $source to $target"
    Assert-True ($controlEvents -eq 0) 'the control move produced shell-level notifications; the test cannot tell who sent them'

    Stop-Tidy -Process $process -TimeoutSec 10
    Write-Host 'PASS: shell notifications for moves'
} finally {
    if ($null -ne $watch) { $watch.Dispose() }
    if ($null -ne $process -and -not $process.HasExited) { Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue }
    Remove-TidySandbox -Sandbox $sandbox
}
