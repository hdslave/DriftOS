# Dynamic EQ

Open **TRACK MENU › DEVICE CHAIN › + ADD › NEW › DYNAMIC EQ**. For SEND or MASTER, select that
chain and tap an empty **+**. To replace a device, select it and tap **FX**. Tap the dot on the
right of the device to compare with bypass.

Try **PRESETS › De-ess** on a vocal or bright cymbal loop. Select band 4 and lower THRESH until the meter crosses its marker
on the loud syllables or hits. Bring B4 RANGE toward zero for a lighter cut.

## Play and edit

Tap any of the four coloured blocks or turn the selector to highlight a band. Its six main
parameters appear above the hardware encoders immediately. Hold **SHIFT** to see attack, release,
mode and shape for that band. OUTPUT and MIX apply to the whole effect. The strip shows the band
number on both pages. Selection alone leaves the sound unchanged.

Drag the Q slider in a block to adjust bandwidth. Switching from a narrow bell to a shelf caps
the displayed and audible Q at 2. Switch back to a bell to restore its width, unless you edited
Q on the shelf. On the graph, tap a numbered handle to select
its band. Drag horizontally to tune the band and vertically to set its resting gain.

Each band listens to the same stereo input before EQ. Whichever channel has the higher filtered
peak controls both channels. A cut on band 1 leaves the other three detectors unchanged.

| Encoder | Main | Hold SHIFT |
| --- | --- | --- |
| 1 | FREQ · 20 Hz to 20 kHz | ATTACK · 0.2 to 200 ms |
| 2 | GAIN · ±15 dB | RELEASE · 10 ms to 2 s |
| 3 | Q · 0.3 to 12 for bells, limited to 2 for shelves | MODE · OFF, ABOVE or BELOW |
| 4 | THRESH · −72 to 0 dBFS | SHAPE · low shelf, bell or high shelf |
| 5 | Selected band's RANGE · ±18 dB | OUTPUT · ±15 dB for the wet signal |
| 6 | RATIO · 1 to 20 | MIX · dry to fully wet |

**GAIN** is always applied to an enabled band. **RANGE** sets how far its gain can move. Negative values cut
and positive values boost. **ABOVE** responds to louder material, **BELOW** to quieter material.
**OFF** removes that band entirely. INIT starts flat with every range at zero. A range of zero or a
ratio of 1 leaves only the resting EQ.

At 2:1, a signal 8 dB over the threshold in ABOVE mode produces 4 dB of change, up to the range limit.
A 3 dB soft knee rounds the transition. Attack sets how quickly gain moves away from rest and release
sets how quickly it returns. The detector holds peaks across short windows to avoid following individual
wave cycles. Moving a band from bass to treble shortens any hold that would outlast the new
window. Allow extra time for bass, especially on a low shelf.

The bars behind the curves show the **input spectrum**. The dashed line shows the resting response.
Coloured areas show the available travel of each band. The solid line follows the combined response
before output trim and mix. Each band shows its gain change in dB. The narrow meter at the right edge shows the
detector level. Its white tick marks the threshold. Watch the output meter when boosting several overlapping bands.

Track step locks and modulation use six fixed destinations in order, independent of the open page.
The first four are the four ranges, followed by OUTPUT and MIX. The selected tab is an editing preference.
Presets and native projects store all four bands. The stock SP-16 project format has no equivalent for
this effect and exports the slot as OFF.

## Processing

Four peak detectors feed four serial state-variable filters with no added sample delay or lookahead.
The bell key follows the band's Q. Shelf keys listen through a low-pass or high-pass at the shelf frequency.
The filters and detectors tune up to 20 kHz at the SP-16's 44.1 kHz sample rate. The filters glide
between settings and update their tuning every 16 frames as needed. Within each interval the
output coefficients move sample by sample to smooth fast gain changes. The envelope uses
double precision to track small changes even at the slowest release. Shape changes pass through
unity. On the SP-16, NEON groups high-shelf detectors together. With four high
shelves, it processes all four bands per channel. Changing a neighbour’s shape keeps
each band’s stereo history intact.
With steady tuning, the detectors scan a full 64-frame block while retaining separate peaks for
each 16-frame interval. Both the detectors and the audio filters share one interleaved stereo
block. Flat audio bands skip filtering.

At 44.1 kHz the effect precomputes attack and release coefficients for the encoder steps during
setup. Values between steps use the continuous time curve, so recalling a preset or moving a
control preserves its exact timing. When a scene or slot needs a new EQ instance, DriftOS
decodes its saved settings before handing the instance to the audio thread. Activation still
applies the current slot values, including any edits or locks that arrived in the meantime.
When no settings were available in advance, the EQ loads all four bands together and computes
each missing time coefficient before processing the first sample.

The ARM benchmark includes `fx_dynamiceq_busy` for four bells, `fx_dynamiceq_mixed` for
two bells and two shelves at 50% mix, and `fx_dynamiceq_activate` for the first block of
that insert's fade. `fx_dynamiceq_fallback` alternates two shelf presets with eight different
between-step time values over a rising input. It includes parameter replay, reset, the fade and
the first filter block. Each uses a 31,000-cycle target per 64 stereo frames. Run the benchmark
on the SP-16 to measure actual timing.

The spectrum uses one 2048-point stereo
transform on the UI thread at up to 25 Hz. It skips silent windows and stops capturing on exit.
