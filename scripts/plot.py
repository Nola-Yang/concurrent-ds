#!/usr/bin/env python3
"""Render the benchmark CSVs as standalone SVG line charts.

No third-party dependencies -- we emit SVG by hand so the charts render directly
on GitHub and in any browser. Throughput spans several orders of magnitude, so
the y-axis is log scale.

Usage: python3 scripts/plot.py
Reads results/*.csv, writes results/*.svg.
"""

import csv
import math
import os

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RESULTS = os.path.join(HERE, "results")

# Colorblind-friendly palette (Wong).
COLORS = ["#0072B2", "#D55E00", "#009E73", "#CC79A7", "#E69F00", "#56B4E9"]

W, H = 760, 460
ML, MR, MT, MB = 78, 170, 48, 64  # margins (room on the right for the legend)
PW, PH = W - ML - MR, H - MT - MB


def human(v):
    for unit, scale in (("B", 1e9), ("M", 1e6), ("K", 1e3)):
        if v >= scale:
            return f"{v / scale:.1f}{unit}".replace(".0", "")
    return str(int(v))


def line_chart(path, title, series, xvals, xlabel, ylabel, xfmt=str):
    """series: dict name -> {x: y}. xvals: ordered list of x categories."""
    ys = [y for s in series.values() for y in s.values() if y > 0]
    ymin, ymax = min(ys), max(ys)
    lo = math.floor(math.log10(ymin))
    hi = math.ceil(math.log10(ymax))

    def px(i):
        return ML + (PW * i / (len(xvals) - 1) if len(xvals) > 1 else PW / 2)

    def py(v):
        v = max(v, 10 ** lo)
        return MT + PH * (1 - (math.log10(v) - lo) / (hi - lo))

    s = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" '
         f'viewBox="0 0 {W} {H}" font-family="-apple-system,Segoe UI,Roboto,sans-serif">']
    s.append(f'<rect width="{W}" height="{H}" fill="white"/>')
    s.append(f'<text x="{ML}" y="26" font-size="17" font-weight="600">{title}</text>')

    # horizontal gridlines + y tick labels (each power of ten)
    for e in range(lo, hi + 1):
        y = py(10 ** e)
        s.append(f'<line x1="{ML}" y1="{y:.1f}" x2="{ML + PW}" y2="{y:.1f}" '
                 f'stroke="#e6e6e6"/>')
        s.append(f'<text x="{ML - 10}" y="{y + 4:.1f}" font-size="12" '
                 f'text-anchor="end" fill="#555">{human(10 ** e)}</text>')

    # axes
    s.append(f'<line x1="{ML}" y1="{MT}" x2="{ML}" y2="{MT + PH}" stroke="#333"/>')
    s.append(f'<line x1="{ML}" y1="{MT + PH}" x2="{ML + PW}" y2="{MT + PH}" stroke="#333"/>')

    # x tick labels
    for i, xv in enumerate(xvals):
        x = px(i)
        s.append(f'<text x="{x:.1f}" y="{MT + PH + 22}" font-size="12" '
                 f'text-anchor="middle" fill="#555">{xfmt(xv)}</text>')
    s.append(f'<text x="{ML + PW / 2:.1f}" y="{H - 16}" font-size="13" '
             f'text-anchor="middle">{xlabel}</text>')
    s.append(f'<text transform="translate(20,{MT + PH / 2:.1f}) rotate(-90)" '
             f'font-size="13" text-anchor="middle">{ylabel}</text>')

    # series
    for k, (name, pts) in enumerate(series.items()):
        color = COLORS[k % len(COLORS)]
        path_pts = [f"{px(i):.1f},{py(pts[xv]):.1f}"
                    for i, xv in enumerate(xvals) if xv in pts and pts[xv] > 0]
        s.append(f'<polyline points="{" ".join(path_pts)}" fill="none" '
                 f'stroke="{color}" stroke-width="2.5"/>')
        for i, xv in enumerate(xvals):
            if xv in pts and pts[xv] > 0:
                s.append(f'<circle cx="{px(i):.1f}" cy="{py(pts[xv]):.1f}" r="3.5" '
                         f'fill="{color}"/>')
        ly = MT + 8 + k * 22
        s.append(f'<line x1="{ML + PW + 18}" y1="{ly}" x2="{ML + PW + 40}" y2="{ly}" '
                 f'stroke="{color}" stroke-width="2.5"/>')
        s.append(f'<text x="{ML + PW + 46}" y="{ly + 4}" font-size="12.5">{name}</text>')

    s.append("</svg>")
    with open(path, "w") as f:
        f.write("\n".join(s))
    print("wrote", os.path.relpath(path, HERE))


def load(name):
    with open(os.path.join(RESULTS, name)) as f:
        return list(csv.DictReader(f))


def by_type(rows, xkey):
    series, xs = {}, []
    for r in rows:
        x = int(r[xkey])
        series.setdefault(r["type"], {})[x] = int(r["throughput"])
        if x not in xs:
            xs.append(x)
    return series, sorted(xs)


def main():
    rows = load("counters.csv")
    series, xs = by_type(rows, "threads")
    line_chart(os.path.join(RESULTS, "counters_scaling.svg"),
               "Counter throughput vs. threads",
               series, xs, "threads", "increments / sec")

    rows = load("hashset_scaling.csv")
    series, xs = by_type(rows, "threads")
    line_chart(os.path.join(RESULTS, "hashset_scaling.svg"),
               "Hash-set throughput vs. threads  (key range 1M)",
               series, xs, "threads", "operations / sec")

    rows = load("hashset_contention.csv")
    series, xs = by_type(rows, "keyRange")
    line_chart(os.path.join(RESULTS, "hashset_contention.svg"),
               "Hash-set throughput vs. contention  (max threads)",
               series, xs, "key range (smaller = more contention)",
               "operations / sec", xfmt=human)


if __name__ == "__main__":
    main()
