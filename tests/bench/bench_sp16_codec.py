#!/usr/bin/env python3
"""Summarize completed SP-16 codec benchmarks from audio_diagnostics logs."""

import argparse
from pathlib import Path
import re


LAUNCH = re.compile(r"^.*?app: (?:DriftOS|hdslaveOS-SP16|freesp16) \S+ on [^\n]*$", re.M | re.I)
START = re.compile(r"audio: (.+): (\d+) Hz, (\d+) frames x (\d+), in \d+ out \d+")
STOP = re.compile(r"audio: stopped after (\d+) periods, (\d+) xruns")
READY = re.compile(r"period ready to write: n=(\d+) p99_us=(\d+) p999_us=(\d+) max_us=(\d+)")
QUEUE = re.compile(r"MAIN queue: buffer_frames=(\d+) samples=(\d+) min_frames=(-?\d+) "
                   r"empty=(\d+) near_empty=(\d+) query_errors=(\d+)")
RECOVERY = re.compile(r"MAIN recovery: errors=(\d+) attempts=(\d+) resumed=(\d+)")
ROUTE = re.compile(r"audio: ((?:PHONES playback|FILTER SEND playback|LINE IN capture|FILTER RETURN capture): [^\r\n]+)")

MODE = re.compile(r"audio: diagnostic render: ([^\r\n]+)")
HELPER = re.compile(r"dsp: (helper active \([^)]*\): [^\r\n]+)")
STAGE = re.compile(r"(?:audio|dsp): (input capture|engine callback|output packing|auxiliary writes|MAIN write and wait|"
                   r"drain|tracks|send|master|helper wait): n=\d+ p99_us=\d+ p999_us=(\d+) max_us=(\d+)")
FAULTS = re.compile(r"audio: audio thread page faults: ([^\r\n]+)")
BRIDGE = re.compile(r"dsp: bridge: ([^\r\n]+)")
PLUGIN = re.compile(r"dsp: plugin process (.+?) \(((?:instrument|effect)(?:, offline)?)\): n=(\d+) p99_us=\d+ "
                    r"p999_us=(\d+) max_us=(\d+)")


def completed_runs(text):
    # Helper statistics follow the audio stop. Bound them by the next launch or device startup.
    for launch in LAUNCH.split(text):
        starts = list(START.finditer(launch))
        for i, startup in enumerate(starts):
            if not startup[1].startswith("Internal (MAIN,"):
                continue
            end = starts[i + 1].start() if i + 1 < len(starts) else len(launch)
            run = launch[startup.end():end]
            stop = STOP.search(run)
            if stop:
                yield startup, run, stop


def report_run(label, startup, run, stop):
    ready = READY.search(run, 0, stop.start())
    queue = QUEUE.search(run, 0, stop.start())
    if not ready or not queue:
        raise ValueError("completed run needs audio_diagnostics=1")

    rate, frames, periods = map(int, startup.groups()[1:])
    count, p99, p999, worst = map(int, ready.groups())
    capacity, samples, minimum, empty, near_empty, query_errors = map(int, queue.groups())
    recovery = RECOVERY.search(run, 0, stop.start())
    period_us = frames * 1_000_000 / rate
    print(f"{label}: {rate} Hz, {frames}×{periods}, period budget {period_us:.1f} µs")
    mode = MODE.search(run, 0, stop.start())
    helper = HELPER.search(run, stop.end())
    if mode:
        print(f"  Render: {mode[1]}")
    if helper:
        print(f"  {helper[1]}")
    elif not mode or mode[1] == "engine, helper started":
        print("  Helper mode unreported")
    print(f"  Ready time over {count} periods: p99 {p99} µs, p99.9 {p999} µs, max {worst} µs")
    print(f"  MAIN queue over {samples} probes: capacity {capacity}, min {minimum}, "
          f"empty {empty}, near empty {near_empty}, query errors {query_errors}")
    if samples:
        print(f"  Empty or near-empty share: {100 * (empty + near_empty) / samples:.2f}% of successful probes")
    else:
        print("  Queue margin unavailable (no successful probes)")
    for stage in STAGE.finditer(run):
        print(f"  {stage[1]}: p99.9 {stage[2]} µs, max {stage[3]} µs")
    faults = FAULTS.search(run)
    if faults:
        print(f"  Audio thread page faults: {faults[1]}")
    bridge = BRIDGE.search(run)
    if bridge:
        print(f"  Bridge: {bridge[1]}")
    for plugin in PLUGIN.finditer(run):
        print(f"  Plug-in {plugin[1]} ({plugin[2]}): {plugin[3]} calls, p99.9 {plugin[4]} µs, max {plugin[5]} µs")
    print(f"  {stop[1]} periods submitted, {stop[2]} xruns")
    if recovery:
        print(f"  MAIN errors {recovery[1]}, reopen attempts {recovery[2]}, resumed {recovery[3]}")
    for route in ROUTE.finditer(run, 0, stop.start()):
        print(f"  {route[1]}")


def report(path, all_runs=False):
    runs = list(completed_runs(path.read_text(errors="replace")))
    if not runs:
        raise ValueError("no completed internal-audio run")
    if not all_runs:
        report_run(path, *runs[-1])
        return
    reported = 0
    for index, run in enumerate(runs, 1):
        label = f"{path} (run {index})"
        try:
            report_run(label, *run)
            reported += 1
        except ValueError as error:
            print(f"{label}: {error}")
    if reported == 0:
        raise ValueError("no completed internal-audio run with diagnostics")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--all-runs", action="store_true", help="show each completed internal-audio run in log order")
    parser.add_argument("logs", type=Path, nargs="+")
    args = parser.parse_args()
    for path in args.logs:
        try:
            report(path, args.all_runs)
        except (OSError, ValueError) as error:
            parser.error(f"{path}: {error}")


if __name__ == "__main__":
    main()
