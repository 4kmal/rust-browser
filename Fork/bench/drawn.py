"""Shows how many WebGL frames a second the GPU process drew, and how far ahead of it the page was.

    python Fork\\bench\\drawn.py <label> [<label> ...]

The frame rate that a scene reports is that of the page's animation frames. A page that hands frames to the GPU
process faster than the GPU process draws them reports a rate that the screen never shows. This reads what the
browser printed during runs that were made with LADYBIRD_WEBGL_SYNC_LOG=1 and LADYBIRD_WEBGL_PACING_LOG=1 and kept
with run-suite.ps1 -KeepLog (results\\logs\\<label>-run<N>.log, or copies of those named <label>-round<N>.log):

  drawn fps     WebGL frames that the GPU process finished a second: the median of the runs. The first two
                reports of a run are left out, as they cover the page loading and the scene warming up
  lowest 2 s    the lowest rate that any one report of about two seconds showed
  ahead         the most frames that the page had handed over and that were not drawn yet
  waits         how often the page stood still until the GPU process had drawn everything, for want of room for
                more commands, and the longest of those waits
"""

import argparse
import pathlib
import re
import statistics
import sys

LOGS = pathlib.Path(__file__).resolve().parent / "results" / "logs"

SYNC = re.compile(r"^(\d+\.\d+) \S+: Compositor: WebGL sync \((\w+)\): (\d+) frames")
PACING = re.compile(
    r"WebGL pacing of canvas .*?: \d+ frames, at most (\d+) of them presented and not executed; "
    r"waited (\d+) times for room, [\d.]+ ms in all and ([\d.]+) ms at most"
)


def read(path):
    reports = []
    most_ahead = 0
    waits = 0
    longest_wait = 0.0
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if match := SYNC.match(line):
            reports.append((float(match[1]), int(match[3])))
        elif match := PACING.search(line):
            most_ahead = max(most_ahead, int(match[1]))
            waits += int(match[2])
            longest_wait = max(longest_wait, float(match[3]))
    # A report covers the time since the report before it.
    rates = [frames / (time - before) for (before, _), (time, frames) in zip(reports[1:], reports[2:]) if time > before]
    return rates, most_ahead, waits, longest_wait


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("labels", nargs="+")
    arguments = parser.parse_args()

    print("| label | runs | drawn fps | lowest 2 s | ahead | waits | longest wait ms |")
    print("|---|---:|---:|---:|---:|---:|---:|")
    for label in arguments.labels:
        paths = sorted(LOGS.glob(f"{label}-round*.log")) or sorted(LOGS.glob(f"{label}-run*.log"))
        runs = [read(path) for path in paths]
        runs = [run for run in runs if run[0]]
        if not runs:
            print(f"{label}: no kept log with the GPU process's reports", file=sys.stderr)
            continue
        drawn = statistics.median(statistics.fmean(rates) for rates, *_ in runs)
        lowest = min(min(rates) for rates, *_ in runs)
        print(
            f"| {label} | {len(runs)} | {drawn:.1f} | {lowest:.1f} | {max(run[1] for run in runs)} | "
            f"{sum(run[2] for run in runs)} | {max(run[3] for run in runs):.1f} |"
        )


if __name__ == "__main__":
    main()
