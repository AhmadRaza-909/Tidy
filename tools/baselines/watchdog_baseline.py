"""Python watchdog baseline for SPEC.md section 10, benchmark 3.

Uses the watchdog package (which on Windows itself calls ReadDirectoryChangesW
from a Python thread) and records when each created file is reported.

Usage: python watchdog_baseline.py <folder> <seconds>
Requires: pip install watchdog
"""

import json
import sys
import threading
import time

from watchdog.events import FileSystemEventHandler
from watchdog.observers import Observer

from measure import detection_ms, percentile, process_stats


class Recorder(FileSystemEventHandler):
    def __init__(self):
        self.lock = threading.Lock()
        self.seen = set()
        self.latencies = []

    def on_created(self, event):
        if event.is_directory:
            return
        now_ns = time.time_ns()
        with self.lock:
            if event.src_path in self.seen:
                return
            self.seen.add(event.src_path)
        latency = detection_ms(event.src_path, now_ns)
        if latency is not None:
            with self.lock:
                self.latencies.append(latency)


def main():
    folder, seconds = sys.argv[1], float(sys.argv[2])
    recorder = Recorder()
    observer = Observer()
    observer.schedule(recorder, folder, recursive=False)
    observer.start()
    time.sleep(seconds)
    observer.stop()
    observer.join()
    cpu_ms, peak_kb, private_kb = process_stats()
    lat = recorder.latencies
    print(json.dumps({
        "tool": "python-watchdog",
        "files": len(lat),
        "detect_p50_ms": percentile(lat, 0.50),
        "detect_p95_ms": percentile(lat, 0.95),
        "detect_p99_ms": percentile(lat, 0.99),
        "cpu_ms": cpu_ms,
        "peak_working_set_kb": peak_kb,
        "private_kb": private_kb,
    }))


if __name__ == "__main__":
    main()
