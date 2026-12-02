# Core 3 DSP helper A/B

The helper is experimental and off by default. The physical SP-16 comparison is pending.
The prepared local kit is `deliverables/hdslaveos-sp16-core3-ab.zip`. It contains the ARM
binary, the stick ZIP with all four bundled plug-ins, and both configurations. The kit was
built against `ca00d8e2` plus this branch's DSP changes.

## Run the comparison

Use the same binary, test stick, saved project, and workload in A, B, and a repeat of A.
Keep the SP-16 internal codec configuration at 44.1 kHz, 64 frames × 2 periods. Set these
values in the existing `hdslaveos-sp16.conf`, keeping the project's data location and other settings.

```ini
audio_device=default
audio_rate=44100
audio_period=64
audio_periods=2
audio_diagnostics=1
log_file=1
log_level=info
dsp_threads=0
```

Set only `dsp_threads=1` for B. Relaunch between runs. Use a warmed-up unit. Repeat with a
light project and a busy project with sample tracks and built-in effects. Keep plug-in load,
scene changes, recording, and pad and MIDI activity consistent between runs.
Hosted plug-ins, the analog filter track, SEND, and MASTER run on core 1.

Exit through **UTILITY → SYSTEM → EXIT TO BOOTMENU** after each run so the app writes
the timing summary. On a default boot-menu stick the log is at
`hdslaveos-sp16-data/hdslaveos-sp16/logs/hdslaveos-sp16.log`; with a custom data location,
use its `logs/` directory. Save the startup and shutdown lines for each run.
Confirm `helper active` and a positive `rendered_tracks` count in B on the busy project.

## Decide what to refine

- Compare the p99.9 and maximum **period ready to write** times, MAIN queue minimum depth,
  and the share of successful probes reported as empty or near empty. Read queue-probe and
  ALSA wait timings separately. MAIN can fill with silence on an empty queue even when
  the xrun count is zero.
- Keep the helper opt-in until the unit shows repeatably faster worst-case preparation at
  the same buffer with at least as much queue margin and no regression in capture, PHONES,
  filter send, pads, or MIDI.
- If the light project gets worse or most work is reclaimed, inspect helper waits and tune
  when it wakes and how much work triggers dispatch. If a serial stage dominates the missed
  deadlines, use its timing to target that stage first.
- Keep the first A/B focused on core 3 at the stock codec setting. Use a separate comparison
  for buffer changes or any extension to plug-in scheduling.

To regenerate the kit's binary and stick package from this branch, use
`scripts/unit-build.sh` and `scripts/stick-package.sh`.
