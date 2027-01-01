# AUTOMATION commands (UiCommand ids; the current scene / pattern, one undo step each)

- `motion.clearStep` — a = track 0–15, b = lock slot, c = step 0–127: removes that step's point (CLEAR STEP; a push on the zoomed lane's point).
- `motion.clear` — a = track, b = lock slot (or −1 for recorded-only), c = recorded lane index: removes the lane's step locks, its ADD PARAMETER entry, and any matching recorded motion lane in this pattern (CLEAR PARAMETER; v1 `clearMotion` with one slot). The screen toasts "MOTION CLEARED".
- `motion.confirmClearAll` — a = track, b = the lane count: asks the destructive message "CLEAR ALL MOTION" / "Clear the motion of N parameter(s) on track T, this pattern?" (CANCEL default / CLEAR), with "This also clears N recorded take(s)." when it has any, and, on CLEAR, clears automation slots, the added lanes, and every recorded motion lane of the track in this pattern. Changing the project, scene or pattern cancels the pending clear.
- `motion.addLane` — sent by the `motion.addParameter` popup (owned by the popups lane), a = track, b = lock slot: the domain sets the slot's bit in `MotionView::added` until a point is drawn; the screen selects the new lane.

Drawing, turning the lane knob and adding a point in zoom use `ParamSource::setLocks` with `LockEdit::automation` set. The editor gives a new mixer or insert point on a rest a PARAM trigger so it plays without a note. It keeps existing triggers, leaves unrelated dormant locks asleep and leaves the rhythm alone while GENERATE is active. The trigger and the point share one undo operation for the whole stroke. Clearing a lock preserves the trigger, as on other pages. MOTION RECORD writes `track.motionRec`.

Popup ids opened: `motion.addParameter` (grouped list of `MotionView::slots` without a lane, track groups and available insert knobs grouped by device slot; title ADD PARAMETER).

The graph, point counts and cursor use the playing pattern length, including the BAR MODE limit.
Pitches, velocity, length and strum belong to sequencer steps. Lane selection, counts and automation clears skip those fields.

The grid shows up to four rows. Press the selector to focus a clip or edit a step-lock row. ADD PARAMETER can add a lock row for a control with a recording. The recording takes precedence until switched off.

## Motion clips in AUTOMATION (`track.motion`) and the M badges

MOTION RECORD lanes (`model::Track::motion`) appear beside plug-in clips. The grid and FOCUS share one step cursor and edit the original take. A draw or VALUE turn replaces the points within that step. CLEAR STEP removes them. Other steps retain their sub-step timing. One stroke is one undo operation.

For the commands below, a is the track (0–15) and b is the lane's index on that track.
A plug-in parameter's lane (key: model/PluginMotion.h) is one of them, listed under the name the plug-in gives it.

- `motion.recordedLanes` — a = track: opens AUTOMATION at the first recorded clip.
- `motion.lanes.toggle` — a, b: the lane ON / OFF (kept, not played while OFF; one undo step).
- `motion.lanes.clear` — a, b (−1 = every lane of the track in the current pattern): asks the destructive message "CLEAR RECORDED MOTION" (CANCEL default / CLEAR) and, on CLEAR, removes them (one undo step).
- `motion.open` — a, b (−1 = the first row), c = SHIFT: an M badge's tap (a knob column, a HOME tile, a MIXER / OUTPUT SETTING strip). It selects the track and opens AUTOMATION on the requested clip. With SHIFT it calls `motion.lanes.clear`.

MOTION RECORD writes `track.motionRec`. The badges read `ParamSource::motionLane` (columns, strips) and `TrackSummary::motion` (tiles).

View read: `motion.lanes` (MotionLanesView.h).
