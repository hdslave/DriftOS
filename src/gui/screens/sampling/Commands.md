# SAMPLING/EDIT and LIVE SAMPLING commands

v1 called the sampler directly (`m5::SamplingHost`). In v2 the screens send `UiCommand`s, and the app's sampling
session answers them. It publishes what the screens read in view `"sampling"` (`SamplingView.h`): the capture hub,
the unsaved takes, the live take, the transport and the session values. Tracks and scenes are 0-based. When the
session refuses a REC or an arm (for example, no memory for the capture ring), it shows its own toast.

| id | a | b | c | what |
|---|---|---|---|---|
| `sampling.screen` | 1 open / 0 closed | | | SAMPLING/EDIT opened or closed: `sampling.screenOpen` (SMP-008: scene switching blocked, MIDI remote selection ignored) and the input monitor (`routing.monitor`, MIX-050) follow it, the monitor only while SOURCE is an input: with RESAMPLE or a track it is off. A take waits or records on when the screen closes, and a RESAMPLE take keeps the input monitor off until it ends (LIVE SAMPLING's INPUT MONITOR too), so the input is not in it |
| `sampling.record` | track | scene | | REC: standby on that track (the ring is allocated on first use). One take at a time: refused with a toast (`Track 4 is recording. Stop it first`) until the last one ends, and without one in the frame between its end and its file. The session shows the take on every screen (`UiState::take`: the status row's chip, which opens it so that BACK returns to the page and track left, and the tile's RECORDING / ARMED badge). It lands on this track and scene, with a toast when SAMPLING/EDIT does not show them (`Take finished on track 4`) |
| `sampling.stop` | track | scene | | REC again: stop the take and keep it, or leave standby, whatever track and scene are named |
| `sampling.drop` | track | scene | | the take is thrown away (standby or recording) and its part file deleted. DROP THE TAKE sends it with the take's own scene, which may not be the one shown |
| `sampling.discard` | track | scene | | DISCARD restores the previous sample and slices. It keeps a recording that changed on disk, is used on another pad, or may have been included in a save or recovery copy (SMP-010). |
| `sampling.keep` | track | scene | | SAVE… asks for a name for the full recording in `Recordings/`. Keeping the suggestion saves immediately. A new name goes through the FILES reference check. Cancel leaves the take unsaved |
| `sampling.normalize` / `sampling.fadeIn` / `sampling.fadeOut` | track | scene | | EDIT: the selection brought to full scale / faded in / out; the whole sample is written to `Recordings/` as a new file and the track plays it with its PLAYBACK region kept (undoable) |
| `sampling.normalizeWhole` | track | scene | | Normalize every frame to a new copy and keep the track's region. |
| `sampling.zeroSnap` | track | scene | | SNAP ENDS TO ZERO: the selection's ends on the zero crossings nearest to them |
| `sampling.silence` | track | scene | | EDIT: the selection at zero, its edges blended over up to 2 ms; a new file like `sampling.fadeIn` |
| `sampling.toPad` | track | scene | pad | SELECTION TO PAD: the selection on track `pad`, sharing this sample (as `slice.toPad`, with the pad's own VELOCITY) |
| `sampling.paulStretch` | track | scene | | Stretch the selection into a new named WAV at 1–16× duration. RENDER shows the length and size before saving. The track loads the whole copy with its loop, slice points and region locks scaled in one undo step. Playback stretch switches off. The known source tempo scales down so the bar count stays the same. |
| `sampling.trim` | track | scene | | Copy the selection to `Recordings/`, then assign it with rebased slice points and region locks as one undo step. |
| `sampling.saveSelection.<name>` | track | scene | 1 = SAVE & REPLACE | SAVE SELECTION: the selection written to `Samples/Saved/<project>/<name>.wav` in the library (the name rides on the id: UiCommand carries no text); SAVE & REPLACE also loads it onto the track |
| `sampling.saveRecording.<name>` | track | scene | 1 = SAVE & REPLACE | The SAVE CHANGES button opens SAVE RECORDING for a temporary take. The take’s own name keeps the file already in `Recordings/`. A new name writes a copy there, and SAVE & REPLACE assigns that copy in one undo step, preserving playback and slices. |
| `sampling.set` | setting (`SamplingSetting`) | value | | a session value changed (SOURCE, REC THRESHOLD, REC LENGTH, REC QUANTIZE, live TRACK, REC LENGTH, REC START, LOOP AFTER REC, NUDGE, RETRO, INPUT MONITOR). These have no catalogue row; the session keeps them and mirrors them in `SamplingView::settings`. INPUT MONITOR (`live.monitor`, OFF first as on the stock unit) switches the input monitor while LIVE SAMPLING is open. SOURCE is refused with a toast while a SAMPLING/EDIT take waits or records |
| `live.screen` | 1 open / 0 closed | | | LIVE SAMPLING opened or closed: `live.mode` (the live sampler listens) follows it, and the input monitor is on while it is open and INPUT MONITOR is ON. While it is open the monitor (the engine's SOURCE) is the screen's track's input (`live.source`); once closed it is SAMPLING/EDIT's again |
| `live.source` | track | source code | | a track's SOURCE for its live takes (`model/InputCodes.h`: 0 LINE IN, 1 LINE IN L, 2 LINE IN R, 3 RESAMPLE, 4 … USB pairs and channels, 52 + t track t + 1's output after its FX and fader: that track alone while the song plays, silence while it is muted). A session value per track (not saved), LINE IN first. A mono input's take is one channel (`FinishedTake::channels` 1, `side` its ring channel). Refused while the track's take is armed, records or overdubs |
| `live.arm` | scene | track | 1 = a pad | REC (c = 0), or the pad of an empty SAMPLE track (c = 1, in PLAY or TRACK mode). Forward takes read REC START when armed. FOLLOW PATTERN retains PATTERN QUANTIZE and the stopped-pad shortcut. FREE starts at once, and BEAT, BAR and numbered bars wait for their boundary in playback. RETRO keeps its existing completed windows. |
| `live.disarm` | scene | track | | REC again, or the armed track's pad: disarm that track; while its forward take records, end it on the next PATTERN QUANTIZE boundary (`LiveLaneStatus::liveStopping` until then: the tile blinks, STOPPING without a bar), or at REC LENGTH when that comes first; at once while stopped or with PATTERN QUANTIZE OFF (the shorter take is kept, named by its beats, and built a beat later). A RETRO take retains its chosen window. Other tracks' takes go on |
| `live.nudge` | frames | track + 1 (0 = the newest live take) | | NUDGE moves the track's loop and its saved pad region together (SMP-024); each track keeps its own. Each direct position is one undo step. Knob ticks coalesce during a turn. The WAV retains one beat of edit margin on each side. LOOP AFTER REC is canceled outside the take’s scene |
| `live.unload` | scene | track | | the newest live take leaves its track, whatever scene and track are named (undoable, SMP-025) |
| `live.unloadTrack` | scene | track | | LIVE SAMPLING's UNLOAD (the stock unit's: at once): the live take's own track as `live.unload` (the sample from before the take comes back); another track's sample leaves it, its playback settings kept, with any unsaved take there. Undoable. Refused while a take is on its way to the track |
| `live.save` | | | | the newest live take is already in `<library>/Recordings` (every take is written there); clears UNSAVED TAKE. The session toasts `Saved to Recordings/` or the failure |
| `live.saveTrack` | scene | track | | LIVE SAMPLING's SAVE (the stock unit's: at once, no name asked): the track's unsaved take, live or SAMPLING/EDIT's, stays as it is in `<library>/Recordings` |
| `live.rename` | track + 1 (0 = the newest live take) | | | RENAME in the waveform view names the track’s current take and updates its references with the recording and tempo file. |
| `live.saveAll` | | | | the waveform view's SAVE ALL LIVE TAKES keeps every decoded unsaved live take still assigned to its track across all scenes. OPEN, CREATE NEW and the exit to the boot menu do not wait for it: the takes' files are in `Recordings/` already. They wait for a take that is armed, recording, finishing or being read onto its track, and IMPORT SCENE for a take in the scene it replaces. SAMPLING/EDIT keeps its own save and discard controls. |
| `live.normalize` | track + 1 (0 = the newest live take) | | | the waveform view's NORMALIZE asks for a name, writes a peak-normalized copy of the track's live take on a worker and assigns it to the take’s track, preserving its playback region. |
| `live.overdub` / `live.undoLayer` | track + 1 (0 = the newest live take) | | | the waveform view's OVERDUB (a pass of the track's input mixed into its looping take; again: CANCEL OVERDUB) and UNDO LAYER. One OVERDUB at a time; refused from RESAMPLE and from the take's own track (either would record the playing loop again), for a source of another pair than takes in flight and while a SAMPLING/EDIT take waits or records |

