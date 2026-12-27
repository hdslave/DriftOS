# Commands of BPM/QUANTIZE (gui/screens/bpmquantize)

- `seq.recordQuantize` — a = record quantise index 0–5 (OFF, 1/32, 1/16T, 1/16, 1/8T, 1/8; SEQ-042).
- `transport.metronome` — a = 1 on, 0 off (UID-634).
- `transport.nudge` — a = −1 slower / +1 faster while held, 0 on release (SYN-005).
- `seq.liveQuantize` — a = 0 for TIMING CORRECT (immediate pads, nearest grid line on record), 1 for LIVE QNT (also quantize pad playback while running). QUANTIZE OFF bypasses both and keeps the selected mode.

COUNT IN reads and writes the existing `transport.preCount` setting. Its values are OFF, 1 BAR, and 2 BARS.
