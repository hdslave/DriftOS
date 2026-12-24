# SEQUENCE commands (UiCommand ids; the current scene / pattern, one undo step each)

- `seq.triggerType` — a = 0 FULL / 1 HALF / 2 PARAM: the type step entry writes (SEQ-011; v1 parameter `seq.triggerType`, no catalogue row yet; the screen also writes the value when the ParamSource knows the key).
- `seq.shift` — a = track 0–15, b = bar 0–7 (SHIFT AREA BAR) or −1 (ALL = the pattern), c = detents (±): rotates the track's triggers one step per detent, locks travel with the cells; consecutive detents one undo step (SEQ-036, v1 `core::perf::shiftSteps`).
- `seq.confirmClear` — a = track, b = bar 0–7, c = step mask of the bar (bit n = step n + 1; the targets, else all 16), or b = −1 for every step of the pattern (all bars, SHIFT + CLEAR): asks the destructive message "CLEAR TRIGGERS" / "Clear N trigger(s) on track T, bar B?" (or "…, all bars?") with CANCEL (default) / CLEAR and, on CLEAR, clears those steps' triggers (undoable). Only sent when the steps hold at least one trigger (else the screen toasts "No triggers to clear").
- `seq.quantize` — a = track, b = bar, c = step mask as above: zeroes the steps' OFF SET (strength 100 %, v1 `quantizeOffsets`), undoable, no question. The screen toasts "Quantized N trigger(s)".
- `seq.quantizeNotes` — the QUANTIZE dialog of a note track, in STEP and ROLL: a = track, b = grid & 255 | (swing + 50) << 8 | (grid >> 8) << 16, c = (bar << 16) | mask for one bar's targets, −2 for targets in several bars (`UiState::quantizeSteps`), or −1 for every playing bar. `grid` counts roll ticks, 480 to a quarter note (1/1 = 1920, 1/16 = 120, 1/32T = 40), and 0 is ORIGINAL. Its lines start with the track's loop. A step's notes that start together move together to the nearest line, the later of two as near; a chord's notes with a start of their own each find their own line. Swing −50…+50 % shifts the odd lines. A note that lands on another step moves there with its locks and joins the notes it finds; it stays where it is when that step has no room, plays that pitch already, or holds other locks, and when it would start before the loop's first step with the rest of its chord on it. Every moved note remembers where it was played, and another QUANTIZE starts from there: ORIGINAL puts the masked notes back there, also those PAD QUANTIZE moved while recording. An OFF SET lock becomes the step's own offset. One undo step; false when nothing moved. Toasts "Quantized notes", "Original timing", "Occupied steps kept", "No change" or "No original timing".
- `seq.transposeNotes` — a = track, c = semitones: every note of the pattern, by as much of c as the highest and lowest leave room for. Consecutive turns coalesce.
- `seq.randomizeSlices` — a = track, b = bar, c = step mask as above. On a sample track this appears when the shown bar contains a FULL trigger with a playable slice lock. It picks a different playable slice for each masked slice lock on a FULL trigger, in one undo step. The trigger cells and all other locks stay as set.

- `seq.loop` — a = track, b = the loop's first step 0–127, c = its steps 1–128 (POLYMETER, ported from tristantinus's SP-16 APP): the track plays steps [b, b + c) of the pattern and wraps on them; a loop that is the whole pattern is stored as "the pattern's LENGTH". Turns of one pattern coalesce into one undo step.
- `seq.rate` — a = track, b = RATE 0 1/32, 1 1/16T, 2 1/16, 3 1/8T, 4 1/8, 5 1/4: the grid the track steps on.
- `seq.reset` — b = RESET 0 FREE, 1 PATTERN, 2–6 = 1, 2, 4, 8, 16 BARS: when the pattern's tracks with a loop or RATE of their own start their loop again (FREE: never during the run; PATTERN: every pass; N BARS: every N × 4 quarters of the run).

