# Review request: feat/piano-roll (DO NOT MERGE before review)

Status: **awaiting an independent agent review.** Another agent must review this branch
before it merges to `main`. Delete this file when the review passes (before merge).

Branch: `feat/piano-roll` — the SEQUENCE piano roll for note tracks (MIDI / AS-1 / PLUGIN),
ported from opensp's v0.5 roll as a STEP | ROLL toggle. Notes derive from the steps'
triggers and NOTE locks (no model / engine / file-format change); edits map back to
locks and triggers, one undo step each. Details: `src/gui/screens/sequence/Commands.md`
(ROLL section) and the commit message.

## What the review must cover

1. **Correctness of the derive** (`src/domain/NoteSteps.*`): does every step read exactly
   as `engine/midi_rt/MidiOutGen.cpp` sends it (root, NOTE2–4 offsets incl. OFF = 0,
   AS-1 mono, MidiVelocity 0 silent, PARAM silent, range/dup rules, velocity and gate
   precedence)? Check against the engine, not against the port's comments.
2. **Edits** (`domain::moveStep/addStepNote/removeStepNote`, the `seq.roll*` commands):
   one undo step each, stale-view guards hold, no way to strand a lock or a trigger.
3. **The two opensp departures** (both deliberate, both commented at the site):
   - `PianoRollModel::noteAt` reads the band *below* the pitch line (opensp reads above;
     its taps hit a semitone high). Verify the band math against the bar drawing.
   - the selection ring is a direct stroke, not `draw::focusRing` (the Classic cursor
     skips thin rows, so the ring was invisible in the default theme).
4. **Strip binding** (`kRollStrip` + `contextualStrip`): the shell caches strip specs, so
   ROLL flips the strip source to rebind LENGTH / NOTE. Confirm the mirrored keys match
   `registerSequence`'s strip and the SHIFT page still binds in both modes.
5. **Frame/turn view-read budget**: STEP-mode behaviour unchanged (a frame reads one grid,
   an encoder turn none — `test_generative.cpp` guards this); the roll paths read no views
   except NOTE / SHIFT / NOTE-column handling in roll mode.
6. **Tests**: `tests/unit/domain/test_note_steps.cpp` (derive + edits + undo) and
   `tests/snapshot/test_track_sequence_roll.cpp` (render, select, step-key walk, pan,
   refit, MOTION lane, pick regression). Re-run `freesp16/host/quick-tests.sh` from the
   workspace root; re-render the roll and look at it (the suite has no golden for it).

## Already verified by the author

- `quick-tests.sh` green (244 cases), all four `tools/lint/*.py` clean,
  `scripts/unit-build.sh` links with glibc ≤ 2.13, Classic-theme render eyeballed.
- clang-format-18 disagrees with the repo's own style on untouched files too, so it was
  intentionally not applied; new code matches surrounding style.
