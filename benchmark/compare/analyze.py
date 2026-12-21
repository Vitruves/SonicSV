#!/usr/bin/env python3
"""Statistics and charts for the comparison benchmark.

Reads   benchmark/results/native.csv, readers.csv (written by run.py)
Writes  benchmark/results/summary.csv      median throughput and 95% CI per parser and corpus
        benchmark/results/comparisons.csv  SonicSV against each parser: speedup, CI, test, effect size
        img/bench-*-{light,dark}.svg       the charts in the README
(scaling.csv, when present, adds the thread-scaling chart and table.)
Prints  the Markdown tables used in the README.

Statistics, all on matched rounds (run.py runs every parser once per round):
  throughput    median over rounds; 95% CI by percentile bootstrap of rounds (10,000 resamples)
  speedup       median over rounds of time(other) / time(SonicSV); CI by the same bootstrap
  test          two-sided Wilcoxon signed-rank on the per-round log ratios, Holm-adjusted over all comparisons
  effect size   share of rounds in which SonicSV was the faster of the pair

Usage: analyze.py RESULTS_DIR IMG_DIR      (needs numpy and scipy)
"""
import csv
import json
import os
import sys
from collections import defaultdict

import numpy as np
from scipy import stats

BOOT = 10_000
ME = "SonicSV"
FONT = "-apple-system, BlinkMacSystemFont, 'Segoe UI', system-ui, sans-serif"
THEMES = {
    "light": {"ink": "#191919", "ink2": "#666666", "grid": "#e7e7e7", "axis": "#c2c2c2", "accent": "#008a17", "muted": "#b4b4b4", "surface": "#ffffff",
              "series": ["#257de0", "#f47230", "#00b894"]},
    "dark": {"ink": "#efefef", "ink2": "#9c9c9c", "grid": "#262c34", "axis": "#474d55", "accent": "#0aac23", "muted": "#5b6068", "surface": "#0d1117",
             "series": ["#338ced", "#e76624", "#00a888"]},
}


# ---------------------------------------------------------------- data

def load(path, order=()):
    """-> {corpus: {parser: array of seconds indexed by round}}, {corpus: file bytes}"""
    raw, size = defaultdict(lambda: defaultdict(dict)), {}
    for r in csv.DictReader(open(path)):
        raw[r["corpus"]][r["parser"]][int(r["round"])] = int(r["ns"]) / 1e9
        size[r["corpus"]] = int(r["file_bytes"])
    out = {}
    for corpus in [c for c in order if c in raw] + [c for c in raw if c not in order]:
        parsers = raw[corpus]
        rounds = sorted(set.intersection(*(set(v) for v in parsers.values())))
        out[corpus] = {p: np.array([v[i] for i in rounds]) for p, v in parsers.items()}
    return out, size


def boot_index(n, rng):
    return rng.integers(0, n, size=(BOOT, n))


def ci(values):
    return np.percentile(values, [2.5, 97.5])


