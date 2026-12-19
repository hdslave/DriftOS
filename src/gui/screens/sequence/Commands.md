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
- WRITE STEPS shows the first and last editable steps and the counts of added and cleared notes. The strip marks those changes with plus and minus signs. A hollow box with a dot indicates a stored PARAM trigger. OUT shows notes after condition and probability checks, including velocity and repeats. With active step modulation, PRE LFO labels the rhythm before the LFO changes probability or skips hits. When GENERATE is off, PREVIEW shows the proposed output and writing is disabled.
- To adjust a generated burst in STEP, touch a target or hold a step and turn knob 2. The first turn starts at the count shown in the grid. When several step keys are held, each starts at its own count. Turn knob 3 for speed. Hold SHIFT and turn knob 2 for condition or knob 3 for probability. Editing these locks leaves the track defaults alone.
- A RETRIGGER CNT lock has priority over a saved step count, then BURST, then the track count. Set CNT to 1 for a single hit. RETRIGGER SPD uses the step lock or the track speed. The count includes the initial note. A later note or choke can cut a train short. Unvoiced PARAM steps carry locks without repeats.

### ROLL

On a note track (MIDI / AS-1 / PLUGIN) the mode switcher reads STEP | ROLL | GENERATE and ROLL shows the piano roll
(PianoRoll.h) instead of the grid: the whole pattern's sounding notes, derived from the steps' triggers and NOTE locks
(domain/NoteSteps.h, as the engine sends them). The roll spans the pattern's LENGTH and shows the stored triggers;
GENERATE paints the grid only. The selection is one note (its step and chord slot) and mirrors into the targets, so
columns 1–3, CLEAR and QUANTIZE act on the selected note's step; it survives edits and clears on track, scene, pattern
or project change. A tap selects a note (an empty tap adds the step's note at that pitch), a second tap on one note
removes it, a drag pans the pitches, a drag on the keys' strip zooms them, a tap there refits them; the velocity lane
opens MOTION. Touch holds the step only in STEP mode. The SELECTOR push removes the selected note (then its neighbour,
so repeated pushes clear a run); the step keys select the notes of their steps (a chord's in turn, then nothing).
SHIFT moves the selected note a step per detent (fine: its micro timing ±47; no selection: the whole pattern, as STEP
mode's SHIFT + ALL), LENGTH its gate in steps (the MidiLength lock; the track's LENGTH without a selection), NOTE its
pitch (an octave, fine a semitone, per detent; a chord member's NOTE lock holds its offset from the root).

- `seq.rollAdd` — a = track, b = step 0–127, c = pitch 0–127: the pitch sounds on the step (an empty or PARAM step gets
a trigger of the entry type — PARAM entry voices FULL — and a NOTE lock, a trigger silenced by a MidiVelocity lock of 0
the NOTE lock; the voiced step loses any NOTE2–4 lock and a MidiVelocity lock of 0. A sounding step takes the pitch as a
chord member when a slot is free). One undo step. False when the pitch already sounds there or the step is full (the
second note of an AS-1 track with the AS-1 synth preset). The screen refuses a silenced step ("Step silenced").
- `seq.rollMove` — a = track, b = from step, c = to step: the trigger and its locks move to an empty step. One undo
step; consecutive moves coalesce. False when the target holds a trigger; the target's own locks give way to the moved
ones.
- `seq.rollDelete` — a = track, b = step, c = chord slot 0–3: the slot's note stops sounding (a chord member takes a
NOTE lock of 0 = OFF; the root of an otherwise silent step clears the step's trigger and locks). One undo step. False
for the root of a sounding chord: clear the step instead.

### GENERATE

Tap `GENERATE` on the SEQUENCE switch or tap the knob strip tab. `SHIFT + STRIP HOLD` opens and closes GENERATE from any screen. `STEP` or the strip tab returns to SEQUENCE. BACK returns to the caller.

- Start with four hits in 16 steps. Turn knobs 1–3 or tap the minus and plus buttons to set HITS, LENGTH and ROTATE. A length of 0 follows the track loop. Tapping the ring sets rotation. Tap the center or GEN OFF to hear the rhythm.
- PLAY uses the generated rhythm. GATE keeps only matching stored steps. ADD fills the gaps. Change the route on screen, or with SHIFT + knob 4 while Woggle is closed.
- Tap **+ ZULARIC** for the rhythm library. Pick a rhythm or use the arrows or SHIFT + knob 6 to change CELL. The arrows and knob work while Woggle is open too. Preset rhythms have fixed hit counts and lengths. Tap a row or turn knob 4 to choose BODY, ECHO, GHOST or HALF. RANDOM draws at each track grid point. Its wheel shows the BODY probability. HALF keeps alternate BODY hits starting with the first.
- Tap **+ WOGGLE CLOCK MOD** for clocked variation. Turn knob 5 to add motion and knob 6 to set the clock rate. Tap the clock line at the foot of the SEED tile to switch CLOCK (`seq.gen.clock`) between SYNC and FREE; on FREE, knob 6 sets FREE RATE (`seq.gen.freeRate`, 0.05–20 Hz, shown as FREE 1.00 Hz), which follows the tempo so it keeps its speed in seconds. Hold SHIFT for SMOOTH, DISTURB and BURST on knobs 1–3 and DRIFT (`seq.gen.drift`) on knob 4. BURST can add repeats even with WOGGLE at zero. DRIFT times each step that plays by the woggle's voltage at that moment (a wave that heads for each new sample, overshoots a little and settles at a speed SMOOTH sets, so it keeps moving between clocks), up to half a step either way at 100%, on top of OFFSET, swing and a FREE slide; it needs no WOGGLE, ignores INPUT, keeps the rhythm, and its bursts follow the note. The scope draws the voltage as the DRIFT trace. SHIFT + knob 5 changes the SEED for Woggle and RANDOM. Zero (LINK) links the tracks and draws anew on every PLAY. SEED 1–16 gives a track its own stream that plays the same from every PLAY at the same place, after a reload and in RENDER AUDIO.
- Woggle's patch: tap a jack beside the scope to patch or unpatch HITS (`seq.gen.toHits`), ROTATE (`seq.gen.toRotate`) and SLIDE (`seq.gen.toSlide`). HITS and ROTATE start patched. SLIDE moves each hit from its own step by up to a quarter of the cell. The switch beside SLIDE (`seq.gen.slide`) picks GRID (whole steps) or FREE (1/48 steps, added to OFFSET). Tap the INPUT tile (`seq.gen.input`) to feed the patch and velocity the WOGGLED or the STEPPED value; the scope underlines the one in use. Live amounts show on each jack, and VEL (plus S, the slide, and D, the drift in steps) on the WOGGLE tile.
- Open either panel first. Use the plus button in the other panel header to add the second. The selector can focus and open either module. Opening and closing an unused panel leaves playback and undo history alone. Configured modules appear automatically when revisiting a track.
- REMOVE (`seq.gen.remove`, a = track, b = 0 for Zularic or 1 for Woggle) restores EUCLID and BODY or sets WOGGLE, BURST and DRIFT to zero in one undo step. It preserves the Euclidean controls, clock settings, seed, Woggle's patch and programmed steps.
- Views read: `sequence` (SequenceView.h) and `generate` (GenerateView.h).

Selected steps stay selected across bars of the same track and pattern. The status line counts the selection and shows how many steps are on the current bar when others are selected elsewhere. Changing track, scene, pattern or project clears the selection. Turning a knob in columns 1–3 writes the affected locks together through `ParamSource::setLocks` so one undo restores the entire edit. OFFSET starts from each step's own timing. An explicit lock takes priority over a recorded offset or count.

The `sequence` view supplies the grid and playing step. The knob strip uses `sequence.controls` for the selected track's stored timing, loop, RATE and RESET between frames. Only an unlocked count that may have a generated burst needs the full grid.

SHIFT page (SEQUENCE SHIFT): while SHIFT is held, the on-screen BAR buttons select bars 5–8; bars past the pattern length are disabled. The strip shows CONDITION on column 2 (`seq.condition`), PROBABILITY on column 3 (`seq.probability`) and POLYMETER's RESET · RATE · LENGTH on columns 4–6 (screen columns `seq.reset`, `seq.rate`, `seq.loopLength`); LENGTH runs 1 to the steps left after the loop's first step. The grid dims the steps outside the selected track's loop.

CONDITION and PROBABILITY independently use held steps, selected targets or the track default, in that order. While SHIFT is held, the grid shows conditions and chances below active triggers in place of the STEP / GENERATE switch. Passes count from PLAY or a pattern change, including on tracks with their own loops.
