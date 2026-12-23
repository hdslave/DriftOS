# PLUGIN commands (UiCommand ids)

The PLUGIN page (`track.plugin`) and a PLUGIN track's TRACK MENU, over the view `plugin.page` (PluginView.h). They act
on the selected track's plug-in in the current scene; the app ignores them (returns false) while it does not run.

- `plugin.screen` — a = 1: the PLUGIN page is shown (the plug-in's org.sixteen.screen/2 canvas opens), 0: it was left
  (the canvas closes).
- `plugin.turn` — a = encoder 0–5, b = detents, c = 1 while SHIFT is held: turns the parameter on the encoders' page
  (SHIFT: slots 7–8 on encoders 1–2 when the page has them, else a fine turn); one edit gesture until a pause.
- `plugin.home.turn`, `plugin.home.reset` and `plugin.home.pin` use a = 0 or 1 for HOME knobs 5 and 6.
  A turn uses b for detents and c for fine control. A tap toggles the pin if b still matches the displayed parameter ID.
- `plugin.page` — a = pages to step (±): the encoders' page (clamped).
- `plugin.touch` — a = phase (0 down, 1 move, 2 up), b, c = canvas pixel: a touch on the canvas.
- `plugin.selector` — a = detents: the rotary, to the canvas.
- `plugin.push` — the rotary's push, to the canvas.

BYPASS uses the undoable track parameter `plugin.bypass`. The PRESET card and PRESETS button open the shared
browser through the view `plugin.presets` (`PluginPresets.h`). The card's arrows step through the same list.

## Slink export

On a live SP-16 Slink instrument, SHIFT + SELECT opens EXPORT TO PIANO ROLL.
`plugin.slinkExport` opens the options and previews the destination before writing the current
track loop as one undoable pattern edit. MERGE skips occupied cells. The optional switch to
Notes is a live plug-in edit shared by all patterns.

Stock Slink reports rounded MIDI pitches and plays MIDI legato with 303 glide.
The optional private 0.9.31-roll1 build exposes `org.driftos.slink-roll/1` for exact pitch and slide
origins. On its printed steps CC2 P4 marks the data (83), P5/P6 hold the 14-bit starting pitch
in 1/128 semitones plus one (zero means no incoming slide), and Pitch Bend stores the residual
in standard two-semitone bend units. These locks are read on the instrument path only.
