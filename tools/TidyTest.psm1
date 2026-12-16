# Shared helpers for Tidy's PowerShell integration tests and benchmark scripts.
# Works in Windows PowerShell 5.1 and PowerShell 7.

Set-StrictMode -Version Latest

# Must match kWindowClassName in src/ui/app_ids.h.
$script:TidyWindowClass = 'Tidy.TrayWindow.{DA586DDB-FF34-4D96-AAA9-D43B2D34CBA0}'

if (-not ('TidyNative' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class TidyNative {
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr FindWindowW(string className, string windowName);
    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool QueryProcessCycleTime(IntPtr process, out ulong cycles);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern IntPtr OpenThread(uint access, bool inherit, uint threadId);
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool QueryThreadCycleTime(IntPtr thread, out ulong cycles);
    [DllImport("kernel32.dll")]
    public static extern int GetThreadDescription(IntPtr thread, out IntPtr description);
    [DllImport("kernel32.dll")]
    public static extern IntPtr LocalFree(IntPtr memory);
    [DllImport("kernel32.dll")]
    public static extern bool CloseHandle(IntPtr handle);
    // ThreadQuerySetWin32StartAddress (9): the thread's start routine, as Process Explorer shows it.
    [DllImport("ntdll.dll")]
    public static extern int NtQueryInformationThread(IntPtr thread, int infoClass, out IntPtr info, int length, IntPtr returnLength);
}
'@
}

function Test-TidyRunningInSession {
    <# True if a tidy.exe is already running in the current Windows session. #>
    $session = [System.Diagnostics.Process]::GetCurrentProcess().SessionId
    $running = @(Get-Process -Name tidy -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq $session })
    return $running.Count -gt 0
}