def analyse(times, size, rng):
    """Per-corpus medians and CIs, the geometric mean across corpora, and SonicSV-vs-other comparisons."""
    corpora = list(times)
    parsers = list(times[corpora[0]])
    n = min(len(times[c][parsers[0]]) for c in corpora)
    idx = boot_index(n, rng)
    gbps = {c: {p: size[c] / times[c][p][:n] / 1e9 for p in parsers} for c in corpora}
    summary, boot_med = {}, {}
    for c in corpora:
        for p in parsers:
            b = np.median(gbps[c][p][idx], axis=1)
            boot_med[c, p] = b
            summary[c, p] = (float(np.median(gbps[c][p])), *ci(b), n)
    geo = {}
    for p in parsers:
        point = float(np.exp(np.mean([np.log(summary[c, p][0]) for c in corpora])))
        b = np.exp(np.mean([np.log(boot_med[c, p]) for c in corpora], axis=0))
        geo[p] = (point, *ci(b))
    comps, geo_speed = [], {}
    ref = [p for p in parsers if p.startswith(ME)][0]
    for p in parsers:
        if p.startswith(ME):
            continue
        logs = []
        for c in corpora:
            ratio = times[c][p][:n] / times[c][ref][:n]
            b = np.median(ratio[idx], axis=1)
            logs.append(np.log(b))
            w = stats.wilcoxon(np.log(ratio))
            comps.append({"corpus": c, "parser": p, "speedup": float(np.median(ratio)), "lo": ci(b)[0], "hi": ci(b)[1],
                          "p": float(w.pvalue), "wins": float(np.mean(ratio > 1)), "n": n})
        b = np.exp(np.mean(logs, axis=0))
        point = float(np.exp(np.mean([np.log(x["speedup"]) for x in comps if x["parser"] == p])))
        geo_speed[p] = (point, *ci(b))
    # Holm step-down over every comparison of this tier.
    order = sorted(range(len(comps)), key=lambda i: comps[i]["p"])
    running = 0.0
    for rank, i in enumerate(order):
        running = max(running, min(1.0, comps[i]["p"] * (len(comps) - rank)))
        comps[i]["p_holm"] = running
    return {"corpora": corpora, "parsers": parsers, "summary": summary, "geo": geo, "comps": comps, "geo_speed": geo_speed, "n": n, "ref": ref}


# ---------------------------------------------------------------- svg

class Svg:
    def __init__(self, w, h, theme):
        self.w, self.h, self.t, self.el = w, h, THEMES[theme], []

    def text(self, x, y, s, size=12, color="ink", anchor="start", weight=400):
        s = str(s).replace("&", "&amp;").replace("<", "&lt;")
        self.el.append('<text x="%.1f" y="%.1f" font-size="%d" fill="%s" text-anchor="%s" font-weight="%d">%s</text>' % (x, y, size, self.t[color], anchor, weight, s))

    def line(self, x1, y1, x2, y2, color="grid", width=1.0, dash=None):
        d = ' stroke-dasharray="%s"' % dash if dash else ""
        self.el.append('<line x1="%.1f" y1="%.1f" x2="%.1f" y2="%.1f" stroke="%s" stroke-width="%.1f" stroke-linecap="round"%s/>' % (x1, y1, x2, y2, self.t[color], width, d))

    def bar(self, x, y, w, h, color):
        """Horizontal bar: square at the baseline, 4px rounded data end."""
        r = min(4.0, h / 2, max(w, 0.0))
        w = max(w, 1.0)
        self.el.append('<path d="M%.1f,%.1f h%.1f a%.1f,%.1f 0 0 1 %.1f,%.1f v%.1f a%.1f,%.1f 0 0 1 %.1f,%.1f h%.1f z" fill="%s"/>' % (x, y, w - r, r, r, r, r, h - 2 * r, r, r, -r, r, -(w - r), self.t[color]))

    def dot(self, x, y, r, color, hollow=False):
        if hollow:
            self.el.append('<circle cx="%.1f" cy="%.1f" r="%.1f" fill="%s" stroke="%s" stroke-width="1.5"/>' % (x, y, r - 0.75, self.t["surface"], self.t[color]))
        else:
            self.el.append('<circle cx="%.1f" cy="%.1f" r="%.1f" fill="%s" stroke="%s" stroke-width="2"/>' % (x, y, r + 1, self.t[color], self.t["surface"]))

    def whisker(self, x1, x2, y, color="ink"):
        self.line(x1, y, x2, y, color, 1.5)
        for x in (x1, x2):
            self.line(x, y - 3, x, y + 3, color, 1.5)

    def save(self, path, title):
        head = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 %d %d" width="%d" height="%d" font-family="%s" role="img" aria-label="%s">' % (self.w, self.h, self.w, self.h, FONT, title)
        open(path, "w").write(head + "\n" + "\n".join(self.el) + "\n</svg>\n")


def fmt(v):
    return "%.2f" % v if v < 10 else "%.1f" % v


def nice_ticks(vmax, target=5):
    step = 10 ** np.floor(np.log10(vmax / target))
    for m in (1, 2, 2.5, 5, 10):
        if vmax / (step * m) <= target:
            step *= m
            break
    return [step * i for i in range(int(vmax / step) + 1)]


