"""Where do the bytes of tidy.exe go? Summarizes an MSVC linker map (/MAP).

Every public and static symbol is attributed to the object file or library it came
from; its size is the distance to the next symbol in the same section. With /LTCG,
inlined code counts toward the function it was inlined into.

Usage: python map_summary.py build/release/bin/tidy.map [--top 20]
Prints Markdown tables (development tool; not shipped).
"""

import re
import sys
from collections import defaultdict

SYMBOL = re.compile(r"^\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+(\S+)\s+([0-9a-fA-F]{16})\s+(?:[fi]\s+)*(\S+)\s*$")
SECTION = re.compile(r"^\s*([0-9a-fA-F]{4}):([0-9a-fA-F]{8})\s+([0-9a-fA-F]{8})H\s+(\S+)\s+(CODE|DATA)\s*$")

CORE = {"cleanup", "cli", "config", "defaults", "destination", "engine", "engine_pipeline",
        "event_queue", "filters", "history", "json", "known_folders", "log", "mover",
        "organize", "path", "paths", "pending", "rules", "scan", "source_info", "stability",
        "system", "text", "watcher"}


def category(origin):
    if ":" in origin:
        lib = origin.split(":", 1)[0].lower()
        if lib.startswith("libcpmt"):
            return "C++ standard library (libcpmt)"
        if lib.startswith(("libucrt", "libcmt", "libvcruntime")):
            return "C runtime (libucrt, libcmt, libvcruntime)"
        if lib.startswith("tidy_core"):
            return "tidy_core"
        return "import stubs and other libraries"
    name = origin.lower().removesuffix(".obj").removesuffix(".cpp")
    if name in CORE:
        return "tidy_core"
    if name in {"main", "resources.res"} or origin.lower().endswith(".res"):
        return "tidy.exe (main, UI, resources)"
    return "tidy.exe (main, UI, resources)" if not origin.startswith("<") else "linker generated"


def main():
    path = sys.argv[1]
    top = int(sys.argv[sys.argv.index("--top") + 1]) if "--top" in sys.argv else 20
    sections = {}  # section number -> (length, class)
    symbols = []   # (section, offset, origin)
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = SECTION.match(line)
            if m:
                sec = int(m.group(1), 16)
                end = int(m.group(2), 16) + int(m.group(3), 16)
                length, cls = sections.get(sec, (0, m.group(5)))
                sections[sec] = (max(length, end), cls)
                continue
            m = SYMBOL.match(line)
            if m and int(m.group(1), 16) != 0:
                origin = m.group(5)
                if origin.startswith("<"):
                    origin = "<linker>"
                symbols.append((int(m.group(1), 16), int(m.group(2), 16), origin))
    symbols.sort()
    by_origin = defaultdict(lambda: [0, 0])  # origin -> [code, data]
    for i, (sec, off, origin) in enumerate(symbols):
        nxt = symbols[i + 1] if i + 1 < len(symbols) else None
        end = nxt[1] if nxt and nxt[0] == sec else sections.get(sec, (off, "DATA"))[0]
        size = max(0, end - off)
        is_code = sections.get(sec, (0, "DATA"))[1] == "CODE"
        by_origin[origin][0 if is_code else 1] += size

    by_category = defaultdict(lambda: [0, 0])
    for origin, (code, data) in by_origin.items():
        c = by_category[category(origin)]
        c[0] += code
        c[1] += data
    total_code = sum(v[0] for v in by_category.values())
    total_data = sum(v[1] for v in by_category.values())

    print("| Part | Code | Data | Share of code |")
    print("|---|---|---|---|")
    for name, (code, data) in sorted(by_category.items(), key=lambda kv: -kv[1][0]):
        share = 100.0 * code / total_code if total_code else 0
        print(f"| {name} | {code / 1024:,.1f} KB | {data / 1024:,.1f} KB | {share:.0f} % |")
    print(f"| **Total** | **{total_code / 1024:,.1f} KB** | **{total_data / 1024:,.1f} KB** | |")
    print()
    print(f"| Largest {top} contributors (object or library:object) | Code | Data |")
    print("|---|---|---|")
    ranked = sorted(by_origin.items(), key=lambda kv: -(kv[1][0] + kv[1][1]))[:top]
    for origin, (code, data) in ranked:
        print(f"| `{origin}` | {code / 1024:,.1f} KB | {data / 1024:,.1f} KB |")


if __name__ == "__main__":
    main()
