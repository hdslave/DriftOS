# SLICE commands (UiCommand ids; the current scene, one undo step each)

A cut that is added or removed, and a new grid, take the SLICE step locks of the scene's patterns with them, so they keep
playing the same audio under the new numbers.

A new grid (`slice.setCount`) is equal parts from slice 1's start; b = 1 is the whole sample. It replaces the cuts, pad
colors and slice sounds, so the popup names those there are and asks first. The same count over unmoved cuts changes
nothing.

A slice can have its own REVERSE, PITCH and LEVEL on top of the track's: REVERSE turns the track's around, PITCH adds to
it, LEVEL is a gain. They stay with their slice: a moved cut changes nothing, both halves of a cut slice keep them, and
joined slices keep the earlier one's. AUTO SLICE and ZERO SNAP keep them as they keep the pad color. New material starts
without any.

They play from pads, steps, REPEAT and `slice.play`, on top of the step's own locks, and a slice that sounds follows their
edits at once. As with the track's own controls, RESAMPLE has no PITCH, WAVE has no REVERSE, and in MASTER TEMPO and TWO
BAND a new REVERSE starts with the next hit. LEVEL also applies while AMP ENVELOPE is bypassed.

- `slice.cut` — a = track 0–15, b = frame: a cut there. The screen has snapped the frame (ZERO SNAP).
- `slice.delete` — a = track, b = point 1–63: JOIN, the slice joins the one before it. Slice 1 has none.
- `slice.place` — a = track, b = point, c = frame: a dragged START or END grip, let go. Its own undo step, whatever was moved just before. A touch on a grip that never went further than a tap drifts sends nothing.
- `slice.move` — as `slice.place` for the knobs: the turns of one second are one undo step. START sends it, and END for the next slice's point; point 0 is slice 1's start (0 … slice 2's start − 1). POSITION moves the screen's own green line and sends nothing.
- `slice.snapAll` — a = track: every cut onto the zero crossing nearest to it.
- `slice.auto` — a = track, b = SENSITIVITY 1–100 (0: the one used last, 50 at first): looks for the hits and proposes a cut at each in view `slice.auto`. Edits nothing. One scan runs at a time, on a worker; a SENSITIVITY set meanwhile is scanned next.
- `slice.autoApply` — the cuts shown become the track's. Refused when its cuts or its sample changed since.
- `slice.area` — a = track, b = 0–3: PADS, which 16 slices the pads play. Saved with the project, but no undo step.
- `slice.setColour` — a = track, b = slice, c = palette index (−1 for AUTO). PAD COLOR edits the selected slice.
- `slice.selectPad` — a = pad 0–15 in the current PADS bank. On DECK the same number selects a hot cue. A SLICE pad or on-screen cue pressed under held steps assigns it without jumping. A valid hit selects its slice, and the next FULL step entered on that track in SLICE pad mode plays it (every scene and track keeps its own until another project opens). Steps held at the hit take the slice at once, in one undo step: each becomes a FULL trigger with that SLICE lock and keeps its other settings, and letting go no longer toggles it. A pad without a slice leaves the held steps as they are. REC leaves out a hit struck for a held step and its REPEAT hits, however late they play. REC records the hit as usual when no held step can take it: the key is past the pattern's end, or the scene, pattern or track has changed under the hold (a toast then says to release the step first).
- `slice.setCount` — a = track, b = 1 … 64: GRID SLICE's choice (the popup has asked before discarding what would be lost).
- `slice.toPad` — a = track, b = slice, c = the pad (track 0–15) that gets a copy: the same pool sample played from the slice's region, with the source's pitch, direction and TIME STRETCH, as a one-shot. The slice's REVERSE and PITCH go into that track's PLAYBACK. Its AMP ENVELOPE VELOCITY becomes the source's with the LEVEL on top. Where that has no room (past full velocity, or a bypassed envelope), LEVEL is left out and the toast says "Set LEVEL on that track". 2000 MODE limits a track's PITCH to one octave, so a slice pitched further loses the rest in its copy. Refused on the source's own pad and on tracks that are no SAMPLE track.
- `slice.toPads` — a = track, b = first slice, c = first pad: one slice a pad from there up, passing over the pads `slice.toPad` refuses. Asks first when one of them has a sample.
- `slice.save` — a = track, b = slice: a WAV file of the slice in Samples, "<sample> slice 05.wav", as the track's own voice plays it: the track's TIME STRETCH, PITCH and REVERSE with the slice's own and its LEVEL, without envelope, effects or mixer. A WAVE track's slices are written without WAVE (its sound has no end). A slice that is only cut or reversed keeps the sample's own format; others are 32-bit float. The project does not change.
- `slice.saveAll` — a = track: the same for every slice, in a new folder "<sample> slices".
- `slice.process` — a = track, b = slice: OPEN IN CHOP, the track's file in CHOP's slice editor with its cuts and each slice's own sound, open on that slice.
- `slice.setReverse` — a = track, b = slice, c = 0 / 1.
- `slice.setPitch` — a = track, b = slice, c = cents, −2400 … 2400. The turns of one second on one slice are one undo step, as for `slice.setLevel`.
- `slice.setLevel` — a = track, b = slice, c = tenths of a dB, −600 … 120.
- `slice.resetSound` — a = track, b = slice: back to none of its own.
- `slice.soundToAll` — a = track, b = slice: every slice takes this one's REVERSE, PITCH and LEVEL.
- `slice.play` — a = the selected track, b = slice, c = 1 down / 0 up: plays the slice through the track's own voice as its SLICE pad does (stretch, envelope, effects, LOOP). REC never writes it. It is let go with the finger, and when a popup opens or the screen, scene or track changes. In ONE SHOT the slice plays to its end, except with LOOP or WAVE, which stop with the finger. `wave.audition` stays the plain preview.
- `wave.audition` — a = track, b = from, c = to (frames): that stretch once through the preview voice, from the sample in memory. Any wave screen.
- `wave.loop` — the same, going round until `wave.stop`.
- `wave.region` — a = track, b = from, c = to: moves the ends of the audition that sounds now. It plays on where it is while that is inside, else starts again at `from`. Nothing sounding: nothing starts.
- `wave.stop` — ends it.
- `wave.undo` / `wave.redo` — the project's last edit, named in a toast. The SP-16 has no UNDO key, so every wave screen draws one.

View `samples` names the track the audition plays (`auditionTrack`, `auditionLoop`); the feeds carry its frame (`auditionFrame`).

View `slices` carries each slice's own sound and, for a copy's destination, what the scene's sixteen pads play (`pads`).
View `slice.auto` (AutoSliceView): the cuts AUTO SLICE proposes, their sensitivity, and whether it still looks.

Value `wave.zeroSnap` (the app's track area, not saved): ZERO SNAP, one switch for every wave screen.

Popup ids opened (popups/SlicePopups): `slice.grid` (GRID SLICE: 1, 2, 4, 8, 16, 32, 64, current ✓, and SNAP CUTS TO ZERO); one tap chooses. When something would be lost it names it first: "Replace 3 moved cuts, 1 pad color and 4 slice sounds?". The current count asks too when a cut has moved; when only slice 1's start has, it divides again without asking. A question, or this list, answered after the scene or the project changed does nothing and says so. `slice.auto` (AUTO SLICE: the waveform with the proposed cuts, SENSITIVITY, APPLY).
