"""Naive polling organizer baseline for SPEC.md section 10, benchmark 3.

Lists the folder once per second (like a simple script or a scheduled task
would) and records when each new file is first seen. Prints one JSON line with
the same fields as tidy_watch and watchdog_baseline.py.

Usage: python poll_baseline.py <folder> <seconds> [interval_s]
"""

import json
import os
import sys
import time

from measure import detection_ms, percentile, process_stats


def main():
    folder, seconds = sys.argv[1], float(sys.argv[2])
    interval = float(sys.argv[3]) if len(sys.argv) > 3 else 1.0
    seen = set(os.listdir(folder))
    latencies = []
    end = time.time() + seconds
    while time.time() < end:
        time.sleep(interval)
        now_ns = time.time_ns()
        for name in os.listdir(folder):
            if name in seen:
                continue
            seen.add(name)
            latency = detection_ms(os.path.join(folder, name), now_ns)
            if latency is not None:
                latencies.append(latency)
    cpu_ms, peak_kb, private_kb = process_stats()
    print(json.dumps({
        "tool": "poll-1s",
        "files": len(latencies),
        "detect_p50_ms": percentile(latencies, 0.50),
        "detect_p95_ms": percentile(latencies, 0.95),
        "detect_p99_ms": percentile(latencies, 0.99),
        "cpu_ms": cpu_ms,
        "peak_working_set_kb": peak_kb,
        "private_kb": private_kb,
    }))


if __name__ == "__main__":
    main()
