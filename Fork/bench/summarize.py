#!/usr/bin/env python3
"""Prints the benchmark results as a Markdown table, to compare labels side by side.

    python Fork/bench/summarize.py                      # every label
    python Fork/bench/summarize.py baseline fence       # only these labels, in this order

When a label has several runs of a scene, the median of each number is shown, and the count of runs next to it.
Runs during which the page was hidden are left out.

"shown fps" and "shown 99% ms" are the frames that the browser's GPU process handed to Windows to show in the window
while the scene was measured, and the time between two of them. Windows' window manager puts on screen at most one of
them per pass it makes (see window-manager.py). The other numbers are the page's own, of its animation frames, which
a page can be given faster than they are shown. Results from before 2 December 2026, and Chrome's, have only the
page's numbers.

"on screen fps" and "on screen 99% ms" are how often the monitor's picture changed meanwhile, and the time between
two changes, for runs made with run-suite.ps1 -OnScreen (see on-screen.py). That is counted past the browser, so it
is the one number that means the same for every browser and for every way of handing frames to Windows. Where
Windows told of several pictures at once, only one of them is known to be the scene's: "on screen fps, at least" is
the count without the others, and the true count lies between the two.
"""

import json
import statistics
import sys

from collections import defaultdict
from pathlib import Path

RESULTS = Path(__file__).resolve().parent / "results"
SCENES = ["pacing", "drawcalls", "batched", "instanced", "fillrate", "postfx", "uploads"]
SHOWN_COLUMNS = [
    ("shownFps", "shown fps"),
    ("shownP99Ms", "shown 99% ms"),
]
SCREEN_COLUMNS = [
    ("screenFpsAtLeast", "on screen fps, at least"),
    ("screenFps", "on screen fps"),
    ("screenP99Ms", "on screen 99% ms"),
]
COLUMNS = [
    ("avgFps", "avg fps"),
    ("low1Fps", "1% low fps"),
    ("medianMs", "median ms"),
    ("p99Ms", "99% ms"),
    ("scriptMedianMs", "script ms"),
]


def load(label: str) -> dict[str, list[dict]]:
    by_scene = defaultdict(list)
    path = RESULTS / f"{label}.jsonl"
    with open(path, encoding="utf-8") as file:
        for line in file:
            line = line.strip()
            if not line:
                continue
            result = json.loads(line)
            if result.get("hiddenDuringRun"):
                continue
            try:
                measured_seconds = result["frames"] / result["avgFps"]
                result["screenFpsAtLeast"] = result["screenFps"] - result["screenUntimed"] / measured_seconds
            except (KeyError, TypeError, ZeroDivisionError):
                pass
            by_scene[result.get("scene", "?")].append(result)
    return by_scene


def main() -> int:
    if not RESULTS.is_dir():
        print(f"No results folder at {RESULTS}", file=sys.stderr)
        return 1

    labels = sys.argv[1:] or sorted(path.stem for path in RESULTS.glob("*.jsonl"))
    missing = [label for label in labels if not (RESULTS / f"{label}.jsonl").is_file()]
    if missing:
        print(f"No results for: {', '.join(missing)}", file=sys.stderr)
        return 1
    if not labels:
        print("No results yet.", file=sys.stderr)
        return 1

    data = {label: load(label) for label in labels}
    scenes = [scene for scene in SCENES if any(scene in data[label] for label in labels)]
    scenes += sorted({scene for label in labels for scene in data[label]} - set(SCENES))

    def any_run_has(key):
        return any(key in run for label in labels for runs in data[label].values() for run in runs)

    columns = COLUMNS
    if any_run_has("shownFps"):
        columns = SHOWN_COLUMNS + columns
    if any_run_has("screenFps"):
        columns = SCREEN_COLUMNS + columns
    header = ["scene", "label", "runs"] + [title for _, title in columns] + ["canvas", "idle tick Hz"]
    print("| " + " | ".join(header) + " |")
    print("|" + "|".join(["---", "---"] + ["---:"] * (len(header) - 2)) + "|")

    for scene in scenes:
        for label in labels:
            runs = data[label].get(scene, [])
            if not runs:
                continue
            row = [scene, label, str(len(runs))]
            for key, _ in columns:
                values = [run[key] for run in runs if isinstance(run.get(key), (int, float))]
                row.append(f"{statistics.median(values):.2f}" if values else "-")
            last = runs[-1]
            row.append(f"{last.get('width')}x{last.get('height')}")
            ticks = [run["tickHz"] for run in runs if isinstance(run.get("tickHz"), (int, float))]
            row.append(f"{statistics.median(ticks):.1f}" if ticks else "-")
            print("| " + " | ".join(row) + " |")
    return 0


if __name__ == "__main__":
    sys.exit(main())
