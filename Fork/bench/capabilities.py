#!/usr/bin/env python3
"""Compares what the WebGL of two browsers, or of two builds, offers a page.

    python Fork/bench/capabilities.py capabilities-ladybird capabilities-chrome

Both labels must hold a result of scenes/capabilities.html, for example from

    .\\Fork\\bench\\run-suite.ps1 -Label capabilities-ladybird -Scenes capabilities -Runs 1 -Seconds 2 -Warmup 1

Printed for WebGL 1 and WebGL 2: the extensions that only one of the two has, the kinds of texture that only one
can draw into, and the limits that differ.
"""

import json
import sys

from pathlib import Path

RESULTS = Path(__file__).resolve().parent / "results"


def load(label: str) -> dict:
    path = RESULTS / f"{label}.jsonl"
    found = None
    with open(path, encoding="utf-8") as file:
        for line in file:
            line = line.strip()
            if not line:
                continue
            result = json.loads(line)
            if result.get("scene") == "capabilities":
                found = result
    if found is None:
        raise SystemExit(f"{path} holds no result of the capabilities scene.")
    return found["details"]


def compare(kind: str, first: dict | None, second: dict | None, names: tuple[str, str]) -> None:
    print(f"## {kind}")
    print()
    if first is None or second is None:
        for name, details in zip(names, (first, second)):
            print(f"- {name}: {'available' if details else 'NOT AVAILABLE'}")
        print()
        return

    for name, details in zip(names, (first, second)):
        print(f"- {name}: {details['version']}, {len(details['extensions'])} extensions, {details['renderer']}")
    print()

    extensions = (set(first["extensions"]), set(second["extensions"]))
    for index in (0, 1):
        only = sorted(extensions[index] - extensions[1 - index])
        print(f"Extensions that only {names[index]} has ({len(only)}):")
        print()
        for extension in only:
            print(f"- `{extension}`")
        if not only:
            print("- none")
        print()

    differences = []
    for group in ("drawInto", "limits"):
        for key in sorted(set(first[group]) | set(second[group])):
            values = (first[group].get(key), second[group].get(key))
            if values[0] != values[1]:
                differences.append((f"{'can draw into ' if group == 'drawInto' else ''}{key}", values))
    if first.get("antialias") != second.get("antialias"):
        differences.append(("antialiasing by default", (first.get("antialias"), second.get("antialias"))))

    if differences:
        print(f"| | {names[0]} | {names[1]} |")
        print("|---|---:|---:|")
        for key, values in differences:
            print(f"| {key} | {values[0]} | {values[1]} |")
    else:
        print("Limits and the textures that can be drawn into are the same.")
    print()


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 1
    names = (sys.argv[1], sys.argv[2])
    first, second = (load(name) for name in names)
    compare("WebGL 1", first.get("webgl"), second.get("webgl"), names)
    compare("WebGL 2", first.get("webgl2"), second.get("webgl2"), names)
    return 0


if __name__ == "__main__":
    sys.exit(main())
