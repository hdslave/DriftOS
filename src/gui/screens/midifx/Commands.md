# MIDI FX commands (UiCommand ids)

Every command works on the UI's selection: the selected track, the current scene and the current pattern. The view
`midiFx.slots` (MidiFxView.h) shows the result.

- `midiFx.select` — a = slot 0–2: the slot the page and its strip edit (a session value, not saved).
- `midiFx.setType` — a = slot 0–2, b = effect (params::midifx::Type, 0 = NONE): the slot's effect with its default values and BYPASS off; one undo step. Refused on a track type that takes no MIDI FX.
- `midiFx.setValue` — a = slot 0–2, b = value index 0–11 (params::midifx), c = the value (clamped to its range): one undo step; turns of one slot coalesce.
- `midiFx.toggleBypass` — a = slot 0–2: flips the slot's bypass (an empty slot has none); one undo step.
- `midiFx.togglePatternOff` — no arguments: flips the current pattern's MIDI FX OFF for the track (its steps play dry); one undo step. The flag travels with the pattern's column (track copy with its sequence, swap).
- `midiFx.freeze` — a = 0 the next empty pattern of the scene, 1 the current pattern itself: FREEZE TO PATTERN (domain/MidiFxFreeze.h), one undo step. False when refused; the view's `freeze.why` says why and `freeze.noEmptyPattern` marks the case where replacing the current pattern is offered. On success `freeze.lines` is the report and `freeze.target` the pattern written.

After a freeze into another pattern the page sends `scene.queue` (a = scene, b = the target); the report's UNDO sends `edit.undo` and `scene.queue` back to the source.

Popups opened: SELECT FX (a list: NONE, then 17 effects, swipe to scroll or turn the selector; its choice sends `midiFx.setType`), the FREEZE TO PATTERN report (UNDO / OK), its refusal (OK) and the REPLACE question (CANCEL / REPLACE).

The strip's keys `midiFx.<slot>.<value>` (1-based) are the page's own (MidiFxKnobs.h), not parameters: a turn sends `midiFx.setValue`.
