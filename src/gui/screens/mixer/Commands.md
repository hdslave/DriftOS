# MIXER commands (UiCommand ids the domain implements)

- `mixer.busPage` — a = the bus MIXER opens DEVICE CHAIN (`mixer.busFx`) on: 0 SEND, 1 MASTER (v1 `fx::busPage()`); the
  "mixer" view's `busPage` reports it. The chain itself opens on `UiState::rackSlot`, which the opener sets.
- `meter.keepAlive` — MASTER METER (`mixer.meter`) is open; the engine measures while these keep coming (the page sends
  one every 250 ms) and stops a second after the last.
- `meter.keepImage` — the same from STEREO IMAGE (`mixer.image`): the engine measures the stereo image as well.
- `meter.reset` — MASTER METER's RESET: INTEGRATED, LOUDNESS RANGE, the maxima, OVERS and the history start again.
- `meter.pause` — PAUSE on / off: the program values stop growing; the level meters keep moving.
- The page's knobs are values, not commands: `meter.target`, `meter.ceiling`, `meter.time`, `meter.range`, `meter.hold`,
  `meter.measure` (MasterMeterParams.h), kept in the settings file. PEAK HOLD and MEASURE reach the engine. STEREO
  IMAGE's own: `meter.source` (reaches the engine), `meter.field`, `meter.zoom`, `meter.trail`.
