# LFO commands (UiCommand ids)

- `lfo.setDestination` selects an LFO target for a track in the current scene. Argument a is the track (0–15), b is the target ParamId (−1 for NONE), and c selects the first (0) or second (1) destination.

Popup ids opened: `lfo.destination` (grouped target list, current ✓, SHIFT + turn goes by the screenful and stops at each group), `lfo.shape` (the shapes with a 24 lpx glyph each, accent on the current row), `lfo.setting` (Mode, Trigger On, Random Start over lfo.triggerMode, lfo.triggerOn, lfo.randomSeeds).

Hold SHIFT on the LFO screen to turn encoder 4 for DESTINATION 2 and encoder 5 for DEPTH 2. The destination rail opens `lfo.destination2` while SHIFT is held.

On Sample tracks, both slots offer PLAYBACK START and LENGTH. Each note reads the current LFO value
when it starts and keeps that modulation while it plays. Depth scales to the whole sample or the
selected slice. Playback stays within those bounds and leaves the saved markers intact.

Both destination lists end with SEQUENCE on all track types, including MIDI and AS-1.
STEP PROB (`seq.probability`) adds the waveform times the signed depth to the effective chance.
STEP MUTE (`track.mute` as an LFO route) skips a trigger when the wave exceeds 1 minus the normalized
depth. Negative depth flips the wave. Zero depth disables the route. The mixer mute setting and step locks
keep their usual behavior. These destinations are exclusive to the LFO.
On PLAY or a scene change, earlier LFO locks cannot mute the first step of the new run.
Synced and free-rate step routes follow the exact MIDI Start or count-in edge.

On a parameter page, hold SHIFT and tap the linked parameter while the LFO or AT quick controls are selected
to remove that source's link. The parameter's value and other modulation sources stay in place. UNDO restores the link.

SETTING also opens ENV DEST and AT DEST on audio tracks. Their pickers send c = 2 and c = 3, respectively.
MIDI and AS-1 tracks use the AT MODE setting for live pad pressure.
