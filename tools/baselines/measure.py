"""Shared measurement helpers for the Python baselines (Windows only)."""

import ctypes
import ctypes.wintypes as wt
import os
import time


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", wt.DWORD),
        ("PageFaultCount", wt.DWORD),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]


def process_stats():
    """(cpu_ms, peak_working_set_kb, private_kb) of this process."""
    counters = PROCESS_MEMORY_COUNTERS_EX()
    counters.cb = ctypes.sizeof(counters)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    # Explicit types: the pseudo-handle (-1) does not fit ctypes' default int.
    kernel32.GetCurrentProcess.restype = wt.HANDLE
    kernel32.GetCurrentProcess.argtypes = []
    kernel32.K32GetProcessMemoryInfo.restype = wt.BOOL
    kernel32.K32GetProcessMemoryInfo.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS_EX), wt.DWORD]
    if not kernel32.K32GetProcessMemoryInfo(kernel32.GetCurrentProcess(), ctypes.byref(counters), counters.cb):
        raise ctypes.WinError(ctypes.get_last_error())
    cpu_ms = time.process_time() * 1000.0
    return round(cpu_ms, 1), counters.PeakWorkingSetSize // 1024, counters.PrivateUsage // 1024


def detection_ms(path, now_ns):
    """Milliseconds from the file's creation time to now_ns, or None if it vanished."""
    try:
        st = os.stat(path)
    except OSError:
        return None
    created_ns = getattr(st, "st_birthtime_ns", None) or st.st_ctime_ns  # creation time on Windows
    return (now_ns - created_ns) / 1e6


def percentile(values, p):
    if not values:
        return 0.0
    ordered = sorted(values)
    index = min(len(ordered) - 1, int(p * (len(ordered) - 1) + 0.5))
    return round(ordered[index], 1)