def header(s, title, subtitle):
    s.text(0, 20, title, 16, "ink", weight=600)
    for i, line in enumerate(subtitle):
        s.text(0, 40 + 16 * i, line, 12, "ink2")
    return 40 + 16 * len(subtitle)


def color_of(parser):
    return "accent" if parser.startswith(ME) else "muted"


def chart_overview(a, path, theme, where):
    order = sorted(a["parsers"], key=lambda p: -a["geo"][p][0])
    W, gutter, pitch, thick, right = 880, 150, 34, 18, 70
    s = Svg(W, 0, theme)
    top = header(s, "Parsing throughput, one thread, data in memory", ["Geometric mean over six corpora, GB/s. Bars: median of %d matched rounds. Whiskers: 95%% bootstrap CI. %s." % (a["n"], where), "Higher is better."]) + 6
    plot_w = W - gutter - right
    vmax = max(a["geo"][p][2] for p in order) * 1.02
    ticks = nice_ticks(vmax)
    scale = plot_w / max(vmax, ticks[-1])
    bottom = top + pitch * len(order)
    for t in ticks:
        x = gutter + t * scale
        s.line(x, top, x, bottom, "grid")
        s.text(x, bottom + 16, ("%g" % t), 11, "ink2", "middle")
    s.text(gutter + plot_w, bottom + 34, "GB/s", 11, "ink2", "end")
    for i, p in enumerate(order):
        v, lo, hi = a["geo"][p]
        y = top + i * pitch + (pitch - thick) / 2
        s.text(gutter - 10, y + thick / 2 + 4.5, p, 13, "ink", "end", 600 if p == ME else 400)
        s.bar(gutter, y, v * scale, thick, color_of(p))
        s.whisker(gutter + lo * scale, gutter + hi * scale, y + thick / 2)
        s.text(gutter + hi * scale + 8, y + thick / 2 + 4.5, fmt(v), 12, "ink", weight=600 if p == ME else 400)
    s.line(gutter, top, gutter, bottom, "axis")
    s.h = bottom + 44
    s.save(path, "Parsing throughput by parser")


def panels(a, path, theme, title, subtitle, order, corpora, descriptions, cols, label):
    """Small multiples: one panel per corpus, same parser order in every panel, each panel on its own scale."""
    W, gutter, gap, pitch, thick, tip = 880, 150, 22, 22, 12, 46
    s = Svg(W, 0, theme)
    top0 = header(s, title, subtitle) + 8
    pw = (W - gutter - gap * (cols - 1)) / cols
    ph = pitch * len(order)
    for k, c in enumerate(corpora):
        col, row = k % cols, k // cols
        x0 = gutter + col * (pw + gap)
        y0 = top0 + row * (ph + 62)
        s.text(x0, y0 + 12, c, 13, "ink", weight=600)
        s.text(x0, y0 + 27, descriptions[c], 11, "ink2")
        y1 = y0 + 38
        vmax = max(a["summary"][c, p][2] for p in order)
        scale = (pw - tip) / vmax
        for i, p in enumerate(order):
            v, lo, hi, _ = a["summary"][c, p]
            y = y1 + i * pitch + (pitch - thick) / 2
            if col == 0:
                s.text(gutter - 10, y + thick / 2 + 4, label(p), 12, "ink", "end", 600 if p.startswith(ME) else 400)
            s.bar(x0, y, v * scale, thick, color_of(p))
            s.whisker(x0 + lo * scale, x0 + hi * scale, y + thick / 2)
            s.text(x0 + hi * scale + 7, y + thick / 2 + 4, fmt(v), 11, "ink", weight=600 if p.startswith(ME) else 400)
        s.line(x0, y1, x0, y1 + ph, "axis")
        s.h = y1 + ph + 14
    s.save(path, title)


