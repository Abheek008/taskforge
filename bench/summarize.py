#!/usr/bin/env python3
"""Prints the median, lowest and highest of every measurement in a results file.

Usage: bench/summarize.py results.csv [text that the line must contain ...]
"""
import csv
import statistics
import sys

values = {}
with open(sys.argv[1], newline="") as file:
    for row in csv.DictReader(file):
        key = (row["experiment"], row["settings"], row["metric"])
        values.setdefault(key, []).append(float(row["value"]))

print(f"{'measurement':<100} {'median':>10} {'lowest':>10} {'highest':>10}  n")
for key, numbers in values.items():
    name = " ".join(key)
    if all(text in name for text in sys.argv[2:]):
        median = statistics.median(numbers)
        print(f"{name:<100} {median:>10.2f} {min(numbers):>10.2f} {max(numbers):>10.2f}  {len(numbers)}")
