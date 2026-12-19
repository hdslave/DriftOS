# Stock effect optimization results

The December 17, 2026 pass changed the DSP kernels and effects. The landed series runs from
`55776801` (base) through `7d000217`. Use these revisions to compare the implementation.
The original measurements used `ddcdd250` as the baseline. Its `src/dsp` and `src/fx`
trees match the landed base.

## Results

The first nine changes preserved all 720 static fingerprints. The last four produced
84 changed fingerprint rows across Ring Mod, Limiter and Tape Echo. All 503 golden cases and 231 effect
tests passed at the end of the pass. The host timing runs could not establish a speedup
on the instrument.

| Commit | Effect | Change |
| --- | --- | --- |
| `9f807cf0` | Vintage Pitch | Fused trim, feedback and make-up into the existing sample loops |
| `7d4954e2` | Tremolo and Lo-Fi | Removed an identity pan and replaced division by 64 with multiplication |
| `e0d50e6a` | Transient | Skipped zero shape terms |
| `333c44e1` | Ping Pong Delay | Removed redundant age checks after the ring fills |
| `97510568` | Compressor | Collected input peaks during RMS detection |
| `f8f61248` | Reverb | Loaded the matrix step coefficients outside the sample loop |
| `61af3b81` | Plate Reverb | Used an exact reciprocal for the pre-delay crossfade and vectorized the output peak |
| `4c6985f6` | Frequency Shifter | Read transpose windows directly from the input |
| `1247d32a` | Delay | Vectorized the zero-feedback finish in Send Delay and Insert Delay |
| `0f466ac1` | Ping Pong Delay | Paired left and right samples in the steady-state loop on ARM |
| `5dd4cc2e` | Ring Mod | Used an interpolated 2,049-entry sine table |
| `8aa9e079` | Limiter | Precomputed the fall path reciprocals |
| `7d000217` | Tape Echo and Ping Pong Delay | Used two Newton iterations for the saturator reciprocal |

## Correctness checks

The host run used ASan and UBSan. It recorded 3,984,945 assertions in the effect suite.
The golden comparisons used a relative window of `1e-5`. The ARM32 cross-build of
`app_fx` and `app_dsp` compiled 121 objects without warnings. These are historical results
for this series. Later builds need their own checks.

- **Ping Pong Delay.** A 256-block static fingerprint stops before the 1,024-block warm-up
  reaches the paired path. A separate QEMU ARM comparison used flush-to-zero, five settings
  and 2,000 blocks per setting. The paired and scalar builds gave identical hashes.
  Left and right samples stay independent until the feedback mix. The tap shortcut applies
  only after the ring is full, when the maximum read age is less than its capacity.
- **Ring Mod.** The sine table changed the ring oscillator. The modulation LFOs retain
  their original waveform and clamp behaviour.
- **Limiter.** The reciprocal table covers hold lengths from one through the lookahead.
  The release branch still lands on the target gain.
- **Tape saturation.** The denominator stays between 27 and 108. A comparison over
  200,000 inputs measured peak shaping error of −103 dBFS against division. Tape Echo
  fingerprints changed. The Ping Pong settings in the short run produced identical hashes.
- **Other paths.** The Vintage Pitch feedback read still precedes its write. The compressor
  peak path retains its own detector. The transient gate handles either sign of zero.

## Interpreting the timings

The first host comparison of the nine changes gave a total difference of +0.2%.
Untouched effects varied by 1–3%. The final interleaved run on two host cores used the
minimum of three trials for each of 126 entries. It gave a total difference of −0.4%,
with 71 faster, 54 slower and one unchanged. Untouched effects varied by up to 1.5%.
These loaded, instrumented host runs cannot settle the Cortex-A9 cycle budget.

Use the `fx_effects*` filter with `bench_fx` to collect the individual effect rows. A
filter such as `fx_vpitch` can match no registered entry and exit successfully. Check
the row count before comparing runs. Mode 0 is a smoke check. Repeat mode 1 on an idle
host for comparisons and use mode 2 on the instrument to assess budgets.

## Follow-up

Measure Plate Reverb delay-line placement before changing it. Keep the guarded
four-sample read until wrapping in the final three ring positions is covered.
The Lo-Fi reciprocal approximation changed quantization decisions, so the original
calculation stays. Distortion retains its antialiasing and Stereo Imager retains
the state needed to enable SPACE without an initial transient.
