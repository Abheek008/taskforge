#!/usr/bin/env python3
"""Draws the charts in BENCHMARKS.md from the files in bench/results.

Needs matplotlib:  python3 -m venv /tmp/plot && /tmp/plot/bin/pip install matplotlib
Usage:             /tmp/plot/bin/python bench/plot.py
"""
import collections
import csv
import pathlib
import re
import statistics

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent
BLUE, ORANGE = "#257de0", "#f47230"
INK, MUTED, GRID = "#191919", "#666666", "#e7e7e7"
plt.rcParams.update({
    "font.family": "sans-serif", "font.size": 11, "text.color": INK, "axes.edgecolor": "#c2c2c2",
    "xtick.color": MUTED, "ytick.color": MUTED, "axes.labelcolor": MUTED, "svg.fonttype": "none",
    "svg.hashsalt": "taskforge",  # the same data gives the same file
})


def rows(name):
    with open(ROOT / "bench/results" / name, newline="") as file:
        yield from csv.DictReader(file)


def new_chart(title, x_label, y_label):
    figure, axes = plt.subplots(figsize=(7.2, 3.9))
    axes.set_title(title, loc="left", fontsize=12.5, pad=14)
    axes.set_xlabel(x_label)
    axes.set_ylabel(y_label)
    axes.grid(axis="y", color=GRID, linewidth=0.8)
    axes.set_axisbelow(True)
    axes.spines[["top", "right", "left"]].set_visible(False)
    axes.tick_params(length=0)
    return figure, axes


def line(axes, points, color, name, label_offset=(8, -4)):
    xs = sorted(points)
    medians = [statistics.median(points[x]) for x in xs]
    axes.fill_between(xs, [min(points[x]) for x in xs], [max(points[x]) for x in xs],
                      color=color, alpha=0.15, linewidth=0)
    axes.plot(xs, medians, color=color, linewidth=2, marker="o", markersize=6)
    axes.annotate(name, (xs[-1], medians[-1]), xytext=label_offset, textcoords="offset points", color=INK)


def save(figure, name):
    figure.savefig(ROOT / "docs/images" / name, bbox_inches="tight", facecolor="white", metadata={"Date": None})
    plt.close(figure)


def throughput():
    series = collections.defaultdict(lambda: collections.defaultdict(list))
    for row in rows("compare-statements.csv"):
        build, workers = re.search(r"build=(\w+) workers=(\d+)", row["settings"]).groups()
        if row["metric"] == "jobs_per_s" and build in ("before", "after"):
            series[build][int(workers)].append(float(row["value"]))
    figure, axes = new_chart("Fewer round trips: 69 to 76% more jobs per second", "Worker threads", "Jobs per second")
    line(axes, series["after"], BLUE, "Single statements")
    line(axes, series["before"], ORANGE, "BEGIN and COMMIT")
    axes.set_ylim(0)
    axes.set_xlim(0, 20)
    axes.set_xticks([1, 4, 16])
    save(figure, "throughput.svg")


def start_delay():
    values = collections.defaultdict(list)
    for row in rows("latency.csv"):
        found = re.search(r"rate=(\d+) workers=4 notify=(\d)", row["settings"])
        if found and row["metric"] in ("start_p50_ms", "start_p99_ms"):
            values[(found[2], int(found[1]), row["metric"][6:9])].append(float(row["value"]))
    figure, axes = new_chart("NOTIFY starts jobs in milliseconds; polling takes tenths of a second",
                             "", "Wait before starting, ms (log scale)")
    axes.set_yscale("log")
    names = []
    for group, (rate, share) in enumerate([(50, "p50"), (50, "p99"), (500, "p50"), (500, "p99")]):
        names.append(f"{rate} jobs/s\n{'typical' if share == 'p50' else '99th percentile'}")
        for side, (notify, color) in enumerate([("1", BLUE), ("0", ORANGE)]):
            median = statistics.median(values[(notify, rate, share)])
            axes.bar(group + (side - 0.5) * 0.36, median, width=0.33, color=color,
                     label={"1": "NOTIFY and polling", "0": "Polling every 500 ms"}[notify] if group == 0 else None)
            axes.annotate(f"{median:.1f}" if median < 10 else f"{median:.0f}",
                          (group + (side - 0.5) * 0.36, median), xytext=(0, 4), textcoords="offset points",
                          ha="center", fontsize=10)
    axes.set_xticks(range(4), names)
    axes.set_ylim(1, 1500)
    axes.set_yticks([1, 10, 100, 1000], ["1", "10", "100", "1000"])
    axes.minorticks_off()
    axes.legend(frameon=False, loc="upper left", ncols=2)
    save(figure, "start-delay.svg")


def forgotten_transaction():
    series = collections.defaultdict(lambda: collections.defaultdict(list))
    for row in rows("churn.csv"):
        done = re.match(r"after_(\d+)_claim_p50_ms", row["metric"])
        if done and "jobs=60000" in row["settings"]:
            series[row["settings"][-1]][int(done[1]) / 1000].append(float(row["value"]))
    figure, axes = new_chart("One forgotten open transaction makes every claim slower",
                             "Jobs processed since it began, thousands", "Typical claim, ms")
    line(axes, series["1"], ORANGE, "Open transaction")
    line(axes, series["0"], BLUE, "Normal")
    axes.set_ylim(0)
    axes.set_xlim(5, 74)
    save(figure, "open-transaction.svg")


throughput()
start_delay()
forgotten_transaction()