- `seq.toggleStep` — a = track 0–15, b = pattern step 0–127: toggles a stored trigger inside the played track loop using the current entry type. A FULL or HALF step it enters takes the pitches of the SCALE pads last hit, as a step key does, and on a DRUM MAP pad 1's note before any hit. The bottom strip ignores dimmed steps.
- `seq.gen.print` writes the current cycle of track a as one independent undo step. The range is limited to the played loop and BAR MODE. Silenced triggers lose their locks. New notes on empty steps and voiced PARAM steps under PLAY or ADD become FULL triggers. They keep their own locks. FUNKY ROLL writes RETRIGGER CNT and an unlocked SPD with the stroke timing and velocity profile only when the step has neither a count lock nor a saved count. GENERATE stays on after writing. Turn it off to hear the steps alone.
- WRITE STEPS shows the first and last editable steps and the counts of added and cleared notes. The strip marks those changes with plus and minus signs. A hollow box with a dot indicates a stored PARAM trigger. OUT shows notes after condition and probability checks, including velocity and repeats. With active step modulation, PRE LFO labels the rhythm before the LFO changes probability or skips hits. When GENERATE is off, PREVIEW shows the proposed output and writing is disabled.
- To adjust a generated roll in STEP, touch a target or hold a step and turn knob 2. The first turn starts at the count shown in the grid. When several step keys are held, each starts at its own count. Turn knob 3 for speed. Hold SHIFT and turn knob 2 for condition or knob 3 for probability. Editing these locks leaves the track defaults alone.
- A RETRIGGER CNT lock has priority over a saved step count, then FUNKY ROLL, then the track count. Set CNT to 1 for a single hit. RETRIGGER SPD uses the step lock, then the generated roll speed, then the track speed. The count includes the initial note. A later note or choke can cut a train short. Unvoiced PARAM steps carry locks without repeats.

### Step copy and paste

Hold SHIFT before tapping the source step key, then tap one or more destination keys while still holding SHIFT.
The target takes the trigger, timing, velocity, retrigger settings and locks with their end modes. A blank
source clears those values. Releasing SHIFT ends the copy. Hold the step before SHIFT for the lock controls.

### ROLL

On MIDI, External Synth and PLUGIN tracks, tap ROLL in STEP | ROLL | GENERATE to see stored triggers and NOTE locks.
A step holds up to eight pitches (`base::kMidiNotesPerStep`), each with its own velocity, length and start. The
TORAIZ AS-1 profile is monophonic.
GENERATE paints the STEP grid only. ALL shows the full pattern. On longer patterns, 1 BAR expands the selected
note's bar or the current edit bar. It uses the same BAR buttons and follow setting as the step keys. A short
last bar fills the grid. A touch interrupted by a page change writes nothing.

Tap an empty cell to add a pitch. Tap a note to select it, tap it again for its whole chord and once more (or DONE) to
deselect, or double-tap the note to remove it. When the note that is the step's NOTE goes, the chord's lowest other
note takes its place. NOTE goes up to B9 (119), so the last note up to there cannot leave higher ones behind. The SELECTOR walks the notes in time once one is selected, or to the right of QUANTIZE; from a whole chord it goes
to the chord's first note. Pressing it removes the note, or the whole chord, and selects the next. A step key selects
the step's whole chord, then each of its notes, then nothing. Drag the grid vertically to pan. Drag the keys to zoom or tap ZOOM + or ZOOM -
to zoom around the selected pitch or the middle of the view. FIT or a tap on the keys restores the full pitch
range of the phrase.

The highlighted key, step and velocity stem identify the selection. The readout shows its pitch, bar,
step within the bar, velocity and gate length in steps. For a whole chord it says CHORD with the loudest velocity and
the longest length, and every note is ringed. Each note of a chord has its own velocity and length;
the step's VELOCITY is its loudest note's and its LENGTH its longest note's. LENGTH turned on a held step (NOTE,
HOME) moves all its notes by the same amount, within 0.25–64 steps. A recorded note keeps the length it was held for,
down to one tick (1/120 of a 1/16 note). LENGTH turned on such a note goes to a quarter step again, on a held step
the next one the way it is turned.