function New-TidySandbox {
    <#
    Copies tidy.exe into a fresh temp folder. With --portable, all data and the log stay there.
    -Configured writes a config.json with setup finished and no watched folders, so the
    first-run wizard does not open and nothing on the machine is organized.
    #>
    param([Parameter(Mandatory = $true)][string]$Exe, [switch]$Configured)
    $dir = Join-Path ([System.IO.Path]::GetTempPath()) ('tidy-it-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
    New-Item -ItemType Directory -Path $dir | Out-Null
    Copy-Item -LiteralPath $Exe -Destination (Join-Path $dir 'tidy.exe')
    if ($Configured) {
        $json = '{"version":1,"setupComplete":true,"folders":[],"cleanup":[]}'
        [System.IO.File]::WriteAllText((Join-Path $dir 'config.json'), $json, (New-Object System.Text.UTF8Encoding($false)))
    }
    [pscustomobject]@{
        Dir = $dir
        Exe = (Join-Path $dir 'tidy.exe')
        Log = (Join-Path $dir 'tidy.log')
    }
}

function Remove-TidySandbox {
    param([Parameter(Mandatory = $true)]$Sandbox)
    Remove-Item -LiteralPath $Sandbox.Dir -Recurse -Force -ErrorAction SilentlyContinue
}

function Start-Tidy {
    <# Starts tidy.exe and caches the process handle so ExitCode is available later. #>
    param([Parameter(Mandatory = $true)][string]$Exe, [string[]]$Arguments = @('--portable'))
    $process = Start-Process -FilePath $Exe -ArgumentList $Arguments -PassThru
    $null = $process.Handle
    return $process
}

function Read-SharedText {
    <# Reads a text file that another process keeps open for writing. #>
    param([Parameter(Mandatory = $true)][string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    $share = [System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete
    $stream = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, $share)
    try {
        $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::UTF8)
        return $reader.ReadToEnd()
    } finally {
        $stream.Dispose()
    }
}

function Wait-TidyLog {
    <# Waits until the log contains $Text; returns the first matching line. Throws on timeout. #>
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Text,
        [int]$TimeoutSec = 10
    )
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSec)
    do {
        $content = Read-SharedText -Path $Path
        foreach ($line in ($content -split "`r?`n")) {
            if ($line.Contains($Text)) { return $line }
        }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Timed out after $TimeoutSec s waiting for '$Text' in $Path. Log so far:`n$content"
}

function Get-TidyWindow {
    <# Returns the hidden tray window of the given process, or [IntPtr]::Zero. #>
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    # [NullString]::Value, not $null: PowerShell turns $null into "" for .NET
    # string parameters, and FindWindowW would then look for an empty title.
    $hwnd = [TidyNative]::FindWindowW($script:TidyWindowClass, [NullString]::Value)
    if ($hwnd -eq [IntPtr]::Zero) { return [IntPtr]::Zero }
    [uint32]$owner = 0
    $null = [TidyNative]::GetWindowThreadProcessId($hwnd, [ref]$owner)
    if ($owner -ne $Process.Id) { return [IntPtr]::Zero }
    return $hwnd
}

function Stop-Tidy {
    <# Asks Tidy to exit the normal way (WM_CLOSE to its window) and waits for it. #>
    param(
        [Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process,
        [int]$TimeoutSec = 10
    )
    if ($Process.HasExited) { return }
    $hwnd = Get-TidyWindow -Process $Process
    if ($hwnd -eq [IntPtr]::Zero) { throw "Tidy window for PID $($Process.Id) not found" }
    $WM_CLOSE = 0x0010
    if (-not [TidyNative]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)) {
        throw "PostMessageW(WM_CLOSE) failed"
    }
    if (-not $Process.WaitForExit($TimeoutSec * 1000)) {
        throw "Tidy (PID $($Process.Id)) did not exit within $TimeoutSec s after WM_CLOSE"
    }
}

function Get-TidyCycles {
    <#
    Exact CPU cycles consumed by all threads of the process so far. Unlike
    TotalProcessorTime, which the kernel samples at clock ticks (~15.6 ms), the cycle
    counter is read from the processor on every context switch.
    #>
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    [uint64]$cycles = 0
    if (-not [TidyNative]::QueryProcessCycleTime($Process.Handle, [ref]$cycles)) {
        throw "QueryProcessCycleTime failed for PID $($Process.Id)"
    }
    return $cycles
}

function Get-TidyThreadCycles {
    <#
    Per-thread CPU cycles, names (SetThreadDescription) and start address for every
    thread of the process. Returns a hashtable: thread id -> object with Id, Name,
    Cycles, Start ("module.dll+0xoffset"; it tells Tidy's threads from Windows
    thread-pool threads, which start in ntdll.dll).
    #>
    param([Parameter(Mandatory = $true)][System.Diagnostics.Process]$Process)
    $THREAD_QUERY_INFORMATION = 0x0040
    $THREAD_QUERY_LIMITED_INFORMATION = 0x0800
    $Process.Refresh()
    $modules = @()
    try { $modules = @($Process.Modules | ForEach-Object { [pscustomobject]@{ Name = $_.ModuleName; Base = $_.BaseAddress.ToInt64(); Size = [int64]$_.ModuleMemorySize } }) } catch { }
    $result = @{}
    foreach ($thread in $Process.Threads) {
        $handle = [TidyNative]::OpenThread($THREAD_QUERY_INFORMATION -bor $THREAD_QUERY_LIMITED_INFORMATION, $false, [uint32]$thread.Id)
        if ($handle -eq [IntPtr]::Zero) { continue }  # thread exited meanwhile
        try {
            [uint64]$cycles = 0
            $null = [TidyNative]::QueryThreadCycleTime($handle, [ref]$cycles)
            $name = ''
            $text = [IntPtr]::Zero
            if ([TidyNative]::GetThreadDescription($handle, [ref]$text) -ge 0 -and $text -ne [IntPtr]::Zero) {
                $name = [System.Runtime.InteropServices.Marshal]::PtrToStringUni($text)
                $null = [TidyNative]::LocalFree($text)
            }
            $start = ''
            $address = [IntPtr]::Zero
            if ([TidyNative]::NtQueryInformationThread($handle, 9, [ref]$address, [IntPtr]::Size, [IntPtr]::Zero) -eq 0) {
                $a = $address.ToInt64()
                $start = '0x{0:x}' -f $a
                foreach ($m in $modules) {
                    if ($a -ge $m.Base -and $a -lt $m.Base + $m.Size) { $start = '{0}+0x{1:x}' -f $m.Name, ($a - $m.Base); break }
                }
            }
            $result[[int]$thread.Id] = [pscustomobject]@{ Id = [int]$thread.Id; Name = $name; Cycles = $cycles; Start = $start }
        } finally {
            $null = [TidyNative]::CloseHandle($handle)
        }
    }
    return $result
}

function Get-CyclesPerMillisecond {
    <#
    Calibrates the CPU cycle counter: spins this thread for -Milliseconds and divides
    the cycles it was charged (QueryThreadCycleTime) by the elapsed time. Converts the
    exact cycle counts of the other helpers into CPU time. Run it on an otherwise idle
    machine; the median of three short spins is returned.
    #>
    param([int]$Milliseconds = 200)
    $self = [IntPtr](-2)   # GetCurrentThread() pseudo-handle
    $rates = @()
    for ($i = 0; $i -lt 3; $i++) {
        [uint64]$c0 = 0
        [uint64]$c1 = 0
        $null = [TidyNative]::QueryThreadCycleTime($self, [ref]$c0)
        $clock = [System.Diagnostics.Stopwatch]::StartNew()
        while ($clock.ElapsedMilliseconds -lt $Milliseconds) { }
        $null = [TidyNative]::QueryThreadCycleTime($self, [ref]$c1)
        $rates += [double]($c1 - $c0) / $clock.Elapsed.TotalMilliseconds
    }
    return ($rates | Sort-Object)[1]
}

function Assert-True {
    param([Parameter(Mandatory = $true)][bool]$Condition, [Parameter(Mandatory = $true)][string]$Message)
    if (-not $Condition) { throw "ASSERTION FAILED: $Message" }
}

Export-ModuleMember -Function Test-TidyRunningInSession, New-TidySandbox, Remove-TidySandbox, Start-Tidy,
    Read-SharedText, Wait-TidyLog, Get-TidyWindow, Stop-Tidy, Get-TidyCycles, Get-TidyThreadCycles,
    Get-CyclesPerMillisecond, Assert-True
