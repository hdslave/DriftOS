# SAMPLING/EDIT and LIVE SAMPLING commands

v1 called the sampler directly (`m5::SamplingHost`). In v2 the screens send `UiCommand`s, and the app's sampling
session answers them. It publishes what the screens read in view `"sampling"` (`SamplingView.h`): the capture hub,
the unsaved takes, the live take, the transport and the session values. Tracks and scenes are 0-based. When the
session refuses a REC or an arm (for example, no memory for the capture ring), it shows its own toast.

| id | a | b | c | what |
|---|---|---|---|---|
| `sampling.screen` | 1 open / 0 closed | | | SAMPLING/EDIT opened or closed: `sampling.screenOpen` (SMP-008: scene switching blocked, MIDI remote selection ignored) and the input monitor (`routing.monitor`, MIX-050) follow it |
| `sampling.record` | track | scene | | REC, or a pad hit: standby on that track (the ring is allocated on first use) |
| `sampling.stop` | track | scene | | REC again: stop the take and keep it, or leave standby. Also sent when the screen closes during a take |
| `sampling.drop` | track | scene | | the take's own pad again: the take is thrown away (standby or recording) and its part file deleted |
| `sampling.discard` | track | scene | | sent by the `sampling.discard` popup's DISCARD: the unsaved take is thrown away and the replaced sample comes back (SMP-010) |
| `sampling.keep` | track | scene | | sent by the `sampling.discard` popup's SAVE…: the take (already written to `Recordings/`) stays on the track and is no longer unsaved |
| `sampling.normalize` / `sampling.fadeIn` / `sampling.fadeOut` | track | scene | | EDIT: the selection (START … START + LENGTH) brought to full scale / faded in / out; the whole sample is written to `Recordings/` as a new file and the track plays it with its region kept (undoable) |
| `sampling.normalizeWhole` | track | scene | | Normalize every frame to a new copy and keep the track's region. |
| `sampling.zeroSnap` | track | scene | | Move START, LOOP START and the selection end to nearby zero crossings. |
| `sampling.trim` | track | scene | | Copy the selection to `Recordings/`, then assign it with rebased slice points and region locks as one undo step. |
| `sampling.saveSelection.<name>` | track | scene | 1 = SAVE & REPLACE | SAVE SELECTION: the selection written to `Recordings/<name>.wav` (the name rides on the id: UiCommand carries no text); SAVE & REPLACE also loads it onto the track |
| `sampling.set` | setting (`SamplingSetting`) | value | | a session value changed (SOURCE, REC THRESHOLD, REC LENGTH, REC QUANTIZE, live TRACK, REC LENGTH, LOOP AFTER REC, NUDGE, RETRO). These have no catalogue row; the session keeps them and mirrors them in `SamplingView::settings` |
| `live.screen` | 1 open / 0 closed | | | LIVE SAMPLING opened or closed: `live.mode` (the live sampler listens) and the input monitor follow it |
| `live.arm` | scene | track | | REC: arm the track; recording starts at the next pattern-quantize boundary (SMP-022). With RETRO on, the take is the REC LENGTH that ends at that boundary, so most or all of it has played already; it is complete at the boundary and built a beat later (its trailing margin). Every live take is built a beat after its window ends, from the status's own record of it (`CaptureStatus::readFinished`: the last four finished takes, one slot each, with the source's channel count when it finished), so REC again in that beat arms the next take and the finished one is still built, and takes that finish between two frames are all built, oldest first. The armed track's slot stays held until the engine echoes that arm (`CaptureStatus::liveArmAck`, taken or refused) or its state shows it; an arm the engine's message queue has no room for is refused and holds nothing. RETRO on with LIVE SAMPLING open starts the capture ring at once so those bars are in it; the part of a window from before the ring started or before the latest SOURCE change is silence. A change during the trailing beat silences the rest of that margin. SOURCE is fixed while a RETRO take is armed, a take records, or an overdub is armed or recording; a SOURCE the engine is sent meanwhile applies when that ends. The engine publishes the next take's window every block (`CaptureStatus::liveNextAt` / `liveNextLength`), and the ring view draws it there, so it follows PATTERN QUANTIZE and the pattern's length; a boundary takes the sequencer frame (`seq::frameAt`), or the actual queued switch frame. Playback cannot start earlier than the transport edge, including MIDI Continue. REC LENGTH 8 BARS is 32 beats. Quantized RETRO uses the frames of both grid points in the current uninterrupted transport run, retaining up to 64 tempo anchors. It halves an overlong selection until it fits in 64 seconds. OFF, unavailable timing history, and clock steering use the nominal duration at the ending tempo. A project change invalidates the ring history and silences residual input latency. A forward take that starts at a switch that sets a tempo (SCENE BPM, an arrangement row's) lasts its bars at that tempo, and the window drawn for a take armed for a queued SCENE BPM switch shows it. A STOP that cuts loops (STOP BUTTON) and the PLAY key's pause send a LOOP AFTER REC loop back to wait for a boundary; once playing it starts again on the first one. One that played on (a STOP that cut no loops, a MIDI Stop's pause, a restart) starts again there on PLAY, in time with the bars. A take lands on its track as a looped sample with TIME STRETCH on (the track's own mode, else MASTER TEMPO, as the stock unit gives a LOOP sample) and its tempo in a stock `.wav.dat` sidecar beside the recording (its NORMALIZE and OVERDUB versions too). The loop plays as recorded at the take's tempo (the stored one: a followed clock's estimate moves, so there it plays stretched). When the bars' tempo moves away from it or back, the loop plays on to its next pass in the bars (where it started plus whole loops, so its phrase stays put) and starts again there, without a STRETCH lock (the track's TIME STRETCH plays it at that tempo) or with one; an OVERDUB it was capturing ends there. A stretched loop follows later changes through TIME STRETCH with no new note, takes no OVERDUB (`CaptureStatus::liveStretched`), and a replacement at its wrap waits for that pass in the bars. The view's bars run at the tempo the BPM readout shows (a followed source's, else the stored one); the window's place and length are the engine's frames |
| `live.disarm` | scene | track | | REC again: disarm; while a take records, end it there (the shorter take is kept and built a beat later) |
| `live.nudge` | frames | | | NUDGE moves the loop and the saved pad region together (SMP-024). The WAV retains one beat of edit margin on each side. LOOP AFTER REC is canceled outside the take’s scene |
| `live.unload` | scene | track | | UNLOAD: the live take leaves the track (undoable, SMP-025) |
| `live.save` | | | | SAVE: the live take is already in `<library>/Recordings` (every take is written there); SAVE clears UNSAVED TAKE. The session toasts `Saved to Recordings/` or the failure |
| `live.saveAll` | | | | LAST TAKE → SAVE ALL LIVE TAKES keeps every decoded unsaved live take still assigned to its track across all scenes. OPEN and CREATE NEW wait until every live take has been resolved. SAMPLING/EDIT keeps its own save and discard controls. |
| `live.normalize` | | | | LAST TAKE → NORMALIZE writes a peak-normalized copy on a worker and assigns it to the take’s track, preserving its playback region. |

SELECTION START and SELECTION END are written straight to the track's `playback.start`, `playback.loopStart` and
`playback.length` through the ParamSource, as v1 did.

## Popups (by id; another lane draws them)

- `sampling.editList`: the EDIT list (UID-781). BAR and BPM follow each other (REN-021); then SAVE SELECTION ›,
  NORMALIZE ›, FADE IN › and FADE OUT ›, applied to the selected track's selection.
- `sampling.saveSelection`: SAVE SELECTION (UID-780, SMP-009): `Save selection as:` with the proposed name, then
  CANCEL · SAVE & REPLACE (primary) · SAVE.
- `sampling.discard`: `Unsaved recording`, `Discard the recording?`, CANCEL / DISCARD / SAVE… (UID-784). The screen's
  LeaveGuard opens it when the selected track plays an unsaved take. DISCARD discards the take and SAVE… opens
  `sampling.saveSelection`. Unlike v1, the popup does not navigate on: once the take is gone, the next BACK or HOME
  leaves the screen.