The knobs, after mtslp's opensp:

| Column | No note selected | A note or a whole chord selected | SHIFT held |
|---|---|---|---|
| 1 | AREA: the pads' window of the scale (`midi.scale.degreeOffset`; off on a drum plug-in) | the same | ROTATE: `seq.shift` for the whole pattern |
| 2 | RETRIGGER CNT | VELOCITY of the note, or of the chord with its balance kept (a held step: its RETRIGGER CNT) | CONDITION |
| 3 | RETRIGGER SPD | the same, of its step | PROBABILITY |
| 4 | SHIFT rotates the whole pattern | SHIFT moves the note or chord a step (`seq.rollShift`) | TRANSPOSE (`seq.transposeNotes`); the selected note or chord: one tick, 1/120 of a 1/16 note |
| 5 | LENGTH, the track's | LENGTH of the note, or of the chord's longest with the others moving along | the same |
| 6 | NOTE, off | NOTE: a semitone a detent (`seq.rollPitch`) | the same |

POLYMETER's RESET, RATE and LENGTH stay on STEP's SHIFT page. CLEAR takes the selected step, the targets or the shown
bar. QUANTIZE takes the selected step, the targets or every playing bar.

Drag up or down in the VEL lane to set velocity, two canvas units for each value after the first 40. The drag sets
the chord of the stem nearest to where it starts, at most 40 units or one step's width away, and keeps the balance
between its notes. Early and late notes count where their stem is drawn. The tool row shows the chord's bar, step and
velocity until the finger lifts. A selected note takes the drag instead when it starts within 40 units of the note's
own stem, on the VEL label, or with no other stem in reach. A drag on another chord's stem drops the selection, and a
selected note outside the shown bars is left alone. A chord's stem is as tall as its loudest note, with a mark at each
softer one. A tap there does nothing. On a PLUGIN track with VELOCITY OFF the notes play at 127, so the drag shows
"Track VELOCITY is OFF" and changes nothing.

While REC records pads or MIDI keys on a note track, the note of each one held grows to the playhead until its own
release. CLEAR with SHIFT held clears every bar of the pattern (`seq.confirmClear` b = −1).
QUANTIZE opens the QUANTIZE dialog on a note track, in STEP too: GRID 1/1 to 1/32 and 1/8T to 1/32T (knob 1), SWING
−50…+50 % (odd grid lines early or late, knob 2), ORIGINAL, CANCEL and APPLY. Its title says SELECTION or ALL BARS.
APPLY and ORIGINAL send `seq.quantizeNotes`.

