"""Shows the stalls in runs that recorded the time of every frame (the scenes' series=1 parameter).

    python Fork\\bench\\stalls.py <label> [<label> ...] [--over 60]

For each run of each label: the average frame rate, the frame times that half, 99% and all frames stayed under, and
every frame that took longer than --over milliseconds (default 60), with how many frames and how many seconds lay
between it and the stall before it. Stalls that come at even distances have one cause that repeats.
"""

import argparse
import json
import pathlib
import sys

RESULTS = pathlib.Path(__file__).resolve().parent / "results"


def percentile(sorted_values, fraction):
    if not sorted_values:
        return 0.0
    index = min(len(sorted_values) - 1, max(0, -(-int(fraction * len(sorted_values) * 1000) // 1000) - 1))
    return sorted_values[index]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("labels", nargs="+")
    parser.add_argument("--over", type=float, default=60.0, help="what counts as a stall, in milliseconds")
    arguments = parser.parse_args()

    for label in arguments.labels:
        path = RESULTS / f"{label}.jsonl"
        if not path.exists():
            print(f"{label}: no results", file=sys.stderr)
            continue
        runs = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]
        print(f"{label}")
        for number, run in enumerate(runs, start=1):
            frames = run.get("frameMs")
            if not frames:
                print(f"  run {number} ({run.get('scene')}): the time of every frame was not recorded")
                continue
            ordered = sorted(frames)
            stalls = []
            elapsed = 0.0
            last_index = 0
            last_end = 0.0
            for index, frame in enumerate(frames):
                elapsed += frame
                if frame > arguments.over:
                    stalls.append((frame, index - last_index, (elapsed - frame - last_end) / 1000))
                    last_index = index
                    last_end = elapsed
            print(
                f"  run {number} ({run.get('scene')}): {run.get('avgFps')} fps, {len(frames)} frames, "
                f"half under {percentile(ordered, 0.5):.0f} ms, 99% under {percentile(ordered, 0.99):.0f} ms, "
                f"longest {ordered[-1]:.0f} ms, {len(stalls)} over {arguments.over:.0f} ms"
            )
            for frame, frames_since, seconds_since in stalls:
                print(f"      {frame:7.1f} ms   {frames_since:5d} frames and {seconds_since:5.2f} s after the one before")


if __name__ == "__main__":
    main()
