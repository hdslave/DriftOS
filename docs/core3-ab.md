# Core 3 DSP helper A/B

Internal SP-16 audio defaults to the adaptive split when both threads meet its scheduling requirements.
The physical SP-16 comparison is pending.
Build the test kit from the commit under test: `scripts/unit-build.sh`, then `scripts/stick-package.sh`
for the stick ZIP with all four bundled plug-ins. The two configurations are in [core3-ab/](core3-ab/).
Note the commit in the run log, because a kit from an older commit lacks later engine and codec changes.

## Run the comparison

Use the same binary, test stick, saved project, and workload in A, B, and a repeat of A.
Keep MAIN and capture at 44.1 kHz, 64 frames × 2 periods. Use the same PHONES and FILTER SEND
setting in both runs (64 × 4 by default). Copy the settings from
[A · one core](core3-ab/A-one-core.conf) or [B · core 3 helper](core3-ab/B-core-3-helper.conf)
into the existing `driftos.conf`. Keep the project's data location and other settings.
The two configurations differ only in `dsp_threads`. Relaunch between runs. Use a warmed-up unit. Repeat with a
light project and a busy project with sample tracks and built-in effects. Keep plug-in load,
scene changes, recording, and pad and MIDI activity consistent between runs.
Hosted plug-ins, the analog filter track, SEND, and MASTER run on core 1.

Exit through **UTILITY → SYSTEM → EXIT TO BOOTMENU** after each run so the app writes
the timing summary. On a fresh DriftOS stick the log is at `driftos-data/driftos/logs/driftos.log`.
When using an existing library or a custom data location, look for `logs/driftos.log` inside that data directory.
Save the startup and shutdown lines for each run.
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
- Keep the first A/B focused on core 3 at the stock codec setting. Use a separate comparison
  for buffer changes or any extension to plug-in scheduling.
