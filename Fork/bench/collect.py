#!/usr/bin/env python3
"""Serves the benchmark pages and stores the results they post.

    python Fork/bench/collect.py            # then open http://127.0.0.1:8377/ in the browser under test

The server only listens on this computer (127.0.0.1). Each result is appended as one line of JSON to
results/<label>.jsonl next to this file. It uses nothing outside Python's standard library.

A scene reports the rate of the page's animation frames. Where the browser was started with
--stats-log-dir=results/logs/stats/<label> (run-suite.ps1 does that), the result also gets the frames that the
browser's GPU process handed to Windows to show while the scene was measured: see frames_shown(). Where on-screen.py
logged the monitor meanwhile (run-suite.ps1 -OnScreen), it also gets how often the monitor's picture changed: see
changes_on_screen().
"""

import argparse
import json
import re
import statistics
import sys
import time

from datetime import datetime
from datetime import timezone
from http.server import SimpleHTTPRequestHandler
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs
from urllib.parse import urlparse

ROOT = Path(__file__).resolve().parent
RESULTS = ROOT / "results"
STATS = RESULTS / "logs" / "stats"
MAX_RESULT_BYTES = 256 * 1024


def safe_label(label: object) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9._-]+", "-", str(label)).strip(".-")
    return cleaned[:80] or "unlabelled"


def load_results(label: str | None = None) -> list[dict]:
    results = []
    if not RESULTS.is_dir():
        return results
    for path in sorted(RESULTS.glob("*.jsonl")):
        if label and path.stem != label:
            continue
        with open(path, encoding="utf-8") as file:
            for line in file:
                line = line.strip()
                if not line:
                    continue
                try:
                    results.append(json.loads(line))
                except json.JSONDecodeError:
                    print(f"Skipping a damaged line in {path.name}", file=sys.stderr)
    return results


def frames_shown(label: str, result: dict, received_ns: int) -> dict:
    """What the GPU process of the browser showed in the window while the scene of this result was measured.

    The browser's stats log has a line for every frame of a page that its GPU process hands to the window, with the
    time on the clock that time.perf_counter_ns() reads on Windows. The scene was measured for the time its frames
    add up to, until just before its result arrived here. Empty without such a log.
    """
    try:
        log = max((STATS / label).glob("ladybird-gpu.*.jsonl"), key=lambda path: path.stat().st_mtime)
        measured_ns = int(1e9 * float(result["frames"]) / float(result["avgFps"]))
    except (ValueError, KeyError, TypeError, ZeroDivisionError, OSError):
        return {}

    times = []
    try:
        with open(log, encoding="utf-8", errors="replace") as file:
            for line in file:
                if '"frame"' not in line:
                    continue
                try:
                    record = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if record.get("type") == "event" and record.get("name") == "frame":
                    times.append(int(record.get("time_ns", 0)))
    except OSError:
        return {}
    # NB: A log of another start of the browser, or of another clock, has nothing in the time the scene took.
    times = sorted(shown_at for shown_at in times if received_ns - measured_ns <= shown_at <= received_ns)
    if len(times) < 2:
        return {}

    gaps = sorted((after - before) / 1e6 for before, after in zip(times, times[1:]))
    return {
        "shownFrames": len(times),
        "shownFps": round(len(times) / (measured_ns / 1e9), 2),
        "shownMedianMs": round(statistics.median(gaps), 2),
        "shownP99Ms": round(gaps[min(len(gaps) - 1, int(len(gaps) * 0.99))], 2),
        "shownLongestMs": round(gaps[-1], 2),
    }


