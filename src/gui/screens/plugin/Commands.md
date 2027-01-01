# PLUGIN commands (UiCommand ids)

The PLUGIN page (`track.plugin`) and a PLUGIN track's TRACK MENU, over the view `plugin.page` (PluginView.h). They act
on the selected track's plug-in in the current scene; the app ignores them (returns false) while it does not run.

- `plugin.screen` — a = 1: the PLUGIN page is shown (the plug-in's org.sixteen.screen/2 canvas opens), 0: it was left
  (the canvas closes).
- `plugin.stepFocus` is the part the open page selects for the panel. `plugin.toggleStep` takes its zero-based
  pattern step in a and the entry type in b. Only the selected part changes.
- `plugin.turn` — a = encoder 0–5, b = detents, c = 1 while SHIFT is held: turns the parameter on the encoders' page
  (SHIFT: slots 7–8 on encoders 1–2 when the page has them, else a fine turn); one edit gesture until a pause.
- `plugin.home.turn`, `plugin.home.reset` and `plugin.home.pin` use a = 0 or 1 for HOME knobs 5 and 6.
  A turn uses b for detents and c for fine control. A tap toggles the pin if b still matches the displayed parameter ID.
- `plugin.page` — a = pages to step (±): the encoders' page (clamped).
- `plugin.touch` — a = phase (0 down, 1 move, 2 up), b, c = canvas pixel: a touch on the canvas.
- `plugin.selector` — a = detents: the rotary, to the canvas.
- `plugin.push` — the rotary's push, to the canvas.
- `plugin.slinkExport` — Slink only (`PluginPageView::slink`): opens EXPORT TO PIANO ROLL's options, then a summary to
  confirm. The steps are one undo step; SWITCH TO NOTES sets Slink's own Mode, which undo leaves as it is.

BYPASS uses the undoable track parameter `plugin.bypass`. The PRESET card and PRESETS button open the shared
browser through the view `plugin.presets` (`PluginPresets.h`). The card's arrows step through the same list.
