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
- `seq.gen.print` writes the current cycle of track a as one independent undo step. The range is limited to the played loop and BAR MODE. Silenced triggers lose their locks. New notes on empty steps and voiced PARAM steps under PLAY or ADD become FULL triggers. They keep their own locks. BURST writes a RETRIGGER CNT lock only where one is absent. GENERATE stays on after writing. Turn it off to hear the steps alone.
- WRITE STEPS shows the first and last editable steps and the counts of added and cleared notes. The strip marks those changes with plus and minus signs. A hollow box with a dot indicates a stored PARAM trigger. OUT shows notes after probability, including velocity and repeats. When GENERATE is off, PREVIEW shows the proposed output and writing is disabled.
- Tap the arrows beside the rhythm name or turn SHIFT + knob 6 to change CELL. Preset rhythms show their fixed BODY hit count and length. The wheel shows the selected part, and RANDOM shows the BODY probability. RANDOM draws at each track grid point. HALF keeps the first, third and subsequent alternate BODY hits in each cell.

Dedicated GENERATE screen (`track.generate`, parent `track.sequence`):
- Entry / exit: tap `GENERATE` on the `STEP | GENERATE` switcher in `SEQUENCE` (or tap the knob strip tab), or press `SHIFT + STRIP HOLD` from any screen to toggle `track.generate` open and closed (`BACK` returns to `SEQUENCE` or the caller screen; tapping `STEP` or the strip tab returns to `SEQUENCE`).
- Knob strip: `HITS`, `LENGTH` (0 = LOOP), `ROTATE`, `PART` (BODY / ECHO / GHOST / HALF) | `WOGGLE`, `RATE`; SHIFT page: `SMOOTH`, `DISTURB`, `BURST`, `ROUTE` (PLAY / GATE / ADD), `SEED` (0 = LINK), `CELL` (EUCLID, the rhythms of model::kGenRhythms — SON, RUMBA, BOSSA, GAHU, SHIKO, SOUKOUS, BEMBE, FUME-FUME, TRESILLO, CINQUILLO, FOUR FLOOR, BACKBEAT, OFFBEAT, 3-3-3-3-4 — or RANDOM). `WRITE STEPS` (`seq.gen.print`) is the top bar's button, not a knob.
- Views read: `sequence` (SequenceView.h) and `generate` (GenerateView.h).

Target locks (columns 1–3 while targets exist) are written with `ParamSource::setLock(key, trackScope, step, value)`, step = the pattern step 1–128; v1 grouped one turn's writes into one undo step (the domain's to group).

View read: `sequence` (SequenceView.h): pattern length, the selected track's cells, the playing step (on the track's own loop when it has one), the track's loop, RATE and the pattern's RESET.

SHIFT page (SEQUENCE SHIFT): while SHIFT is held, the on-screen BAR buttons select bars 5–8; bars past the pattern length are disabled. The strip shows PROBABILITY on column 3 (`seq.probability`) and POLYMETER's RESET · RATE · LENGTH on columns 4–6 (screen columns `seq.reset`, `seq.rate`, `seq.loopLength`); LENGTH runs 1 to the steps left after the loop's first step. The grid dims the steps outside the selected track's loop.
