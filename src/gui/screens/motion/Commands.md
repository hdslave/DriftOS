# AUTOMATION commands (UiCommand ids; the current scene / pattern, one undo step each)

- `motion.clearStep` — a = track 0–15, b = lock slot, c = step 0–127: removes that step's point (CLEAR STEP; a push on the zoomed lane's point).
- `motion.clear` — a = track, b = lock slot (or −1 for recorded-only), c = recorded lane index: removes the lane's step locks, its ADD PARAMETER entry, and any matching recorded motion lane in this pattern (CLEAR PARAMETER; v1 `clearMotion` with one slot). The screen toasts "MOTION CLEARED".
- `motion.confirmClearAll` — a = track, b = the lane count: asks the destructive message "CLEAR ALL MOTION" / "Clear the motion of N parameter(s) on track T, this pattern?" (CANCEL default / CLEAR) and, on CLEAR, clears automation slots, the added lanes, and every recorded motion lane of the track in this pattern. Changing the project, scene or pattern cancels the pending clear.
- `motion.addLane` — sent by the `motion.addParameter` popup (owned by the popups lane), a = track, b = lock slot: the domain sets the slot's bit in `MotionView::added` until a point is drawn; the screen selects the new lane.

Drawing, turning the lane knob and adding a point in zoom use `ParamSource::setLocks` with `LockEdit::automation` set. The editor gives a new mixer or insert point on a rest a PARAM trigger so it plays without a note. It keeps existing triggers, leaves unrelated dormant locks asleep and leaves the rhythm alone while GENERATE is active. The trigger and the point share one undo operation for the whole stroke. Clearing a lock preserves the trigger, as on other pages. MOTION RECORD writes `track.motionRec`.

Popup ids opened: `motion.addParameter` (grouped list of `MotionView::slots` without a lane, track groups and available insert knobs grouped by device slot; title ADD PARAMETER).

The graph, point counts and cursor use the playing pattern length, including the BAR MODE limit.
Pitches, velocity, length and strum belong to sequencer steps. Lane selection, counts and automation clears skip those fields.

The four visible rows combine step locks from `motion` (MotionView.h) with recorded curves from `motion.lanes` (MotionLanesView.h). A rotary push zooms a lockable lane or opens MOTION for a recorded-only lane.

## MOTION (`track.motionLanes`) and the M badges

MOTION RECORD lanes (`model::Track::motion`), not step locks; a = track 0–15, b = the lane's index in the track's lanes.
A plug-in parameter's lane (key: model/PluginMotion.h) is one of them, listed under the name the plug-in gives it.

- `motion.recordedLanes` — a = track: opens MOTION (the MOTION button).
- `motion.lanes.toggle` — a, b: the lane ON / OFF (kept, not played while OFF; one undo step).
- `motion.lanes.clear` — a, b (−1 = every lane of the track in the current pattern): asks the destructive message "CLEAR RECORDED MOTION" (CANCEL default / CLEAR) and, on CLEAR, removes them (one undo step).
- `motion.open` — a, b (−1 = the first row), c = SHIFT: an M badge's tap (a knob column, a HOME tile, a MIXER / OUTPUT SETTING strip). Without SHIFT it selects the track and opens MOTION on lane b; with SHIFT it is `motion.lanes.clear`.

MOTION RECORD writes `track.motionRec`. The badges read `ParamSource::motionLane` (columns, strips) and `TrackSummary::motion` (tiles).

View read: `motion.lanes` (MotionLanesView.h).
