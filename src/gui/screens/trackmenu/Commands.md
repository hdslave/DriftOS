# TRACK MENU commands (UiCommand ids)

- `fx.toggleBypass` — a = FX slot (gui::screens::FxSlot: 0 FX1, 1 FX2, 2 SEND, 3 MASTER), b = scene 0–15, c = track 0–15: flips the slot's bypass (BYPASS mode tap on an FX card, UI-221).
- `midiFx.toggleBypass` — a = MIDI FX slot 0–2: flips the slot's bypass on the selected track in the current scene (BYPASS mode tap on a MIDI FX tile; nothing for an empty slot).
- `midiFx.select` — a = MIDI FX slot 0–2: the slot the MIDI FX page edits; sent by the second tap (or a push) on a MIDI FX tile before it opens `track.midiFx`.