`sampling.select` (a = track, b = start, c = end, frames) sets SELECTION START and SELECTION END. The selection is the
screen's own state (`SamplingView::selection`), as on the stock unit: the whole sample when the screen opens or another
sound is loaded, kept by an edit that keeps the length, not saved, and no edit of the project. What the pads play stays
PLAYBACK's. It refuses frames outside the sample.

`sampling.usePlayback` (a = track, b = scene): PAD PLAYS SELECTION, the track's `playback.start`, `playback.loopStart` and
`playback.length` from the selection, one undo step.

`sampling.bars` (a = track, b = thousandths) and `sampling.bpm` (a = track, b = hundredths): the selection's BAR and BPM. The
one set last is held and the other follows the length. A file without a tempo starts with the guess TIME STRETCH makes,
BAR held. Setting either writes the resulting source tempo (20–300 BPM) to this track in the project and enables
tempo following. Moving START or END alone does not change playback. `sampling.autoBpm` (a = track) clears the override.
File edits keep writing known tempo to the new file's `.dat` sidecar.

## Popups (by id; another lane draws them)

- `sampling.editList`: the EDIT panel (UID-781, popups/SampleEditPanel): BAR and BPM, then the edits above, SLICE, SELECTION
  TO PAD and SAVE SELECTION as keys. One tap runs an edit and closes the panel.
  SAVE SAMPLE starts with the current sample name. The pad keeps the chosen name. If the WAV name is taken,
  the new file gets a number without changing the next suggestion.
  In AUTO TRIM set the threshold, choose SCAN, then confirm the range and name the copy.
  CANCEL stops a render before publication. The original stays available. Rename saved files later in FILES.
- `sampling.saveSelection`: SAVE SELECTION (UID-780, SMP-009): `Save selection as:` with the next recording name from `sampling.saveName` (queried on open), then
  CANCEL · SAVE & REPLACE (primary) · SAVE.
- `sampling.discard`: `Unsaved recording`, `Discard the recording?`, CANCEL / DISCARD / SAVE… (UID-784). The screen's
  LeaveGuard opens it when the selected track plays an unsaved take. SAVE… runs `sampling.keep` for the full
  recording. EDIT › SAVE SELECTION exports only the selection. On a saved sample, SAVE CHANGES opens SAVE SELECTION directly. After SAVE or DISCARD, the next BACK or HOME
  leaves the screen.

- `sampling.saveRecording`: SAVE CHANGES on a temporary take proposes the take's own name. SAVE & REPLACE loads a named copy onto the
  track, and SAVE writes the copy while leaving the track on its original file.
