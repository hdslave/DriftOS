#!/usr/bin/env python3
"""Summarize completed SP-16 codec benchmarks from audio_diagnostics logs."""

import argparse
from pathlib import Path
import re


START = re.compile(r"audio: (.+): (\d+) Hz, (\d+) frames x (\d+), in \d+ out \d+")
STOP = re.compile(r"audio: stopped after (\d+) periods, (\d+) xruns")
READY = re.compile(r"period ready to write: n=(\d+) p99_us=(\d+) p999_us=(\d+) max_us=(\d+)")
QUEUE = re.compile(r"MAIN queue: buffer_frames=(\d+) samples=(\d+) min_frames=(-?\d+) "
                   r"empty=(\d+) near_empty=(\d+) query_errors=(\d+)")
RECOVERY = re.compile(r"MAIN recovery: errors=(\d+) attempts=(\d+) resumed=(\d+)")
ROUTE = re.compile(r"audio: ((?:PHONES playback|FILTER SEND playback|LINE IN capture|FILTER RETURN capture): [^\r\n]+)")


def report(path):
    # Pick the last completed internal-audio run. The boot-menu log can contain several launches.
    text = path.read_text(errors="replace")
    end = len(text)
    for startup in reversed(list(START.finditer(text))):
        stop = STOP.search(text, startup.end(), end)
        if stop and startup[1].startswith("Internal (MAIN,"):
            break
        end = startup.start()
    else:
        raise ValueError("no completed internal-audio run")

    ready = READY.search(text, startup.end(), stop.start())
    queue = QUEUE.search(text, startup.end(), stop.start())
    if not ready or not queue:
        raise ValueError("last completed run needs audio_diagnostics=1")

    rate, frames, periods = map(int, startup.groups()[1:])
    count, p99, p999, worst = map(int, ready.groups())
    capacity, samples, minimum, empty, near_empty, query_errors = map(int, queue.groups())
    recovery = RECOVERY.search(text, startup.end(), stop.start())
    period_us = frames * 1_000_000 / rate
    print(f"{path}: {rate} Hz, {frames}×{periods}, period budget {period_us:.1f} µs")
    print(f"  Ready time over {count} periods: p99 {p99} µs, p99.9 {p999} µs, max {worst} µs")
    print(f"  MAIN queue over {samples} probes: capacity {capacity}, min {minimum}, "
          f"empty {empty}, near empty {near_empty}, query errors {query_errors}")
    print(f"  {stop[1]} periods submitted, {stop[2]} xruns")
    if recovery:
        print(f"  MAIN errors {recovery[1]}, reopen attempts {recovery[2]}, resumed {recovery[3]}")
    for route in ROUTE.finditer(text, startup.end(), stop.start()):
        print(f"  {route[1]}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    args = parser.parse_args()
    for path in args.logs:
        try:
            report(path)
        except (OSError, ValueError) as error:
            parser.error(f"{path}: {error}")


if __name__ == "__main__":
    main()
