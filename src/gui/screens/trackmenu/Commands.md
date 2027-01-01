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

## Plug-in note destinations

On PLUGIN tracks the two buttons to the right of AUTOMATION open the same Note Thru and Capture pickers as Utility. They write the selected source's project settings at its zero-based track index. Note Thru stores zero for off, 1–16 for tracks and 17–32 for output channels. Capture stores zero for off, 1–16 for tracks and 17 for By Channel. A capture destination records notes without forwarding them, so the loop check applies only to Note Thru.