def changes_on_screen(label: str, result: dict, received_ns: int) -> dict:
    """How often the monitor's picture changed while the scene of this result was measured.

    run-suite.ps1 -OnScreen has on-screen.py log every change of the picture on the monitor that the browser's window
    fills, as Windows' window manager sends it there. That is past everything the browser does, so it counts the same
    for every browser and for every way a browser has of handing over its frames. Changes of less than a tenth of the
    monitor are left out: those are the taskbar's clock and the like, not the scene. Empty without such a log.
    """
    try:
        measured_ns = int(1e9 * float(result["frames"]) / float(result["avgFps"]))
        times = []
        pictures = 0
        smallest_change = 0
        with open(STATS / label / "screen.log", encoding="utf-8", errors="replace") as file:
            for line in file:
                fields = line.split()
                if line.startswith("#"):
                    smallest_change = int(fields[-2]) * int(fields[-1]) // 10
                    continue
                if len(fields) < 3:
                    continue
                changed_at, pictures_since, changed_pixels = (int(field) for field in fields[:3])
                if changed_pixels < smallest_change or not received_ns - measured_ns <= changed_at <= received_ns:
                    continue
                times.append(changed_at)
                pictures += pictures_since
    except (ValueError, KeyError, TypeError, ZeroDivisionError, OSError):
        return {}
    if len(times) < 2:
        return {}

    gaps = sorted((after - before) / 1e6 for before, after in zip(times, times[1:]))
    return {
        "screenFps": round(pictures / (measured_ns / 1e9), 2),
        "screenMedianMs": round(statistics.median(gaps), 2),
        "screenP99Ms": round(gaps[min(len(gaps) - 1, int(len(gaps) * 0.99))], 2),
        "screenLongestMs": round(gaps[-1], 2),
        # Pictures that came too close together for on-screen.py to time each.
        "screenUntimed": pictures - len(times),
    }


class Handler(SimpleHTTPRequestHandler):
    # Windows' registry can map .js to text/plain, and browsers refuse to run module scripts served that way.
    extensions_map = {
        **SimpleHTTPRequestHandler.extensions_map,
        ".js": "text/javascript",
        ".mjs": "text/javascript",
        ".css": "text/css",
        ".html": "text/html; charset=utf-8",
    }

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(ROOT), **kwargs)

    def end_headers(self):
        # Always serve the files as they are now: a stale script would silently measure the wrong thing.
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def send_json(self, status: int, payload: object):
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        url = urlparse(self.path)
        if url.path == "/results.json":
            label = parse_qs(url.query).get("label", [None])[0]
            self.send_json(200, load_results(safe_label(label) if label else None))
            return
        super().do_GET()

    def do_POST(self):
        received_ns = time.perf_counter_ns()
        if urlparse(self.path).path != "/result":
            self.send_error(404)
            return

        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            length = -1
        if length <= 0 or length > MAX_RESULT_BYTES:
            self.send_error(413 if length > MAX_RESULT_BYTES else 400)
            return

        try:
            result = json.loads(self.rfile.read(length))
        except (json.JSONDecodeError, UnicodeDecodeError):
            self.send_error(400, "The body is not JSON")
            return
        if not isinstance(result, dict):
            self.send_error(400, "The body is not a JSON object")
            return

        label = safe_label(result.get("label", "unlabelled"))
        result["label"] = label
        result["received"] = datetime.now(timezone.utc).isoformat(timespec="seconds")
        result.update(frames_shown(label, result, received_ns))
        result.update(changes_on_screen(label, result, received_ns))

        RESULTS.mkdir(exist_ok=True)
        with open(RESULTS / f"{label}.jsonl", "a", encoding="utf-8") as file:
            file.write(json.dumps(result, sort_keys=True) + "\n")

        print(
            f"[{label}] {result.get('scene')}: {result.get('avgFps')} fps average, "
            f"{result.get('low1Fps')} fps slowest 1%, median {result.get('medianMs')} ms"
            + (f"; {result['shownFps']} frames a second shown" if "shownFps" in result else "")
            + (f"; {result['screenFps']} on screen" if "screenFps" in result else "")
            + ("  (INVALID: page was hidden)" if result.get("hiddenDuringRun") else ""),
            flush=True,
        )
        self.send_json(200, {"saved": f"results/{label}.jsonl"})

    def log_message(self, format, *args):
        # Only the result lines above are worth reading; skip the per-request log.
        pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", type=int, default=8377)
    arguments = parser.parse_args()

    server = ThreadingHTTPServer(("127.0.0.1", arguments.port), Handler)
    print(f"Benchmark pages: http://127.0.0.1:{arguments.port}/   (Ctrl+C to stop)", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