def chart_speedup(a, path, theme):
    order = sorted(a["geo_speed"], key=lambda p: a["geo_speed"][p][0])
    comps = a["comps"]
    W, gutter, pitch, right = 880, 150, 36, 70
    s = Svg(W, 0, theme)
    nsig = sum(1 for x in comps if x["p_holm"] < 0.05 and x["speedup"] > 1)
    sub = ["Time of each parser divided by SonicSV's, same round. Large dot: geometric mean over six corpora with 95% bootstrap CI.",
           "Small dots: one corpus each. Faster with p < 0.05 in %d of %d comparisons (Wilcoxon signed-rank, Holm-adjusted); hollow dots are the rest." % (nsig, len(comps))]
    top = header(s, "How many times faster SonicSV is", sub) + 10
    lo = min(min(x["lo"] for x in comps), 1.0)
    hi = max(x["hi"] for x in comps)
    ticks = [t for t in (0.5, 1, 2, 5, 10, 20, 50, 100) if lo * 0.9 <= t <= hi * 1.25] or [1]
    lmin, lmax = np.log(min(lo * 0.9, ticks[0])), np.log(max(hi * 1.15, ticks[-1]))
    plot_w = W - gutter - right
    X = lambda v: gutter + (np.log(v) - lmin) / (lmax - lmin) * plot_w
    bottom = top + pitch * len(order)
    for t in ticks:
        s.line(X(t), top, X(t), bottom, "grid")
        s.text(X(t), bottom + 16, "%g\u00d7" % t, 11, "ink2", "middle")
    s.line(X(1), top - 4, X(1), bottom, "ink2", 1.5, "6 4")
    s.text(X(1) + 6, top + 2, "parity, 1\u00d7", 11, "ink2")
    for i, p in enumerate(order):
        y = top + i * pitch + pitch / 2
        v, glo, ghi = a["geo_speed"][p]
        rows = [x for x in comps if x["parser"] == p]
        s.text(gutter - 10, y + 4.5, "vs " + p, 13, "ink", "end")
        for x in rows:
            s.dot(X(x["speedup"]), y, 3.5, "muted", hollow=not (x["p_holm"] < 0.05 and x["speedup"] > 1))
        s.whisker(X(glo), X(ghi), y)
        s.dot(X(v), y, 5.5, "accent")
        s.text(max(X(max(x["speedup"] for x in rows)), X(ghi)) + 12, y + 4.5, "%s\u00d7" % fmt(v), 12, "ink", weight=600)
    s.h = bottom + 28
    s.save(path, "SonicSV speedup over each parser")


def chart_scaling(sc, path, theme, descriptions):
    """Lines: throughput against worker threads, one line per corpus, named at its end."""
    corpora, threads = sc["corpora"], sc["threads"]
    W, left, right, plot_h = 880, 46, 200, 230
    s = Svg(W, 0, theme)
    top = header(s, "SonicSV as a column reader, by number of threads",
                 ["File on disk to string columns in memory, GB/s, median of %d rounds. The row callback runs on the worker threads (parallel_unordered)." % sc["n"],
                  "The test machine has 4 performance and 4 efficiency cores."]) + 14
    vmax = max(v for c in corpora for v in sc["median"][c].values())
    ticks = nice_ticks(vmax * 1.05)
    ymax = max(ticks[-1], vmax * 1.05)
    plot_w = W - left - right
    X = lambda t: left + (t - threads[0]) / (threads[-1] - threads[0]) * plot_w
    Y = lambda v: top + plot_h - v / ymax * plot_h
    for t in ticks:
        s.line(left, Y(t), left + plot_w, Y(t), "grid")
        s.text(left - 8, Y(t) + 4, "%g" % t, 11, "ink2", "end")
    for t in threads:
        s.text(X(t), top + plot_h + 18, str(t), 11, "ink2", "middle")
    s.text(left + plot_w / 2, top + plot_h + 38, "worker threads", 11, "ink2", "middle")
    s.text(left - 8, top - 10, "GB/s", 11, "ink2", "end")
    s.line(X(4), top, X(4), top + plot_h, "ink2", 1.5, "6 4")
    s.text(X(4) + 6, top + plot_h - 8, "4 performance cores", 11, "ink2")
    s.line(left, top + plot_h, left + plot_w, top + plot_h, "axis")
    ends = []
    for k, c in enumerate(corpora):
        col = s.t["series"][k]
        pts = [(X(t), Y(sc["median"][c][t])) for t in threads]
        s.el.append('<polyline points="%s" fill="none" stroke="%s" stroke-width="2" stroke-linejoin="round" stroke-linecap="round"/>' % (" ".join("%.1f,%.1f" % p for p in pts), col))
        for x, y in pts:
            s.el.append('<circle cx="%.1f" cy="%.1f" r="5" fill="%s" stroke="%s" stroke-width="2"/>' % (x, y, col, s.t["surface"]))
        ends.append([pts[-1][1], c, sc["median"][c][threads[-1]], sc["median"][c][threads[-1]] / sc["median"][c][threads[0]]])
    # End labels, spread around their midpoint when two lines finish close together.
    ends.sort()
    for i in range(1, len(ends)):
        gap = ends[i][0] - ends[i - 1][0]
        if gap < 32:
            ends[i - 1][0] -= (32 - gap) / 2
            ends[i][0] += (32 - gap) / 2
    for y, c, v, gain in ends:
        s.text(left + plot_w + 14, y - 2, c, 12, "ink", weight=600)
        s.text(left + plot_w + 14, y + 12, "%s GB/s, %.1f\u00d7 one thread" % (fmt(v), gain), 11, "ink2")
    s.h = top + plot_h + 50
    s.save(path, "SonicSV throughput by number of threads")


