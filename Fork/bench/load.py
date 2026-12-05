"""Keeps every logical processor busy for a while, at normal priority: something to measure against.

    python Fork/bench/load.py 45        for 45 seconds
    python Fork/bench/load.py 45 8      with 8 processes instead of one for each logical processor

Start it, then the run to measure, in another terminal. It ends by itself.
"""

import multiprocessing
import sys
import time


def spin(until):
    count = 0
    while time.time() < until:
        for _ in range(100000):
            count += 1


if __name__ == "__main__":
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 30
    processes = int(sys.argv[2]) if len(sys.argv) > 2 else multiprocessing.cpu_count()
    until = time.time() + seconds
    workers = [multiprocessing.Process(target=spin, args=(until,)) for _ in range(processes)]
    for worker in workers:
        worker.start()
    for worker in workers:
        worker.join()
