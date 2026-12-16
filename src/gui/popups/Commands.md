# Commands of the feature popups (gui/popups)

- `midi.outChannel` — SELECT CH: a = track 0–15, b = MIDI OUT channel 1–16 (model MidiSettings::output.channels).
- `ribbon.pitchRange` — TOUCH STRIP SETTING (PITCH RANGE): a = bottom cents (−100·N), b = top cents (+100·N).
- `fx.select` — SELECT FX: a = slot (FxSlot: 0 FX1, 1 FX2, 2 SEND, 3 MASTER), b = scope (UiState::trackScope of the
  selected track), c = index into the slot kind's list of FxSelectView. SELECT FX opens on three groups: STOCK lists
  NONE and the choices with a `FxChoice::stock` place, in that order (the stock recreations, the same in every slot
  kind), NEW lists NONE and the other effects by name (the EQs first, then A to Z), and PLUGIN (`FxChoice::picker`)
  sends nothing: it opens SELECT EFFECT PLUGIN. BACK in a group (the key, or the BACK key at the grid's foot) or in
  that list returns to the groups.
- `fx.pluginSelect` — SELECT EFFECT PLUGIN: a = slot (FxSlot), b = scope, c = index into FxPluginSelectView::plugins
  (−1 = NONE: the slot goes Off). The slot becomes PLUGIN hosting it; one undo step.
