# TRACK MENU commands (UiCommand ids)

- The DEVICE CHAIN spans the former FX1–3 cards. Swipe to scroll, tap a device to open `track.rack`, or drag its grip to another position. A drop inside the panel sends `fx.placeDevice` once with the stable source and destination addresses. Dropping outside cancels the move.
- The selector steps through the chain's places (each device, then the place to add one) and puts the device under it on the six knobs. A push opens `track.rack` on that place, as a tap does.
- `fx.toggleBypass` takes the device address, zero-based scene and track. SHIFT + tap on a populated device, or in the gap to its right, sends it; one that lands beside the devices does nothing. In BYPASS mode, a regular tap or selector push sends it as well.
- The GENERATE card beside SEQUENCE opens `track.generate` in one tap and shows whether the track generates its hits, and from which rhythm. With the card focused the knobs are GENERATE, KIT STYLE, GROOVE, FUNKY ROLL, WOGGLE and ROUTE. It is held while the track is frozen, and a THRU track has none.
- `plugin.freeze` takes the zero-based scene, track and pattern. The `plugin.freeze` view supplies the button state.
  FREEZE starts the instrument render, CANCEL stops a pending render and UNFREEZE restores the live instrument.
  DETACH retries a missing recording before returning to the live instrument. See
  [FREEZE requirements](../../../../README.md#freeze-a-plug-in-track).
- `midiFx.toggleBypass` — a = MIDI FX slot 0–2: flips the slot's bypass on the selected track in the current scene (BYPASS mode tap on a MIDI FX tile; nothing for an empty slot).
- `midiFx.select` — a = MIDI FX slot 0–2: the slot the MIDI FX page edits; sent by the second tap (or a push) on a MIDI FX tile before it opens `track.midiFx`.

## MIDI routing and capture

**NOTES TO** and **PART CH** set `midi.out.notesTo` as a single undoable change. Zero sends notes to hardware. The other values encode (destination track − 1) × 16 + part channel, both 1-based. The port channel remains separate.

**NOTE THRU** and **CAPTURE TO** share destination pickers and settings keys with Utility. The scope for all three keys is `UiState::trackScope`. Note Thru uses zero for off, 1–16 for tracks and 17–32 for hardware channels. Capture To uses zero for the source, 1–16 for fixed tracks, 17 for By Channel and 18 for Split Parts. Only Notes To and Note Thru forward notes and participate in feedback checks.

**CAPTURE** sends `plugin.captureMode` with the packed scope in a and the mode in b. The values 0–4 select off, continuous, one, two and four bars. The `plugin.captureModes` view reads the engine’s current modes for the active scene, including automatic stops. These modes never enter the project.