def load_scaling(path, order):
    times, size = load(path, order)
    corpora = list(times)
    threads = sorted(int(k) for k in times[corpora[0]])
    median = {c: {t: float(np.median(size[c] / times[c][str(t)] / 1e9)) for t in threads} for c in corpora}
    return {"corpora": corpora, "threads": threads, "median": median, "n": len(times[corpora[0]][str(threads[0])])}


def scaling_table(sc):
    out = ["| Threads | " + " | ".join(sc["corpora"]) + " |", "| ---: |" + " ---: |" * len(sc["corpora"])]
    for t in sc["threads"]:
        out.append("| %d | %s |" % (t, " | ".join("%s (%.1f\u00d7)" % (fmt(sc["median"][c][t]), sc["median"][c][t] / sc["median"][c][sc["threads"][0]]) for c in sc["corpora"])))
    return "\n".join(out)


# ---------------------------------------------------------------- tables

def tables(a, descriptions, unit="GB/s"):
    order = sorted(a["parsers"], key=lambda p: -a["geo"][p][0])
    out = ["| Parser | " + " | ".join(a["corpora"]) + " | geo. mean |", "| --- |" + " ---: |" * (len(a["corpora"]) + 1)]
    for p in order:
        cells = [fmt(a["summary"][c, p][0]) for c in a["corpora"]] + [fmt(a["geo"][p][0])]
        if p.startswith(ME):
            cells = ["**%s**" % x for x in cells]
        out.append("| %s | %s |" % (p, " | ".join(cells)))
    out.append("")
    out += ["| SonicSV vs | " + " | ".join(a["corpora"]) + " | geo. mean (95% CI) |", "| --- |" + " ---: |" * (len(a["corpora"]) + 1)]
    for p in sorted(a["geo_speed"], key=lambda p: a["geo_speed"][p][0]):
        cells = []
        for c in a["corpora"]:
            x = [x for x in a["comps"] if x["parser"] == p and x["corpus"] == c][0]
            mark = "" if x["p_holm"] < 0.001 else (" \\*" if x["p_holm"] < 0.05 else " ns")
            cells.append("%s\u00d7%s" % (fmt(x["speedup"]), mark))
        g = a["geo_speed"][p]
        out.append("| %s | %s | %s\u00d7 (%s to %s) |" % (p, " | ".join(cells), fmt(g[0]), fmt(g[1]), fmt(g[2])))
    return "\n".join(out)


