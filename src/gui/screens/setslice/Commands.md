# CHOP commands on a track (UiCommand ids; the current scene, one undo step each)

A cut that is added or removed takes the SLICE step locks of the scene's patterns with it, so they keep playing the same
audio under the new numbers.

- `slice.cut` — a = track 0–15, b = frame: a cut there. The screen has snapped the frame (ZERO SNAP).
- `slice.delete` — a = track, b = point 1–63: DELETE SLICE, the slice joins the one before it. Slice 1 has none.
- `slice.place` — a = track, b = point, c = frame: a dragged line, let go. Its own undo step, whatever was moved just before.
- `slice.move` — as `slice.place` for the knobs: the turns of one second are one undo step. START sends it, and END for the next slice's point; point 0 is slice 1's start (0 … slice 2's start − 1). POSITION moves the screen's own bar and sends nothing.
- `slice.snapAll` — a = track: every cut onto the zero crossing nearest to it.
- `slice.auto` — a = track: AUTO SLICE, transients at a chosen sensitivity, confirmed before they replace the cuts.
- `slice.area` — a = track, b = AREA 0–3: which 16 slices the pads play.
- `slice.setColour` — a = track, b = slice, c = palette index (−1 for AUTO). PAD COLOR edits the selected slice.
- `slice.selectPad` — a = pad 0–15 in the current AREA. A valid hit selects its slice, and the next FULL step entered on that track in SLICE pad mode plays it (every scene and track keeps its own until another project opens). Steps held at the hit take the slice at once, in one undo step: each becomes a FULL trigger with that SLICE lock and keeps its other settings, and letting go no longer toggles it. A pad without a slice leaves the held steps as they are. REC leaves out a hit struck for a held step and its REPEAT hits, however late they play. REC records the hit as usual when no held step can take it: the key is past the pattern's end, or the scene, pattern or track has changed under the hold (a toast then says to release the step first).
- `slice.setCount` — a = track, b = 2 … 64: GRID SLICE's choice (the popup has asked before discarding edited points).
- `slice.toPad` — a = track, b = slice, c = the pad (track 0–15) that gets it: the same pool sample played from the slice's region, with the source's pitch, direction and TIME STRETCH, as a one-shot. Refused on the source's own pad and on tracks that are no SAMPLE track.
- `slice.toPads` — a = track, b = first slice, c = first pad: one slice a pad from there up, passing over the pads `slice.toPad` refuses. Asks first.
- `slice.process` — a = track: its file in CHOP's slice editor with these cuts (pitch, stretch, reverse, export).
- `wave.audition` — a = track, b = from, c = to (frames): that stretch once through the preview voice, from the sample in memory. Any wave screen.
- `wave.loop` — the same, going round until `wave.stop`.
- `wave.region` — a = track, b = from, c = to: moves the ends of the audition that sounds now. It plays on where it is while that is inside, else starts again at `from`. Nothing sounding: nothing starts.
- `wave.stop` — ends it.
- `wave.undo` / `wave.redo` — the project's last edit, named in a toast. The SP-16 has no UNDO key, so every wave screen draws one.

View `samples` names the track the audition plays (`auditionTrack`, `auditionLoop`); the feeds carry its frame (`auditionFrame`).

Value `wave.zeroSnap` (the app's track area, not saved): ZERO SNAP, one switch for every wave screen.

Popup ids opened: `slice.grid` (GRID SLICE: 2, 4, 8, 16, 32, 64; current ✓; "Reset N moved slice points?" before edited points are discarded, also by the current count).
