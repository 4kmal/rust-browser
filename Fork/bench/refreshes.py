"""Tells, refresh by refresh, what a monitor showed of a window that changes its picture at a steady rate.

    python refreshes.py record DISPLAY1 50 <prefix>
    python refreshes.py count [--windows 10] [--pixels 500000] <prefix> [<prefix> ...]

`record` logs for that many seconds, into <prefix>-blanks.txt, -changes.txt and -frames.txt: the vertical blanks of
the monitor, the changes of its picture (when, and how many pixels; the picture itself is never read), and what
Windows' window manager tells of each frame it made (DCompositionGetStatistics, Windows 11): when the frame began,
and for each monitor whether it was presented to it and at which refresh it was shown.

`count` reads such logs. A change of at least `--pixels` pixels is a new picture of the window under test. It belongs
to the frame of the window manager that was under way when it came, and is shown by the first refresh that was handed
that frame or a later one. A window that changes its picture as often as the monitor refreshes has one change in
every refresh; the count is of the refreshes that had none or two. Those are told apart by whose they are: the window
manager's, where it handed the monitor no frame for a refresh within two of that one (or one that began more than a
refresh and a half before), and the window's own otherwise. `changes fall at` is where in the time between two blanks
the changes came, as a part of it. `--windows N` adds the same for every N seconds of the log.

Times are in nanoseconds of the performance counter. Uses on-screen.py for the monitor.
"""
import bisect
import cmath
import collections
import ctypes
import importlib.util
import math
import os
import sys
import threading
import time


def record(name, seconds, prefix):
    spec = importlib.util.spec_from_file_location('on_screen', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'on-screen.py'))
    on_screen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(on_screen)
    monitor = on_screen.Monitor(name)
    frequency = on_screen.ticks_per_second()

    class LUID(ctypes.Structure):
        _fields_ = [('LowPart', ctypes.c_ulong), ('HighPart', ctypes.c_long)]

    class TargetId(ctypes.Structure):
        _fields_ = [('displayAdapterLuid', LUID), ('renderAdapterLuid', LUID), ('vidPnSourceId', ctypes.c_uint),
                    ('vidPnTargetId', ctypes.c_uint), ('uniqueId', ctypes.c_uint)]

    class FrameStats(ctypes.Structure):
        _fields_ = [('startTime', ctypes.c_uint64), ('targetTime', ctypes.c_uint64), ('framePeriod', ctypes.c_uint64)]

    class Stats(ctypes.Structure):
        _fields_ = [('presentCount', ctypes.c_uint), ('refreshCount', ctypes.c_uint), ('virtualRefreshCount', ctypes.c_uint),
                    ('time', ctypes.c_uint64)]

    class TargetStats(ctypes.Structure):
        _fields_ = [('outstandingPresents', ctypes.c_uint), ('presentTime', ctypes.c_uint64), ('vblankDuration', ctypes.c_uint64),
                    ('presentedStats', Stats), ('completedStats', Stats)]

    dcomp = ctypes.WinDLL('dcomp')
    dcomp.DCompositionGetFrameId.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint64)]
    dcomp.DCompositionGetFrameId.restype = ctypes.c_long
    dcomp.DCompositionGetStatistics.argtypes = [ctypes.c_uint64, ctypes.POINTER(FrameStats), ctypes.c_uint, ctypes.POINTER(TargetId), ctypes.POINTER(ctypes.c_uint)]
    dcomp.DCompositionGetStatistics.restype = ctypes.c_long
    dcomp.DCompositionGetTargetStatistics.argtypes = [ctypes.c_uint64, ctypes.POINTER(TargetId), ctypes.POINTER(TargetStats)]
    dcomp.DCompositionGetTargetStatistics.restype = ctypes.c_long

    def ns(ticks):
        return ticks * 1_000_000_000 // frequency

    blanks = []
    changes = []
    frames = []
    stop = threading.Event()

    def wait_for_blanks():
        wait = on_screen.method(monitor.output, 10)
        while not stop.is_set():
            if on_screen.failed(wait()):
                time.sleep(0.001)
                continue
            blanks.append(time.perf_counter_ns())

    def read_changes():
        monitor.next_change(0)
        while not stop.is_set():
            change = monitor.next_change()
            if change:
                changes.append((ns(change[0]), change[1], change[2]))

    def read_frames():
        completed = 2
        last = ctypes.c_uint64(0)
        dcomp.DCompositionGetFrameId(completed, ctypes.byref(last))
        done = last.value
        targets = (TargetId * 16)()
        count = ctypes.c_uint(0)
        while not stop.is_set():
            time.sleep(0.02)
            newest = ctypes.c_uint64(0)
            if dcomp.DCompositionGetFrameId(completed, ctypes.byref(newest)) < 0:
                continue
            for frame in range(done + 1, newest.value + 1):
                stats = FrameStats()
                if dcomp.DCompositionGetStatistics(frame, ctypes.byref(stats), 16, targets, ctypes.byref(count)) < 0:
                    continue
                for i in range(min(count.value, 16)):
                    target = TargetStats()
                    if dcomp.DCompositionGetTargetStatistics(frame, ctypes.byref(targets[i]), ctypes.byref(target)) < 0:
                        continue
                    frames.append((frame, ns(stats.startTime), ns(stats.targetTime), ns(stats.framePeriod),
                                   targets[i].vidPnSourceId, targets[i].displayAdapterLuid.LowPart, target.outstandingPresents, ns(target.presentTime),
                                   target.presentedStats.presentCount, target.presentedStats.refreshCount, ns(target.presentedStats.time),
                                   target.completedStats.presentCount, target.completedStats.refreshCount, ns(target.completedStats.time)))
            done = newest.value

    threads = [threading.Thread(target=wait_for_blanks), threading.Thread(target=read_changes), threading.Thread(target=read_frames)]
    for thread in threads:
        thread.start()
    time.sleep(seconds)
    stop.set()
    for thread in threads:
        thread.join()

    with open(prefix + '-blanks.txt', 'w') as f:
        f.write('\n'.join(str(b) for b in blanks))
    with open(prefix + '-changes.txt', 'w') as f:
        f.write('\n'.join('%d %d %d' % c for c in changes))
    with open(prefix + '-frames.txt', 'w') as f:
        f.write('\n'.join(' '.join(str(v) for v in row) for row in frames))
    print('%s: %d blanks, %d changes, %d rows of frames' % (monitor.name, len(blanks), len(changes), len(frames)))


