# LFO commands (UiCommand ids)

- `lfo.setDestination` selects an LFO target for a track in the current scene. Argument a is the track (0–15), b is the target ParamId (−1 for NONE), and c selects the first (0) or second (1) destination.

Popup ids opened: `lfo.destination` (grouped target list, current ✓, SHIFT + turn jumps by group), `lfo.shape` (the shapes with a 24 lpx glyph each, accent on the current row), `lfo.setting` (Mode, Trigger On, Random Start over lfo.triggerMode, lfo.triggerOn, lfo.randomSeeds).

Hold SHIFT on the LFO screen to turn encoder 4 for DESTINATION 2 and encoder 5 for DEPTH 2. The destination rail opens `lfo.destination2` while SHIFT is held.

SETTING also opens ENV DEST and AT DEST on audio tracks. Their pickers send c = 2 and c = 3, respectively.
MIDI and AS-1 tracks use the AT MODE setting for live pad pressure.
