# Effect screens commands (DEVICE CHAIN from TRACK MENU and MIXER, through the same panel)

TRACK MENU opens `track.rack` on the stable address of the tapped device. MIXER's FX SETTING › TYPE rows open
`mixer.busFx`, the same DEVICE CHAIN, on the SEND or MASTER bus's first device (the DJS-1000's FX SELECT on MASTER 1);
BACK returns to MIXER. Each chain has its own DEVICE PANEL and PLUGIN XY (`track.rack.editor` / `track.rack.xy`,
`mixer.busFx.editor` / `mixer.busFx.xy`), so their BACK returns to it (gui/screens/effects/ChainScreens.h). Both effect
pickers use that address.

STOCK effects have a graph or pad above the hardware encoder readouts. The arrows mark the controls
for horizontal and vertical motion. Swipe one readout vertically to edit just that control. Each stroke
starts from the current settings and one undo restores both values. SYNC and SHIFT follow the encoder
bindings. Held steps target locks on lockable inserts. BYPASSED appears between the axis indicators
when the device is bypassed. DRY ONLY reminds you to raise the mix on effects that start at zero.

Some effects offer two views. Tap a view above the graph to change the pair without changing the sound or
adding an undo entry. The Q meter on 2 BAND EQ follows the selected tab or the numbered point you grab.
Drag the meter horizontally to adjust just that band's Q. On a new 2 BAND EQ or INIT, the two
shelves start near 200 Hz and 4 kHz at 0 dB. High and low passes also use Q for Y.
MULTI MODE FILTER keeps its cutoff line and resonance point. On DUCKER, grab A for attack or R for
release, then drag down for deeper ducking or up for less. Drag the square arrow on either slope
vertically to bend just that curve. The rest of the graph follows the last A or R selected.

On COMPRESSOR LEVEL, a horizontal sweep spends the first 60% of its travel on ratios from 1:1 through
6:1, then speeds up gradually to 30:1. In TIMING, drag the A or R point sideways to change just
that time. Drag elsewhere for attack on X and release on Y. Times up to 400 ms take
82% of the travel on both the handles and the background. The remainder reaches 1 s attack and 4 s release.
The envelope illustrates the response to a pulse. SHIFT on LEVEL and the encoder strip keep their
usual scales.

On DELAY TONE, drag the cutoff point sideways to shape the repeats. Drag up or down on the DRY
and WET bars for mix alone, or drag the graph background for both controls. The bars show the
signal gains. At 75% both are at full level. Above that, only the dry signal fades.

SPACE shows room size and a moving reflection pattern. LO-FI CRUSH illustrates the effect on a test wave.
Drag left to hold each sample longer and down to reduce the number of amplitude levels. The faint
line is the original. The display exaggerates small steps. FILTER shows the selected response, or a dim
low-pass preview while the filter is off. DRIVE shows the transfer curve and a test wave through the
tone filter. BAND plots both input filters together, including the loss when their cutoffs cross.
Drag either cutoff dot sideways for that filter alone. On the background, right raises the low cutoff
and up lowers the high cutoff. Move left and down to open the band.

| Effect | First view (X, Y) | Second view (X, Y) |
| --- | --- | --- |
| 2 BAND EQ | BAND 1 frequency, gain | BAND 2 frequency, gain |
| DELAY | ECHO time, feedback | TONE high cut, mix |
| REVERB | TAIL time, damping | SPACE pre-delay, room size |
| LO-FI | CRUSH reduction, bit depth | FILTER cutoff, resonance |
| DISTORTION | DRIVE drive, tone | BAND low frequency, high frequency |
| COMPRESSOR | LEVEL ratio, threshold | TIMING attack, release |

`fx.placeDevice` takes the addresses of a device and of the place it moves to, both in the same chain: a track’s, SEND’s
or MASTER’s. Dragging a grip in TRACK MENU sends it, and so do dragging a device along the rack’s row and SHIFT + a turn of
the selector (one place per detent). After a move the empty places are behind the devices, so a grip dropped on an empty
place in TRACK MENU closes the gap.
SHIFT + turn opens and moves the device under the selector's ring. An empty place there moves nothing. With the ring on a
rack key or in the body the open device moves, except that on DYNAMIC EQ the turn picks a band until the selector is on the
device row, so tap the device first.
A drag in the rack selects the device at the touch and is still a tap within 25 px. Past that it outlines the place the lift
takes: that of the last device passed, or the device's own. An empty place between devices is passed over. A lift well off
the row leaves the device where it was. The on / bypassed dot (the right 44 lpx) toggles BYPASS at the touch and starts no
drag.
Each row follows its chain’s order. The TRACK row shows up to one empty place after the last device, SEND and MASTER all
four and six places. An empty place between devices (an import, an effect chosen on a later FX page, or a device removed
from SEND or MASTER) shows as a place to add until a device moves. `fx.moveDevice` takes the address and direction (−1 or
+1), as the MOVE keys do. The device swaps with the next one in that direction, skipping empty places. An empty address or
a device with no device beyond it is refused. When another track leaves the selection past the end of the chain, the rack
selects that track’s last device, or its empty first place.
`fx.removeDevice` clears the addressed effect in one undo step. The chain fits the plug-in’s touch panel beside its controls. The upper-right expand arrows open it at native size. XY PAD opens the selected device’s own pad. The X and Y selectors list its visible, writable parameters. Lifting a finger leaves the values in place. Assignments are saved with the project and follow the device when it moves. LV2 assignments use the control’s port symbol across plug-in updates. Playing another track pad keeps the current insert’s XY pad open.
BACK returns to the same device. The plug icon opens the picker and × removes the selected plug-in.

