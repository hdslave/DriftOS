# MIDI NOTE / CC1 / CC2 commands

NOTE and CC edits write the selected track's parameters through the ParamSource. Pressing a NOTE key also sends `note.audition` with a = packed track scope, b = MIDI pitch, c = velocity. A zero velocity releases the touchscreen voice. With step keys held on a PLUGIN or EXTERNAL MIDI track a NOTE key goes to the held steps instead, as locks of `midi.note` (SHIFT: of the first free `midi.note2` to `midi.note8`). The overview can be dragged to browse pitches before choosing one.

CC1 and CC2 open the named CC picker through MIDI CONTROLLER and CC NUMBER. CC rows edit their number parameter from 0 to 127. Pitch bend and aftertouch have fixed addresses. The XY pad uses the same picker with OFF and CC 0 through 119. Both lists support a ten-place SHIFT turn, swiping and scrollbar dragging.

The popups TRACK MENU's MIDI cards open (SELECT CH `track.midiChannel`, BANK SELECT `midi.bankSelect`, PROG CHANGE `midi.progChange`) are the popup stack's (v1 registered them in this file).

## Chord Mode

The `track.chords` screen reads `chords` (ChordView). The `chords.edit` command carries a ChordAction in a,
a key, step, pad or column index in b and detents or pad velocity in c. Keys are absolute MIDI notes. Steps are
zero-based within the pattern. The track area owns drafts, the clipboard and user banks. Write and Default go
through the command bus. Previews travel through the engine bridge without recording or editing the document.
Pad uses a positive velocity for a physical press and zero for touch. Release identifies the pad in b or uses
−1 for touch. The hardware command `chords.pad` carries the pad index, source and velocity (zero on release).
The surface reads `chords.locked` to capture pads on other screens. MenuTurn adjusts the NOTE card's six
controls, with zero detents on the first column toggling Chord Lock. AutoBuild toggles automatic page selection for filled steps in this session.

## External MIDI XY

The MIDI XY tile below the mixer opens `track.midiXy`. The page sends `midi.xy` with the packed track scope in a and two 7-bit positions in b and c. A negative a releases the pad. The page also releases it before leaving, changing tracks or opening a popup. The audio thread applies axis reversal and uses the track’s current output channel.

The controls write `midi.out.channel`, `midi.out.padX`, `midi.out.padY`, `midi.out.padTouch` and `midi.out.padInvert` through the project settings store, scoped by zero-based track number. The shared XY FX pad retains its own output mapping.
