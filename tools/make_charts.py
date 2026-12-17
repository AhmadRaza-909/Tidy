"""Renders the charts in docs/charts/ from docs/charts/bench-data.json.

Development tool (not shipped). Plain SVG text, no third-party packages, so the
charts can be rebuilt anywhere with Python 3:

    python tools/make_charts.py

Each chart is a horizontal bar chart: one group per label, one bar per series.
"""

import json
import math
import os
from xml.sax.saxutils import escape

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHARTS = os.path.join(ROOT, "docs", "charts")
COLORS = ["#2f6db5", "#e07b28", "#4c9a52", "#8c5bb5", "#b5443b"]
FONT = "font-family='Segoe UI, Helvetica, Arial, sans-serif'"


def fmt(value):
    if value >= 100:
        return f"{value:,.0f}"
    if value >= 10:
        return f"{value:.1f}"
    return f"{value:.2f}".rstrip("0").rstrip(".") if value else "0"


def bar_chart(spec):
    labels = spec["labels"]
    series = spec["series"]  # [{"name": ..., "values": [...]}]
    log = spec.get("log", False)
    unit = spec.get("unit", "")
    target = spec.get("target")  # {"value": x, "label": "..."} draws a dashed line
    width, left, right = 760, 230, 90
    bar_h, gap = 18, 4
    group_h = len(series) * (bar_h + gap) + 14
    top = 80 if len(series) > 1 else 62
    height = top + len(labels) * group_h + 40
    values = [v for s in series for v in s["values"] if v is not None]
    if target:
        values.append(target["value"])
    vmax = max(values) if values else 1
    if log:
        vmin = min(v for v in values if v > 0)
        lo = 10 ** math.floor(math.log10(vmin))
        hi = 10 ** math.ceil(math.log10(vmax))

        def x(v):
            v = max(v, lo)
            return left + (width - left - right) * (math.log10(v) - math.log10(lo)) / (math.log10(hi) - math.log10(lo))

        ticks = [10 ** e for e in range(int(math.log10(lo)), int(math.log10(hi)) + 1)]
    else:
        step = 10 ** math.floor(math.log10(vmax)) if vmax > 0 else 1
        hi = math.ceil(vmax / step) * step

        def x(v):
            return left + (width - left - right) * v / hi

        ticks = [hi * i / 5 for i in range(6)]
    out = [f"<svg xmlns='http://www.w3.org/2000/svg' width='{width}' height='{height}' viewBox='0 0 {width} {height}'>",
           f"<rect width='100%' height='100%' fill='white'/>",
           f"<text x='16' y='26' font-size='16' font-weight='600' {FONT}>{escape(spec['title'])}</text>"]
    if spec.get("subtitle"):
        out.append(f"<text x='16' y='44' font-size='11.5' fill='#555' {FONT}>{escape(spec['subtitle'])}</text>")
    axis_y = height - 34
    for t in ticks:
        tx = x(t)
        out.append(f"<line x1='{tx:.1f}' y1='{top - 6}' x2='{tx:.1f}' y2='{axis_y}' stroke='#e3e3e3'/>")
        out.append(f"<text x='{tx:.1f}' y='{axis_y + 14}' font-size='10.5' text-anchor='middle' fill='#555' {FONT}>{fmt(t)}</text>")
    out.append(f"<text x='{(left + width - right) / 2:.0f}' y='{axis_y + 28}' font-size='11' text-anchor='middle' fill='#333' {FONT}>{escape(unit + (' (log scale)' if log else ''))}</text>")
    for gi, label in enumerate(labels):
        gy = top + gi * group_h
        out.append(f"<text x='{left - 10}' y='{gy + (len(series) * (bar_h + gap)) / 2 + 4:.1f}' font-size='12' text-anchor='end' {FONT}>{escape(label)}</text>")
        for si, s in enumerate(series):
            v = s["values"][gi]
            if v is None:
                continue
            y = gy + si * (bar_h + gap)
            w = max(1.0, x(v) - left)
            out.append(f"<rect x='{left}' y='{y}' width='{w:.1f}' height='{bar_h}' fill='{COLORS[si % len(COLORS)]}'/>")
            out.append(f"<text x='{left + w + 5:.1f}' y='{y + bar_h - 5}' font-size='11' {FONT}>{fmt(v)}</text>")
    if target:
        tx = x(target["value"])
        out.append(f"<line x1='{tx:.1f}' y1='{top - 6}' x2='{tx:.1f}' y2='{axis_y}' stroke='#b5443b' stroke-dasharray='5,4' stroke-width='1.5'/>")
        out.append(f"<text x='{tx + 4:.1f}' y='{top - 9}' font-size='11' fill='#b5443b' {FONT}>{escape(target['label'])}</text>")
    if len(series) > 1:
        lx = 16
        for si, s in enumerate(series):
            out.append(f"<rect x='{lx}' y='52' width='10' height='10' fill='{COLORS[si % len(COLORS)]}'/>")
            out.append(f"<text x='{lx + 14}' y='61' font-size='11' {FONT}>{escape(s['name'])}</text>")
            lx += 14 + 6 * len(s["name"]) + 22
    out.append("</svg>")
    return "\n".join(out) + "\n"


def main():
    with open(os.path.join(CHARTS, "bench-data.json"), encoding="utf-8") as f:
        charts = json.load(f)
    for name, spec in charts.items():
        path = os.path.join(CHARTS, name + ".svg")
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(bar_chart(spec))
        print("wrote", os.path.relpath(path, ROOT))


if __name__ == "__main__":
    main()
