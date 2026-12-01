"""How often Windows' window manager (dwm.exe) composes the desktop right now.

Every window of every program reaches the screen through the window manager, so no browser can show more frames a
second than the window manager makes passes. When it is slow, every frame rate measured on this PC is capped by it,
and a browser that hands over a frame has to wait for it (see "Change 5" in results/README.md).

DwmFlush() returns after the window manager's next pass, so the time between two returns is how long a pass took to
come round. Nothing is changed and nothing is traced.

    python Fork/bench/window-manager.py            two seconds, one line of text
    python Fork/bench/window-manager.py 5          five seconds
    python Fork/bench/window-manager.py 2 --json   for run-suite.ps1, which records it with each run
"""
import ctypes
import json
import struct
import sys
import time

dwmapi = ctypes.WinDLL("dwmapi")


def refresh_rate_aimed_for():
    # DWM_TIMING_INFO is 292 bytes, packed; rateRefresh is a numerator and a denominator at offset 4.
    buffer = ctypes.create_string_buffer(292)
    struct.pack_into("<I", buffer, 0, 292)
    if dwmapi.DwmGetCompositionTimingInfo(None, buffer) != 0:
        return None
    numerator, denominator = struct.unpack_from("<II", buffer, 4)
    return numerator / denominator if denominator else None


def measure(seconds):
    gaps = []
    start = time.perf_counter()
    last = start
    while last - start < seconds:
        if dwmapi.DwmFlush() != 0:
            return None
        now = time.perf_counter()
        gaps.append((now - last) * 1000)
        last = now
    gaps.sort()
    return {
        "passesPerSecond": round(len(gaps) / (last - start), 1),
        "medianMs": round(gaps[len(gaps) // 2], 2),
        "p99Ms": round(gaps[min(int(len(gaps) * 0.99), len(gaps) - 1)], 2),
        "longestMs": round(gaps[-1], 2),
        "aimedForHz": refresh_rate_aimed_for(),
    }


def main():
    arguments = [argument for argument in sys.argv[1:] if not argument.startswith("--")]
    seconds = float(arguments[0]) if arguments else 2.0
    result = measure(seconds)
    if "--json" in sys.argv:
        print(json.dumps(result))
        return
    if result is None:
        print("The window manager did not answer (DwmFlush failed).")
        return
    aimed = f" (it aims for {result['aimedForHz']:.0f})" if result["aimedForHz"] else ""
    print(f"The window manager makes {result['passesPerSecond']} passes a second{aimed}: "
          f"{result['medianMs']} ms between passes at the median, {result['p99Ms']} ms at 99%, "
          f"{result['longestMs']} ms at the longest.")


main()
