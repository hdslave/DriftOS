# SP-16 audio comparison

Internal SP-16 audio defaults to the adaptive split when both threads meet its scheduling requirements.
The stick ZIP includes this guide, the [profiles](core3-ab/) and the Python log reader under
`driftos-data/driftos-docs/audio-check/`. To build a kit from source, run
`scripts/unit-build.sh`, then `scripts/stick-package.sh`.

## Run the comparison

Keep a copy of the active stick configuration. Use the same executable for every run and record its SHA-256
from the package checksum. For a stick using the older `hdslaveos-sp16.conf`, first copy it to `driftos.conf`
if the new file is absent. In that stick-root file, **replace** existing values for the keys listed in each
profile and add any missing keys once. Preserve the other settings, including the data path. Restore the
saved configuration when finished. Individual switches are also available in **UTILITY → AUDIO → SP-16 AUDIO
(AFTER RELAUNCH)**. Rows marked CONFIG follow an explicit launch setting until it is removed.

Check MAIN on a cold launch, then warm the unit for comparisons. Use the same saved project, output jack,
routing, gain and trigger for A → B → A. Record the output externally and note the time of each click.
For the helper comparison use [A · one core](core3-ab/A-one-core.conf) and
[B · core 3 helper](core3-ab/B-core-3-helper.conf). Both set MAIN and LINE IN to 44.1 kHz, 64 × 2,
and request 64 × 4 for FILTER RETURN, PHONES and FILTER SEND.
The two configurations differ only in `dsp_threads`. Relaunch between runs. Repeat with a
light project and a busy project with sample tracks and built-in effects. Keep plug-in load,
scene changes, recording, and pad and MIDI activity consistent between runs.
Hosted plug-ins, the analog filter track, SEND, and MASTER run on core 1.

Exit through **UTILITY → SYSTEM → EXIT TO BOOTMENU** after each run so the app writes
the timing summary. On a fresh DriftOS stick the log is at `driftos-data/driftos/logs/driftos.log`.
When using an existing library or a custom data location, look for `logs/driftos.log` inside that data directory.
Save the startup and shutdown lines for each run.
On a computer, from the packaged `audio-check` directory, run
`python3 bench_sp16_codec.py --all-runs /path/to/driftos.log` to read the completed runs in order.
From a source checkout the reader is `tests/bench/bench_sp16_codec.py`. With separate saved logs, pass
the files in A, B, A order. By default the reader shows the last completed internal-audio run per file.

Confirm `helper active (adaptive)` and a positive `rendered_tracks` count in B on the busy project.
`helper active (alternating)` means adaptive scheduling did not activate.

## Decide what to refine

- Compare the p99.9 and maximum **period ready to write** times, MAIN queue minimum depth,
  and the share of successful probes reported as empty or near empty. Read queue-probe and
  ALSA wait timings alongside the MAIN recovery counts.
- If a project develops dropouts, try `dsp_adaptive=0` with the helper still enabled to compare with the
  alternating split. Check worst-case preparation, MAIN queue margin, capture, PHONES, filter send, pads,
  and MIDI at the same buffer setting.
- B measures one track per block for its cost-based split: two clock reads that A does not
  make. They are part of the helper's cost, not a fault of the comparison.
- Read `idle_wakes` against `forks` in the helper's shutdown line. The helper is woken at the
  start of a block and again when the tracks are handed over. If `idle_wakes` is close to
  `forks`, the first wake comes too early to be a head start and costs a second wake-up per
  block: lengthen the helper's wait or drop the early wake.
- If the light project gets worse or most work is reclaimed, inspect helper waits and tune
  when it wakes and how much work triggers dispatch. If a serial stage dominates the missed
  deadlines, use its timing to target that stage first.
- The ready-to-write timer starts when the codec loop runs. A late wake can empty a hardware queue before that timer starts.
  Check the recorded event, queue probes and route counters together. On the null-device emulator only the functional results apply.

## Isolate a buffer or route issue

- **MAIN queue runs low.** Keep the helper fixed and compare 64 × 2 → [64 × 3](core3-ab/C-main-64x3.conf) → 64 × 2.
  The overlay changes only the MAIN/capture geometry. At 44.1 kHz it adds 1.45 ms of ring capacity at the same
  callback interval. Check the negotiated buffer in the log. If small-period servicing remains limiting, compare
  [128 × 3](core3-ab/D-main-128x3.conf) separately. Its interval is 2.90 ms. Record a pulse through the physical
  path to measure its latency.
- **FILTER RETURN alone reports overruns.** Keep the helper and MAIN profile fixed. Compare
  the default four-period minimum → [configured period count](core3-ab/E-filter-return.conf) → four-period minimum.
  The codec still reads the return every period. Check its negotiated `buffer_frames`, `fallback_starts`,
  `gaps`, `overruns` and `skipped_frames`, and listen to the routed filter loop. At 64 × 2 the expected
  capacities with headroom on are MAIN 128, LINE IN 128 and FILTER RETURN 256 frames. When more than two
  periods accumulate, the reader can skip stale frames to bound latency. Check skipped frames and the recorded
  return as well as overruns.
- **PHONES alone crackles.** Use a project routed to PHONES. Check its drops, short writes and underruns.
  DriftOS inserts a fixed 64-frame headphone delay. The built-in `test_tone` plays on MAIN L/R and
  bypasses the engine and helper. It can isolate the MAIN codec path.
- **Only a plug-in-heavy project misses deadlines.** Keep the codec settings fixed and compare instances or bypass
  one effect at a time. Check the tracks, SEND and MASTER times. Hosted instruments and effects stay on CPU 1.