def write_csv(results, tier_stats):
    with open(os.path.join(results, "summary.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tier", "corpus", "parser", "rounds", "median_gb_per_s", "ci95_low", "ci95_high"])
        for tier, a in tier_stats.items():
            for (c, p), (v, lo, hi, n) in a["summary"].items():
                w.writerow([tier, c, p, n, "%.4f" % v, "%.4f" % lo, "%.4f" % hi])
            for p, (v, lo, hi) in a["geo"].items():
                w.writerow([tier, "geometric mean", p, a["n"], "%.4f" % v, "%.4f" % lo, "%.4f" % hi])
    with open(os.path.join(results, "comparisons.csv"), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["tier", "corpus", "reference", "parser", "rounds", "speedup", "ci95_low", "ci95_high", "wilcoxon_p", "p_holm", "share_of_rounds_reference_faster"])
        for tier, a in tier_stats.items():
            for x in a["comps"]:
                w.writerow([tier, x["corpus"], a["ref"], x["parser"], x["n"], "%.4f" % x["speedup"], "%.4f" % x["lo"], "%.4f" % x["hi"], "%.3g" % x["p"], "%.3g" % x["p_holm"], "%.3f" % x["wins"]])


def main():
    results, img = sys.argv[1], sys.argv[2]
    rng = np.random.default_rng(0)
    meta = json.load(open(os.path.join(results, "native.meta.json"))) if os.path.exists(os.path.join(results, "native.meta.json")) else {"corpora": []}
    desc = {c["name"]: c["description"] for c in meta["corpora"]}
    where = sys.argv[3] if len(sys.argv) > 3 else "Apple M3"
    tier_stats = {}

    times, size = load(os.path.join(results, "native.csv"), list(desc))
    a = tier_stats["native"] = analyse(times, size, rng)
    order = sorted(a["parsers"], key=lambda p: -a["geo"][p][0])
    for theme in THEMES:
        chart_overview(a, os.path.join(img, "bench-overview-%s.svg" % theme), theme, where)
        panels(a, os.path.join(img, "bench-corpora-%s.svg" % theme), theme, "Throughput by corpus, one thread, data in memory",
               ["GB/s, median of %d matched rounds with 95%% bootstrap CI. Each panel has its own scale; parsers are in the same order everywhere." % a["n"]],
               order, a["corpora"], {c: desc.get(c, "") for c in a["corpora"]}, 3, lambda p: p)
        chart_speedup(a, os.path.join(img, "bench-speedup-%s.svg" % theme), theme)
    print("## native\n\n" + tables(a, desc) + "\n")

    rpath = os.path.join(results, "readers.csv")
    if os.path.exists(rpath):
        times, size = load(rpath, list(desc))
        # The paired tests take SonicSV on all cores as the reference.
        for c in times:
            times[c] = {k: times[c][k] for k in sorted(times[c], key=lambda k: (k != "SonicSV (all cores)", k))}
        b = tier_stats["readers"] = analyse(times, size, rng)
        names = {"polars": "polars", "pyarrow": "pyarrow", "duckdb": "DuckDB", "pandas": "pandas", "python_csv": "csv (Python stdlib)"}
        order = sorted(b["parsers"], key=lambda p: -b["geo"][p][0])
        for theme in THEMES:
            panels(b, os.path.join(img, "bench-readers-%s.svg" % theme), theme, "File on disk to string columns in memory",
                   ["GB/s, median of %d matched rounds with 95%% bootstrap CI. Every reader builds one string column per CSV column, no type inference." % b["n"],
                    "polars, pyarrow, DuckDB and SonicSV (all cores) use every core; the others use one."],
                   order, b["corpora"], {c: desc.get(c, "") for c in b["corpora"]}, 3, lambda p: names.get(p, p))
        print("## readers\n\n" + tables(b, desc) + "\n")

    spath = os.path.join(results, "scaling.csv")
    if os.path.exists(spath):
        sc = load_scaling(spath, list(desc))
        for theme in THEMES:
            chart_scaling(sc, os.path.join(img, "bench-scaling-%s.svg" % theme), theme, desc)
        print("## scaling\n\n" + scaling_table(sc) + "\n")
    write_csv(results, tier_stats)


if __name__ == "__main__":
    main()
