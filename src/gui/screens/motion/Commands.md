# MOTION commands (UiCommand ids; the current scene / pattern, one undo step each)

- `motion.clearStep` — a = track 0–15, b = lock slot, c = step 0–127: removes that step's point (CLEAR STEP; a push on the zoomed lane's point).
- `motion.clear` — a = track, b = lock slot: removes the lane's every point and its ADD PARAMETER entry (CLEAR PARAMETER; v1 `clearMotion` with one slot). The screen toasts "MOTION CLEARED".
- `motion.confirmClearAll` — a = track, b = the lane count: asks the destructive message "CLEAR ALL MOTION" / "Clear the motion of N parameter(s) on track T, this pattern?" (CANCEL default / CLEAR) and, on CLEAR, clears every slot and the added lanes.
- `motion.addLane` — sent by the `motion.addParameter` popup (owned by the popups lane), a = track, b = lock slot: the domain sets the slot's bit in `MotionView::added` until a point is drawn; the screen selects the new lane.

Points are written with `ParamSource::setLock(key, trackScope, step 1–128, value)` (drawing, the strip's lane column, a push on an empty zoomed step); v1's `editMotion` coalesced one stroke into one undo step (the domain's to group). MOTION RECORD writes `track.motionRec`.

Popup ids opened: `motion.addParameter` (grouped list of `MotionView::slots` without a lane, track groups then FX1 / FX2; title ADD PARAMETER).

View read: `motion` (MotionView.h).

## RECORDED MOTION (`track.motionLanes`) and the M badges

MOTION RECORD lanes (`model::Track::motion`), not step locks; a = track 0–15, b = the lane's index in the track's lanes.

- `motion.recordedLanes` — a = track: opens RECORDED MOTION (the RECORDED LANES button).
- `motion.lanes.toggle` — a, b: the lane ON / OFF (kept, not played while OFF; one undo step).
- `motion.lanes.clear` — a, b (−1 = every lane of the track in the current pattern): asks the destructive message "CLEAR RECORDED MOTION" (CANCEL default / CLEAR) and, on CLEAR, removes them (one undo step).
- `motion.open` — a, b (−1 = the first row), c = SHIFT: an M badge's tap (a knob column, a HOME tile, a MIXER / OUTPUT SETTING strip). Without SHIFT it selects the track and opens RECORDED MOTION on lane b; with SHIFT it is `motion.lanes.clear`.

MOTION RECORD writes `track.motionRec`. The badges read `ParamSource::motionLane` (columns, strips) and `TrackSummary::motion` (tiles).

View read: `motion.lanes` (MotionLanesView.h).