- `fx.toggleBypass` — a = FX slot (FxSlot: 0 FX1, 1 FX2, 2 SEND, 3 MASTER, 4 FX3), b = scene 0–15, c = track 0–15: flips the slot's bypass (SetFxBypass, FX-044). Shared with TRACK MENU's FX cards.
- `fx.meter` — a = FX slot (FxSlot), b = scene 0–15, c = track 0–15: the slot whose peaks and telemetry the engine measures for the panel's visual (FxMeteredSlot; one slot at a time), read back as view `fx.live`.
- `fx.setMode` — a = scene 0–15, b = FX mode (FxMode: 0 BOTH, 1 SEND, 2 MASTER): sets the scene's FX mode (SetFxMode, FX-008) — the bus page's MASTER | SEND segment in a parity mode, and the banner's USE SEND / USE MASTER.
- `fx.optionLive` — a = FX slot (FxSlot), b = scene | track << 4, c = option index << 1 | on: sets a momentary option of the slot's effect (EffectOptionDef::momentary) on the active engine instance now, without a model edit (one sent on the press, the stored latch's value on the release, or as soon as a popup opens or the screen is left; a tap's `values.set` is the latch edit). Refused when the slot's effect no longer lists that option or the option is not momentary.

- `fx.plugin.page` — a = FX slot (FxSlot), b = scope (UiState::trackScope), c = pages to step (wraps): the PLUGIN slot's encoder page (its remote-control pages).
- `fx.plugin.editor` — a = FX slot, b = scope, c = 1 open / 0 close: the PLUGIN slot's EDITOR uses the same 1:1 canvas as an instrument. Back leaves the effect slot in one press. One editor can be open at a time, and the app closes it when the effect page is left.
- `fx.plugin.touch` — a = phase (0 down, 1 drag, 2 up), b / c = x / y in the open screen's pixels.
- `fx.plugin.selector` — a = 0 turn by b detents / 1 push, c = scope: the selector on the open screen.

Option values and knob values are parameters (`FxSlotView::options[i].key`, `columns[n]`) written through the ParamSource.
MULTI MODE FILTER's response diagram (filterCurve) is touch-driven without a command: dragging its cut-off line handle
writes CUT OFF (`columns[0]`) from the horizontal position and RESONANCE (`columns[2]`) from the vertical travel
(`FilterTouch.h`); held pattern steps write both as step locks on inserts, and a bus slot swallows the touch.

Popup ids opened:
- The PRESET card opens the shared browser through the slot's `fx.presets` source. On plug-in FX pages, the PRESETS button opens the same browser. The browser lists user presets, factory presets where available, and INIT. The card steps through the list with its arrows. Loading a preset is one undo step.
- `fx.select` — the SELECT FX grid of the slot shown (the popup reads `ScreenHost::current().id`: a DEVICE CHAIN, DEVICE PANEL or PLUGIN XY → the device at `rackSlot`, `track.fx2` → FX2, `track.fx3` → FX3, else FX1). It opens on STOCK, NEW and PLUGIN; a choice in STOCK or NEW is the domain's SelectFxType (FX-041), and PLUGIN opens the effect plug-in picker.
- An effect option opens its registered picker when it has one, such as the Ducker’s SOURCE track list. Other selectors build the list from the parameter’s labels and highlight its current value.

SELECT PLUGIN on an empty or external slot opens the CLAP and LV2 effect picker for that slot. Selecting a plug-in with a device screen opens its editor. Tap FX MENU on the encoder strip or press SHIFT + selector to change or remove the effect, bypass it, adjust wet/dry mix, open presets or step its parameter page. REMOVE PLUGIN (beside SELECT PLUGIN on the parameter cards, and in the FX MENU) sends `fx.pluginSelect` with no choice: the slot returns to NONE as one undo step. While the editor is open, the PRESET card on the context bar carries an FX key (SELECT FX) in its origin badge's place (no USER or FACTORY badge then), which opens `fx.select` for the slot. Stepping presets with the card's ‹ › shows no toast: the card names the preset. Back from the editor returns to the previous screen. Effects without a device editor use parameter cards.

External slots use `<slot>.plugin.c1` through `c8` for the current remote page. On the host panel K1–K5 control the first five parameters and K6 controls slot MIX. SHIFT + K6 reaches parameter 6. In the editor K6 controls parameter 6 directly and the FX menu provides slot MIX. SHIFT + K1 and K2 reach parameters 7 and 8 when assigned. While SHIFT has any of these, the other knobs keep their own parameter under SHIFT and turn it finely; with none, SHIFT turns every knob finely.

Views read: `fx.plugin` (FxPluginView.h: per slot the plug-in's name, loaded, screen, editor, page, its PRESETS source; the open screen's pixels), `fx.slots` (FxView.h) and `fx.live` (FxLiveView: the metered slot's IN / OUT, telemetry and track triggers). `fx.slots` supplies per slot the effect id / name / icon, bypass, the six knob keys (the synced forms while the effect's SYNC is on), the option row (key, control, cell, momentary), the LO-FI bracket, the MIX hint, SYNC, the visual kind and the scene's FX mode.
