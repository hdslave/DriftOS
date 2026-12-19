# AMP ENVELOPE

ENV DEST opens `lfo.envelopeDestination`. Knob 6 walks the same `lfo.envelopeTargets` list. Both use
`lfo.setDestination` with the selected track, the target parameter ID (−1 for NONE) and the Envelope route.
The focused TRACK MENU card uses the same knob bindings.

Hold SHIFT for MOD ENVELOPE. Knobs 1, 2 and 5 set attack, hold and decay. The A, H and D handles edit those
same times. Knob 6 sets signed depth. ENV DECAY at AMP previews the amp envelope and follows its gain.
Knobs 3 and 4 still set the amp envelope's decay and sustain.

SETTING opens `env.setting` for Attack Curve, Release Curve and Retrigger. SYNC controls the amp envelope.
The graph reads `ui.envAutoZoom` from UTILITY.

In Sound Mode 2000, SAMPLE tracks use LEVEL, ATTACK, DECAY MODE, DECAY and VOICE. The A handle
edits attack and level. Drag M into the plot for START or past the right edge for END. In END on a
one-shot, D moves the start of the decay. SETTING offers VELO > ATTACK, VELO > LEVEL and RETRIGGER.
SYNC and the extra SHIFT decay and sustain controls are disabled. See [2000 mode](../../../../docs/2000-mode.md).
