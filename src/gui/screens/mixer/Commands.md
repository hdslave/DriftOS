# MIXER commands (UiCommand ids the domain implements)

- `mixer.setCue` sets the temporary headphone mix. The 16-bit mask in `a` selects pads before inserts, mute and fader,
  with bit 0 for pad 1. Input `b` selects OFF (0), IN 1 (1), IN 2 (2) or stereo IN 1-2 (3). A selected input replaces
  the sampler monitor in PHONES. Two zeros restore the scene's HP CUE. BACK keeps the mix. Project load clears it.
- `mixer.busPage` — a = the bus MIXER opens DEVICE CHAIN (`mixer.busFx`) on: 0 SEND, 1 MASTER (v1 `fx::busPage()`); the
  "mixer" view's `busPage` reports it. The chain itself opens on `UiState::rackSlot`, which the opener sets.
- `meter.keepAlive` — MASTER METER (`mixer.meter`) is open; the engine measures while these keep coming (the page sends
  one every 250 ms) and stops a second after the last.
- `meter.keepImage` — the same from STEREO IMAGE (`mixer.image`): the engine measures the stereo image as well.
- `meter.keepScope` — the same from OSCILLOSCOPE (`mixer.scope`): the engine hands the two inputs' samples over.
  STEREO IMAGE sends it with `a` = 1 for its small picture of the page. That picture is always the wave, so PHASE is
  not measured, and a HOLD left on in OSCILLOSCOPE is let go.
- `meter.fieldView` selects what STEREO IMAGE's large panel shows: FIELD (0, the default) or GONIOMETER (1). A tap on
  the panel changes it and the setting is saved. Only the picture shown is drawn. Knobs 2 and 3 follow it: RANGE and
  PEAK HOLD for the field, ZOOM and TRAIL for the goniometer. Knobs 4 and 5 are OSCILLOSCOPE's `meter.scopeTime` and
  `meter.scopeGain`. A tap on the small picture opens `mixer.scope`.
- `meter.keepAnalysis` keeps the stereo samples of METER flowing to TUNER and SPECTRUM. The message thread
  fills `meter.analysis` from a contiguous 8,192-sample window up to 25 times per second. Set `a` to 1
  for SPECTRUM to request the plot, or 0 for TUNER. The last transform is available during HOLD.
- `meter.scopeView` selects WAVE, OVERLAY, PHASE or XY. PHASE keeps the analysis readouts. XY draws both
  channels with the same gain and hides the grid. Knob 4 controls `meter.scopeTrail` in both views: 1 FRAME
  (one display refresh, about 17 ms on the unit), then 20 ms to 2 s. Its 80 ms default is independent of the
  STEREO IMAGE trail.
- `meter.scopeFlipX` and `meter.scopeFlipY` mirror the XY picture horizontally and vertically. Both default
  to off. Tap FLIP X or FLIP Y, or hold SHIFT and turn knob 1 or 2. The saved settings apply to the live
  beam and the frozen picture. The source samples and PHASE measurements stay unchanged.
- `meter.holdScope` freezes or resumes the oscilloscope or the shared TUNER and SPECTRUM window.
- `meter.tunerView` switches between NEEDLE and STROBE. The strobe compares the strongest harmonic's phase
  against the target note and uses audio time to count cycles between windows.
- `meter.analysisChannel` and `meter.reference` set the channel and A4 tuning. `meter.span` sets the tuner's
  scale in cents. `meter.lock` sets the in-tune tolerance. `meter.depth` sets the spectrum range in dB.
  `meter.cursor` selects peak tracking (0) or a frequency band (1–361) until reset for this session.
  The spectrum shares `meter.hold` with LEVELS.
- `meter.reset` — MASTER METER's RESET: INTEGRATED, LOUDNESS RANGE, the maxima, OVERS and the history start again.
- `meter.pause` — PAUSE on / off: the program values stop growing; the level meters keep moving.
- The page's knobs are values, not commands: `meter.target`, `meter.ceiling`, `meter.time`, `meter.range`, `meter.hold`,
  `meter.measure` (MasterMeterParams.h), kept in the settings file. PEAK HOLD and MEASURE reach the engine. STEREO
  IMAGE's own: `meter.source` (reaches the engine), `meter.field`, `meter.zoom`, `meter.trail`, `meter.fieldView`.
- `meter.output` is METER on the LEVELS and STEREO SHIFT strips and knob 1 on both analysis pages.
  It selects MAIN OUT, DRIFTNET, TRACK 1 … 16 or EXT IN 1-2 for this session.