# Columns of a row of <prefix>-frames.txt.
BEGAN, SOURCE, ADAPTER, SHOWN_AT_REFRESH, SHOWN_AT = 1, 4, 5, 12, 13


def frames_of_the_monitor(rows, blanks, interval):
    """The rows of the monitor whose blanks were logged: of the monitors that refresh as often, the one whose frames
    were shown nearest to those blanks."""
    by_monitor = collections.defaultdict(list)
    for row in rows:
        by_monitor[(row[ADAPTER], row[SOURCE])].append(row)
    best = None
    for key, its_rows in by_monitor.items():
        shown = sorted(set((row[SHOWN_AT_REFRESH], row[SHOWN_AT]) for row in its_rows if row[SHOWN_AT_REFRESH]))
        if len(shown) < 2 or shown[-1][0] == shown[0][0]:
            continue
        its_interval = (shown[-1][1] - shown[0][1]) / (shown[-1][0] - shown[0][0])
        if abs(its_interval - interval) > interval / 100:
            continue
        distances = []
        for _, at in shown[::max(1, len(shown) // 200)]:
            i = bisect.bisect_left(blanks, at)
            distances.append(min(abs(at - blanks[j]) for j in (i - 1, i) if 0 <= j < len(blanks)))
        distance = sorted(distances)[len(distances) // 2]
        if best is None or distance < best[0]:
            best = (distance, key)
    if best is None:
        raise SystemExit('The window manager told of no monitor that refreshes every %.3f ms.' % (interval / 1e6))
    return sorted(by_monitor[best[1]], key=lambda row: row[BEGAN])


def count(prefix, window, pixels):
    blanks = [int(line) for line in open(prefix + '-blanks.txt').read().split()]
    changes = [tuple(int(x) for x in line.split()) for line in open(prefix + '-changes.txt').read().splitlines() if line.strip()]
    rows = [tuple(int(x) for x in line.split()) for line in open(prefix + '-frames.txt').read().splitlines() if line.strip()]
    name = prefix.replace(chr(92), '/').split('/')[-1]
    gaps = sorted(b - a for a, b in zip(blanks, blanks[1:]))
    interval = gaps[len(gaps) // 2]
    frames = frames_of_the_monitor(rows, blanks, interval)
    began = [row[BEGAN] for row in frames]
    # For each refresh, when it came and when the frame it was handed began.
    handed = {}
    for row in frames:
        if row[SHOWN_AT_REFRESH]:
            handed[row[SHOWN_AT_REFRESH]] = (row[SHOWN_AT], row[BEGAN])
    # For each frame, the first refresh that was handed it or a later one.
    shown_by = [None] * len(frames)
    following = None
    for i in range(len(frames) - 1, -1, -1):
        if frames[i][SHOWN_AT_REFRESH]:
            following = frames[i][SHOWN_AT_REFRESH]
        shown_by[i] = following
    new_pictures = [c[0] for c in changes if c[2] >= pixels and began[0] <= c[0] <= began[-1]]
    if not new_pictures:
        raise SystemExit('%s has no change of %d pixels or more.' % (name, pixels))
    per_refresh = collections.Counter()
    window_of_refresh = {}
    places = collections.defaultdict(list)
    for at in new_pictures:
        i = bisect.bisect_right(began, at) - 1
        if i < 0 or shown_by[i] is None:
            continue
        per_refresh[shown_by[i]] += 1
        w = int((at - new_pictures[0]) / 1e9 // window) if window else 0
        window_of_refresh.setdefault(shown_by[i], w)
        j = bisect.bisect_right(blanks, at) - 1
        if j >= 0:
            places[w].append(((at - blanks[j]) / interval) % 1.0)
    first, last = min(per_refresh), max(per_refresh)

    def is_the_window_managers(refresh):
        frame = handed.get(refresh)
        return frame is None or frame[0] - frame[1] > interval * 3 // 2

    beside = set()
    for refresh in range(first, last + 1):
        if is_the_window_managers(refresh):
            beside.update(range(refresh - 2, refresh + 3))
    own = collections.Counter()
    theirs = collections.Counter()
    skipped = collections.Counter()
    w = 0
    for refresh in range(first, last + 1):
        w = window_of_refresh.get(refresh, w)
        if handed.get(refresh) is None:
            skipped[w] += 1
        if per_refresh.get(refresh, 0) == 1:
            continue
        if refresh in beside:
            theirs[w] += 1
        else:
            own[w] += 1

    def place(values):
        mean = sum(cmath.exp(2j * math.pi * value) for value in values) / max(1, len(values))
        return (cmath.phase(mean) / (2 * math.pi)) % 1.0

    seconds = (began[-1] - began[0]) / 1e9
    print('| %s | %.0f | %d | %d | %d | %d | %.2f |' % (name, seconds, last - first + 1, sum(skipped.values()), sum(theirs.values()), sum(own.values()), place([p for ps in places.values() for p in ps])))
    if window:
        for w in sorted(places):
            print("    %5.0f s: changes fall at %.2f; refreshes the window manager skipped %d; none or two: beside those %d, the window's own %d" % (w * window, place(places[w]), skipped[w], theirs[w], own[w]))


def main():
    args = sys.argv[1:]
    if len(args) == 4 and args[0] == 'record':
        record(args[1], float(args[2]), args[3])
        return
    if len(args) >= 2 and args[0] == 'count':
        args = args[1:]
        window = 0.0
        pixels = 500000
        while args and args[0] in ('--windows', '--pixels'):
            if args[0] == '--windows':
                window = float(args[1])
            else:
                pixels = int(args[1])
            args = args[2:]
        print("| run | s | refreshes | skipped by the window manager | none or two beside those | none or two of the window's own | changes fall at |")
        print('|---|---:|---:|---:|---:|---:|---:|')
        for prefix in args:
            count(prefix, window, pixels)
        return
    raise SystemExit(__doc__)


if __name__ == '__main__':
    main()
