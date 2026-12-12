# SEQUENCE commands (UiCommand ids; the current scene / pattern, one undo step each)

- `seq.triggerType` — a = 0 FULL / 1 HALF / 2 PARAM: the type step entry writes (SEQ-011; v1 parameter `seq.triggerType`, no catalogue row yet; the screen also writes the value when the ParamSource knows the key).
- `seq.shift` — a = track 0–15, b = bar 0–7 (SHIFT AREA BAR) or −1 (ALL = the pattern), c = detents (±): rotates the track's triggers one step per detent, locks travel with the cells; consecutive detents one undo step (SEQ-036, v1 `core::perf::shiftSteps`).
- `seq.confirmClear` — a = track, b = bar 0–7, c = step mask of the bar (bit n = step n + 1; the targets, else all 16): asks the destructive message "CLEAR TRIGGERS" / "Clear N trigger(s) on track T, bar B?" with CANCEL (default) / CLEAR and, on CLEAR, clears those steps' triggers (undoable). Only sent when the steps hold at least one trigger (else the screen toasts "No triggers to clear").
- `seq.quantize` — a = track, b = bar, c = step mask as above: zeroes the steps' OFF SET (strength 100 %, v1 `quantizeOffsets`), undoable, no question. The screen toasts "Quantized N trigger(s)".
- `seq.randomizeSlices` — a = track, b = bar, c = step mask as above. On a sample track this appears when the shown bar contains a FULL trigger with a playable slice lock. It picks a different playable slice for each masked slice lock on a FULL trigger, in one undo step. The trigger cells and all other locks stay as set.

- `seq.loop` — a = track, b = the loop's first step 0–127, c = its steps 1–128 (POLYMETER, ported from tristantinus's SP-16 APP): the track plays steps [b, b + c) of the pattern and wraps on them; a loop that is the whole pattern is stored as "the pattern's LENGTH". Turns of one pattern coalesce into one undo step.
- `seq.rate` — a = track, b = RATE 0 1/32, 1 1/16T, 2 1/16, 3 1/8T, 4 1/8, 5 1/4: the grid the track steps on.
- `seq.reset` — b = RESET 0 FREE, 1 PATTERN, 2–6 = 1, 2, 4, 8, 16 BARS: when the pattern's tracks with a loop or RATE of their own start their loop again (FREE: never during the run; PATTERN: every pass; N BARS: every N × 4 quarters of the run).

- `seq.toggleStep` — a = track 0–15, b = pattern step 0–127: toggles a stored trigger inside the played track loop using the current entry type. The bottom strip ignores dimmed steps.
- `seq.gen.print` writes the current cycle of track a as one independent undo step. The range is limited to the played loop and BAR MODE. Silenced triggers lose their locks. New notes on empty steps and voiced PARAM steps under PLAY or ADD become FULL triggers. They keep their own locks. BURST writes a RETRIGGER CNT lock only when the step has neither a count lock nor a saved count. GENERATE stays on after writing. Turn it off to hear the steps alone.
- WRITE STEPS shows the first and last editable steps and the counts of added and cleared notes. The strip marks those changes with plus and minus signs. A hollow box with a dot indicates a stored PARAM trigger. OUT shows notes after condition and probability checks, including velocity and repeats. When GENERATE is off, PREVIEW shows the proposed output and writing is disabled.
- To adjust a generated burst in STEP, touch a target or hold a step and turn knob 2. The first turn starts at the count shown in the grid. When several step keys are held, each starts at its own count. Turn knob 3 for speed. Hold SHIFT and turn knob 2 for condition or knob 3 for probability. Editing these locks leaves the track defaults alone.
- A RETRIGGER CNT lock has priority over a saved step count, then BURST, then the track count. Set CNT to 1 for a single hit. RETRIGGER SPD uses the step lock or the track speed. The count includes the initial note. A later note or choke can cut a train short. Unvoiced PARAM steps carry locks without repeats.

### GENERATE

Tap `GENERATE` on the SEQUENCE switch or tap the knob strip tab. `SHIFT + STRIP HOLD` opens and closes GENERATE from any screen. `STEP` or the strip tab returns to SEQUENCE. BACK returns to the caller.

- Start with four hits in 16 steps. Turn knobs 1–3 or tap the minus and plus buttons to set HITS, LENGTH and ROTATE. A length of 0 follows the track loop. Tapping the ring sets rotation. Tap the center or GEN OFF to hear the rhythm.
- PLAY uses the generated rhythm. GATE keeps only matching stored steps. ADD fills the gaps. Change the route on screen or with SHIFT + knob 4.
- Tap **+ ZULARIC** for the rhythm library. Pick a rhythm or use the arrows or SHIFT + knob 6 to change CELL. The arrows and knob work while Woggle is open too. Preset rhythms have fixed hit counts and lengths. Tap a row or turn knob 4 to choose BODY, ECHO, GHOST or HALF. RANDOM draws at each track grid point. Its wheel shows the BODY probability. HALF keeps alternate BODY hits starting with the first.
- Tap **+ WOGGLE CLOCK MOD** for clocked variation. Turn knob 5 to add motion and knob 6 to set the clock rate. Hold SHIFT for SMOOTH, DISTURB and BURST on knobs 1–3. BURST can add repeats even with WOGGLE at zero. SHIFT + knob 5 changes the shared SEED for Woggle and RANDOM. Zero links the tracks.
- Open either panel first. Use the plus button in the other panel header to add the second. The selector can focus and open either module. Opening and closing an unused panel leaves playback and undo history alone. Configured modules appear automatically when revisiting a track.
- REMOVE (`seq.gen.remove`, a = track, b = 0 for Zularic or 1 for Woggle) restores EUCLID and BODY or sets WOGGLE and BURST to zero in one undo step. It preserves the Euclidean controls, clock settings, seed and programmed steps.
- Views read: `sequence` (SequenceView.h) and `generate` (GenerateView.h).

Selected steps stay selected across bars of the same track and pattern. The status line counts the selection and shows how many steps are on the current bar when others are selected elsewhere. Changing track, scene, pattern or project clears the selection. Turning a knob in columns 1–3 writes the affected locks together through `ParamSource::setLocks` so one undo restores the entire edit. OFFSET starts from each step's own timing. An explicit lock takes priority over a recorded offset or count.

The `sequence` view supplies the grid and playing step. The knob strip uses `sequence.controls` for the selected track's stored timing, loop, RATE and RESET between frames. Only an unlocked count that may have a generated burst needs the full grid.

SHIFT page (SEQUENCE SHIFT): while SHIFT is held, the on-screen BAR buttons select bars 5–8; bars past the pattern length are disabled. The strip shows CONDITION on column 2 (`seq.condition`), PROBABILITY on column 3 (`seq.probability`) and POLYMETER's RESET · RATE · LENGTH on columns 4–6 (screen columns `seq.reset`, `seq.rate`, `seq.loopLength`); LENGTH runs 1 to the steps left after the loop's first step. The grid dims the steps outside the selected track's loop.

CONDITION and PROBABILITY independently use held steps, selected targets or the track default, in that order. While SHIFT is held, the grid shows conditions and chances below active triggers in place of the STEP / GENERATE switch. Passes count from PLAY or a pattern change, including on tracks with their own loops.
