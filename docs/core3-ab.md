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
The analog filter track, SEND and MASTER run on core 1. With `helper active (adaptive)`, the plug-ins on
tracks are grouped by plug-in file (plug-ins without a file key, such as LV2, count as one file): the instances of
one file never run on two cores at once. A SEND or MASTER insert of the same file runs on core 1 after the tracks.
A group moves to core 3 only when that shortens the block by more than 0.1 ms, judged by its recent peak cost, so
one heavy plug-in stays on core 1 while the helper renders the other tracks. A group with a track on the analog
filter stays on core 1. The remaining busy tracks go to whichever core is free, heaviest first. With
`helper active (alternating)`, all plug-ins stay on core 1.

Exit through **UTILITY → SYSTEM → EXIT TO BOOTMENU** after each run so the app writes
the timing summary. On a fresh DriftOS stick the log is at `driftos-data/driftos/logs/driftos.log`.
When using an existing library or a custom data location, look for `logs/driftos.log` inside that data directory.
Save the startup and shutdown lines for each run.
On a computer, from the packaged `audio-check` directory, run
`python3 bench_sp16_codec.py --all-runs /path/to/driftos.log` to read the completed runs in order.
From a source checkout the reader is `tests/bench/bench_sp16_codec.py`. With separate saved logs, pass
the files in A, B, A order. By default the reader shows the last completed internal-audio run per file.

Confirm `helper active (adaptive)` and a positive `rendered_tracks` count in B on the busy project.
In the adaptive line, `reclaimed_tracks` counts the shared tracks core 1 rendered itself, `pinned_forks` the
blocks with a plug-in group planned for core 3, and `reclaimed_groups` the blocks in which core 3 had not started
that group by the time core 1 ran out of other work, so core 1 rendered it itself (a late helper wake-up).
`helper active (alternating)` means adaptive scheduling did not activate.

## Decide what to refine

- Compare the p99.9 and maximum **period ready to write** times, MAIN queue minimum depth,
  and the share of successful probes reported as empty or near empty. Read queue-probe and
  ALSA wait timings alongside the MAIN recovery counts.
- If a project develops dropouts, try `dsp_adaptive=0` with the helper still enabled to compare with the
  alternating split. Check worst-case preparation, MAIN queue margin, capture, PHONES, filter send, pads,
  and MIDI at the same buffer setting.
- B measures one track per block for its cost-based split, and with two plug-in groups or more every plug-in
  track in every block: two clock reads per measured track that A does not make. On the unit's Linux 3.0 a clock
  read is likely a system call (the ARM kernel has no fast user-space clock before 4.1), so with many plug-in
  tracks this is a few µs per block. They are part of the helper's cost, not a fault of the comparison.
- If `reclaimed_groups` is close to `pinned_forks`, core 3 is starting late in nearly every block and core 1 renders
  the group itself. That costs about what running everything on core 1 costs, and a helper that late could not
  take shared tracks either, so try lengthening the helper's wait before anything else.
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
  one effect at a time. Check the tracks, SEND and MASTER times. Under the adaptive split, plug-ins of two different
  files can run on different cores; `pinned_forks` less `reclaimed_groups` shows how often core 3 ran one, and
  `helper wait` how long core 1 then waited for it. Under the alternating split, hosted instruments and effects
  stay on CPU 1.
  Each instance logs a `plugin process` line when it is unloaded or the app exits: the time of its own
  process call per block. Starting processing, parameter flushes outside a block and tail queries are not
  included. Each line is one instance, named by its plug-in's id, so two instances of one
  plug-in give two lines with the same id. An instance never called with diagnostics on logs no line.
  Instances that RENDER AUDIO uses are marked `offline`.

## Page faults and message bursts

- `audio thread page faults` counts the audio thread's minor and major faults. `before_loop` covers its start
  and the priming. The rest are counted per period: how many periods had one, and the most in one period.
  A major fault reads from storage. Each `glitch` line also gives its period's `page_minor` and `page_major`.
  `periods` counts the periods read. It can be one more than the periods written when the stream was lost.
  A period cut short by quitting is not read. Only the audio thread's own faults are counted, not the DSP
  helper's on core 3 or any other thread's. A helper fault shows at most as a longer `tracks` time: the audio
  thread renders the tracks the helper has not started, and waits in `helper wait` for one it has, and for a
  plug-in group the helper runs.
- `drain` times step 1 of each engine block: live notes, queued edits and installs. A scene or pattern switch from
  the panel arrives there as a request. When the scene has its own tempo, a tempo edit follows: with the request
  when stopped, otherwise once the switch has happened. The switch itself happens in the transport step, in the
  same block or at the quantize boundary, and has no time of its own here: it is inside `engine callback`. On the
  unit an effect slot keeps only the types it is using or preparing, so a switch that needs a type a slot does not
  hold has that instance installed through the queue in the blocks that follow, and `drain` and the bridge line
  count it. The drain includes the first blocks, which apply the project loaded at start-up, so its maximum can
  be the start-up's: the `bridge` line's `slowest_drain_at_block` is the engine block of the longest drain, and the
  start-up's project is applied in the first few blocks.
- The `bridge` line gives `most_in_one_block`, the most messages applied in one block, `most_at_block`, the
  engine block of the last block that applied that many, and `blocks_at_limit`, how many blocks applied `limit`
  of them, so more may have waited. Engine blocks are 64 frames, about 689 a second, counted from the first
  block when audio starts.
- These three start in the block after the first block that finds the queue empty, given as
  `counted_from_block` (`-1` if no block did). Messages applied up to then are left out: what the app sends before
  audio starts (the start-up project's parameters, scenes, patterns, motion, chain and FX) and anything sent while
  that drains. Samples, slice tables, wave tables and plug-in instances that load later are counted, so a start-up
  with many samples can give large blocks too. Use `most_at_block` to tell such a batch from later work, such as
  a project opened while playing or the effect instances a scene switch needs.
- Live notes have their own queue and are not counted in `apply_calls`, `most_in_one_block`, `most_at_block` or
  `blocks_at_limit`. The longest drain and the most messages are each the run's largest. They may come from
  different blocks.
- In the `bridge` line, `apply_calls` and `deferrals` count tries. A message kept for a later block counts once
  in `apply_calls` and once in `deferrals` per block that kept it. Live notes kept for a later block count in
  `deferrals` the same way. `dropped` counts messages and live notes refused because their queue was full.
  `ignored` counts parameter edits the engine refused and PLAY or CONTINUE refused while a MIDI clock starts
  the transport. Other messages that change nothing are not counted.
- Times are kept in 25 µs steps, so for short stages the p99.9 often equals the maximum.
- With diagnostics on, each period makes one more system call for the fault counts. Each engine block adds two
  clock reads for the drain, and each plug-in call two more. On the unit's Linux 3.0 a clock read is likely a
  system call too. Compare runs only when both have diagnostics on.