- `seq.rollAdd` — a = track, b = step 0–127, c = pitch 0–127. An empty or PARAM step gets a trigger of the entry
type (FULL for PARAM entry) and a NOTE lock. A sounding step takes a chord member when a slot is free.
The screen refuses a silenced step ("Step silenced"). One undo step. False for an existing pitch or a full
step, including a second note on an AS-1 track with the AS-1 synth preset.
- `seq.rollShift` — a = track, b = step | (chord slot + 1) << 8, with bit 16 for ticks, c = steps or ticks: moves one
note in time. It leaves its chord, joins the notes of the step it reaches, and keeps its velocity and length; a note alone
on its step takes the step's other locks along. False at the pattern's ends and where the step it reaches has no room
(eight notes, the same pitch, other locks), or when a chord would start before the loop's first step, which PLAY would
skip whole (a step's only note may). Slot part 0 moves the step's whole chord as one: its notes keep their distances,
and it goes to a step without notes of its own or not at all. Consecutive turns of one note or chord coalesce.
- `seq.rollPitch` — a = track, b as above, c = semitones: one note's pitch. The chord's other notes keep theirs, and a
pitch the step already plays is stepped over. Slot part 0 moves every note of the step by the same interval, as far as
all of them have room. Consecutive turns of one note or chord coalesce.
- `seq.rollDelete` — a = track, b = step, c = chord slot 0–7, or −1 for the whole chord: that note stops sounding. When it is slot 0 of a chord, the
lowest other note becomes the step's NOTE and the rest keep their pitches; the last note clears the step's trigger and
locks. False when only notes over 119 would be left.
One undo step.
- `seq.rollVelocity` — a = track, b = step | (chord slot + 1) << 8 (slot part 0 = every note of the step), c = velocity
1–127. The step keeps the loudest note's velocity and each softer note its share of it. One undo step; consecutive
turns coalesce. False on a PLUGIN track with VELOCITY OFF.
- `seq.rollLength` — a = track, b as above, c = length in quarter steps (1–256). With a slot it sets that note, and the
step keeps the longest note's length. Slot part 0 sets the chord's longest note and moves the others by as much. One
undo step; consecutive turns coalesce.

### GENERATE

Tap `GENERATE` on the SEQUENCE switch or tap the knob strip tab. `SHIFT + STRIP HOLD` opens and closes GENERATE from any screen. `STEP` or the strip tab returns to SEQUENCE. BACK returns to the caller.

- Start with four hits in 16 steps. Turn knobs 1–3 or tap the minus and plus buttons to set HITS, LENGTH and ROTATE. A length of 0 follows the track loop. Tapping the ring sets rotation. Tap the center or GEN OFF to hear the rhythm.
- PLAY uses the generated rhythm. GATE keeps only matching stored steps. ADD fills the gaps. Change the route on screen.
- Tap **+ ZULARIC** for the rhythm library. Pick a rhythm or use the arrows or knob 1 to change CELL. The arrows and knob work while Woggle is open too. Preset rhythms have fixed hit counts and lengths. Tap a row or turn knob 4 to choose BODY, ECHO, GHOST or HALF. RANDOM draws at each track grid point. Its wheel shows the BODY probability. HALF keeps alternate BODY hits starting with the first.
- Tap **+ WOGGLE CLOCK MOD** for clocked variation. Turn knob 5 to add motion and knob 6 to set the clock rate. Tap the clock line at the foot of the SEED tile to switch CLOCK (`seq.gen.clock`) between SYNC and FREE; on FREE, knob 6 sets FREE RATE (`seq.gen.freeRate`, 0.05–20 Hz, shown as FREE 1.00 Hz), which follows the tempo so it keeps its speed in seconds. With a preset rhythm or Woggle alone, hold SHIFT for SMOOTH, DISTURB, INPUT, DRIFT, SEED and CLOCK. With Zularic on EUCLID or RANDOM, knob 2 sets HITS and SHIFT + knob 6 sets LENGTH. INPUT and CLOCK remain on the touchscreen. DRIFT times each step that plays by the woggle's voltage at that moment (a wave that heads for each new sample, overshoots a little and settles at a speed SMOOTH sets, so it keeps moving between clocks), up to half a step either way at 100%, on top of OFFSET and swing; it needs no WOGGLE, ignores INPUT, keeps the rhythm, and rolls follow the note. The scope draws the voltage as the DRIFT trace. SHIFT + knob 5 changes the SEED for Woggle and RANDOM. Zero (LINK) links the tracks and draws anew on every PLAY. SEED 1–16 gives a track its own stream that plays the same from every PLAY at the same place, after a reload and in RENDER AUDIO.
- **PERFORM** switches the GENERATE body between the editor and the performance controls. Tap EDITOR to return. Knobs 1–6 control CELL, FUNKY ROLL, ACTIVITY, POCKET (ms), WOGGLE and RATE. SHIFT gives ROTATE, MAX COUNT, RESPONSE, DRIFT, SEED and CLOCK.
- **LIBRARY** remains available with KIT enabled. Selecting a cell sets `seq.gen.kitCell` while retaining the role. USE ROLE BEAT restores the suggestion. Linking an existing named rhythm keeps the rhythm. EUCLID and RANDOM are available from the same picker.
- **PART** offers an activity and timing pad. Tap one of the bottom steps to pin, rest or release that position. The override repeats every 16 track steps. LISTEN switches the pad to a programmed source selector, WITH, ANSWER and AVOID. A response uses the source's scheduled notes before effects. FIXED locks the generated figure, REACT follows other parts and EVOLVE allows the structural patch and four-bar phrase. Stored notes still obey their programmed conditions and probability.
- **KIT** in PERFORM shows eight tracks per bank. Tap the left edge to mute, the name to select, a step to edit and the percentage to set track chance. SOURCE shows the first 16 source steps. LAST BAR lights the positions reached in the last bar (longer loops fold into 16 positions).
- **PHRASE** assigns BODY, ANSWER, BREAK or FILL to each of four bars. BALANCE adjusts density and roll strength on the selected track. **PATCH** sets the depth per destination. Tap HITS, ROTATE or VEL to switch the corresponding connection. EDITOR keeps the full clock, patch and scope.
- **JAM** offers HOLD or LATCH and a temporary roll strip. FILL queues the following bar. CATCH BAR repeats the last completed sequencer bar using its onsets and counts with the current sounds and step locks. RELEASE, stop, leaving the screen or a pattern change ends the hold. WRITE STEPS is unavailable while performing a temporary gesture.
- `seq.gen.edit` takes a zero-based track in a. b selects the edit and c supplies the cell (0), mode (1), pin position (2) or packed phrase (3). `seq.gen.perform` sends a temporary gesture, strip depth, fill or catch (a = 0–3, b = value) through the control queue.
- **KIT** opens a role picker. LINK ACTIVE GEN (`seq.gen.linkKit`, b = 1) sets AUTO on enabled generators with recognised drum samples and no assigned role. AUTO follows sample changes. Knob 1 selects KIT ROLE (`seq.gen.kit`). An unknown AUTO sample plays its saved cell. OFF restores the cell. UNLINK ALL (b = 0) clears the scene’s roles in one undo step. A second drum of a given role plays an alternate part. PART, ROTATE and clock settings still apply.
- Try BODY with GROOVE for live replies. Programmed hits take priority, including on tracks with GENERATE off. A closed hat can cover a missing open hat, or a clap a missing snare. Percussion can leave a gap, answer one subdivision later or play a soft pickup before a busy beat. Mutes, solos, conditions and probability on other tracks affect the part even at FUNKY ROLL 0. Explicit counts take priority. The preview and WRITE STEPS use one pass before live step modulation. WRITE STEPS leaves GENERATE enabled. Turn it off to hear just the saved steps.
- **FUNKY ROLL** (`seq.gen.roll`) adds doubles to generated hits. Triples start at 40%, four-stroke pickups at 75%. Turn knob 2 on a named rhythm, knob 4 with Woggle alone or SHIFT + knob 3 with Zularic on EUCLID or RANDOM. Tap the tile to cycle 0, 25, 50, 75 and 100%. GATE adds no rolls. LEGACY means the old BURST sound is preserved until the first roll edit. Undo restores it.
- Rolls follow beat subdivisions and a four-bar phrase in 4/4. When a kit is linked, steps contribute where the grids coincide, even across different rates and lengths. Otherwise tracks sharing the same rate and loop length contribute. At each roll, the sequencer checks nearby generated and programmed hits against mutes, solos, step conditions and track or step probability. A skipped hit leaves space for the roll. Muting the rolling track cuts off pending roll taps. The check uses the current grid at note time. It cannot predict future edits or the audio level of a sample. A busier next step shortens the space for the roll. Doubles can fade or lift, triples can answer or build, and the longer turnaround builds into the next beat. A manual speed edit uses even repeats. Undo restores the printed timing and dynamics.
- **HITS REPEAT** shows as a green loop icon in the top bar: the main rhythm holds while rolls, timing or accents can vary. **HITS CAN CHANGE** shows as a colour-shifting dice icon and identifies PATCH, RANDOM, chance, conditions, a live step LFO or a varying kit part. SEED repeats a take from PLAY. It still allows variation between passes.
- Tap **GROOVE** (`seq.gen.groove`) for accents and timing on knob 5. It bypasses the jacks and keeps the hits. Each cell starts on time. Weaker notes move by up to 1/8 of a track step. Accents affect generated notes. ADD keeps programmed timing. DRIFT and FUNKY ROLL still work independently. The readouts show the output velocity range and the largest early and late moves by the generator as percentages of a track step. The lower row marks the timing direction. WRITE STEPS prints the timing and velocity, then clears the GROOVE depth (WOGGLE) and DRIFT in the same undo step.
- Tap **LIBRARY** when both panels are open to change CELL without removing Woggle. Pick a cell or tap BACK TO WOGGLE. Tap **PATCH** to restore all the saved connections. Named rhythms show PRESET COUNT and leave the HITS jack unchanged.
- Woggle's patch: tap a jack beside the scope to patch or unpatch HITS (`seq.gen.toHits`), ROTATE (`seq.gen.toRotate`) and VEL (`seq.gen.toVel`). All three start patched. HITS moves the hit count, ROTATE turns the cell and VEL shapes velocity accents on generated notes (40–127 at WOGGLE 100 and full VEL depth). WOGGLE sets the overall amount for every destination; each destination's depth in PATCH scales its own. Tap the INPUT tile (`seq.gen.input`) to feed the patch the WOGGLED or the STEPPED value; the scope underlines the one in use. HITS and ROTATE show their live changes beside each jack. The scope shows DRIFT in steps. The WOGGLE tile shows the live VEL, or VEL OFF when WOGGLE is raised and VEL is unpatched.
- Open either panel first. Use the plus button in the other panel header to add the second. The selector can focus and open either module. Opening and closing an unused panel leaves playback and undo history alone. Configured modules appear automatically when revisiting a track.
- REMOVE (`seq.gen.remove`, a = track, b = 0 for Zularic or 1 for Woggle) restores EUCLID and BODY or sets WOGGLE, FUNKY ROLL, legacy BURST and DRIFT to zero in one undo step. It preserves the Euclidean controls, clock settings, seed, Woggle's patch and programmed steps.
- Views read: `sequence` (SequenceView.h) and `generate` (GenerateView.h).

Selected steps stay selected across bars of the same track and pattern. The status line counts the selection and shows how many steps are on the current bar when others are selected elsewhere. Changing track, scene, pattern or project clears the selection. Turning a knob in columns 1–3 writes the affected locks together through `ParamSource::setLocks` so one undo restores the entire edit. OFFSET starts from each step's own timing. An explicit lock takes priority over a recorded offset or count.

The `sequence` view supplies the grid and playing step. The knob strip uses `sequence.controls` for the selected track's stored timing, loop, RATE and RESET between frames. Only unlocked counts and speeds that may have a generated roll need the full grid.

SHIFT page (SEQUENCE SHIFT): while SHIFT is held, the on-screen BAR buttons select bars 5–8; bars past the pattern length are disabled. The strip shows CONDITION on column 2 (`seq.condition`), PROBABILITY on column 3 (`seq.probability`) and POLYMETER's RESET · RATE · LENGTH on columns 4–6 (screen columns `seq.reset`, `seq.rate`, `seq.loopLength`); LENGTH runs 1 to the steps left after the loop's first step. The grid dims the steps outside the selected track's loop.

CONDITION and PROBABILITY independently use held steps, selected targets or the track default, in that order. While SHIFT is held, the grid shows conditions and chances below active triggers in place of the STEP / GENERATE switch. Passes count from PLAY or a pattern change, including on tracks with their own loops.
