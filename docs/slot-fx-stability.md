# Slot FX live edits: stability and CPU audit

This audit records the [December 11 change](https://github.com/hdslave/DriftOS/commit/766365657dc748cd3983b8fa892db3c34d31197d).
Its effect list, fingerprints and timings cover that revision. For later changes see the
[stock effect results](../NOTES.md) and [Dynamic EQ notes](dynamic-eq.md).
The test counts below are historical.

## Finding and correction

The encoder's model edit used to be a general `Structure::Effect` change. The
message thread rebuilt a `SceneImage`, the audio thread installed every track
and activated the scene, and `FxSlotBank::applyScene` retyped/reapplied all slot
parameters. This occurred even on a single MIX turn. Aside from unnecessary
callback work, `retype` cleared live STEP/LATCH/RING lock state. That is a
source-level cause of potential interruptions; it does not prove every audible
stutter was an underrun on the physical unit.

An addressed effect edit now carries its slot address. `EngineSync` sends one
small `FxSlotSettings` snapshot instead of the scene. The bridge copies it at
the block boundary, retires the snapshot off the real-time thread, and prepares
new effect instances on the message thread. `Engine::setFxSettings` applies only
changed type, bypass, option and knob values through the existing slot paths.
A knob edit preserves the sounding lock on that knob and changes its stored
value for later; other slots, voices, transport and delay/reverb tails are not
reinstalled. Full project/scene changes and structural device reorders retain
their existing path. Undo and redo use the same targeted update.

The shell also skips duplicate heard parameters/options, but always sends the
full state on activation and never suppresses reserved action codes. No new
allocation, locking, I/O, or second effect instance was added on the audio thread.

## Effect-by-effect review

All built-in descriptors (including internal Off/GainTest) use the common fix.
The static transfer functions, algorithms, parameter ranges, delay sizes,
precision and sample rate are not changed by these edits.

| Effect(s) | Live control/CPU review |
|---|---|
| Chorus, Flanger, Phaser | Existing control-rate LFO and delay/filter updates retained. Shared slot edit no longer restarts other effects or locks. |
| Multimode Filter, 2-band EQ | Existing frequency/gain glide and filter-mode transition paths retained; no additional global smoothing. |
| Insert Delay, Send/Master Delay | Existing digital tap crossfade and tape-head glide, feedback and filter ramps retained. |
| Ping Pong, Tape Echo | Existing delay/feedback/speed smoothing and tape colour retained. |
| FDN Reverb, Reverse Reverb | Existing room/tap glides/crossfades and tail sleep retained. |
| Plate Reverb | Pre-delay tap changes now crossfade over one block, including the SIMD path; the original plate network and room-size/decay glides remain intact. |
| Distortion | Drive and one-pole filter coefficients ramp across the transition block; the reference quirk profile retains its original immediate parameter behaviour. The static nonlinear curve is unchanged. |
| LoFi | Existing intentionally stepped sample-hold/quantisation character, filter and mix retained. |
| Compressor, Ducker | Envelope/detector dynamics and existing gain/mix handling retained. Look-ahead and algorithm/trigger options are structural or intentional dynamics, not continuous knobs. |
| Limiter | Input drive ramps when it changes; the requested hard ceiling remains enforced, with no extra look-ahead. |
| Vintage Pitch | Existing BBD/compander, pitch control and modulation retained; no reduction of quality or rate to save CPU. |
| Ring Mod, Auto Wah | MIX/unused controls no longer force expensive coefficient/rate recalculation; oscillator and follower algorithms remain unchanged. |
| Tremolo, Auto Pan | Existing control-sub-block gain ramps retained. |
| Channel EQ | Expensive coefficient design now runs only for changed bands; cut enable/disable transitions fade over one block while retaining filter state. Settled processing stays on the existing SIMD cascade. |
| Param EQ (4-band) | Existing per-band frequency, gain, Q glides and selective design retained. |
| Transient | Existing detector control-rate gain and output ramp retained. |
| Stereo Imager | Side-only filter cut/shelf changes interpolate their coefficients; enable/disable fades the side signal. Mono sum, width, SPACE and balance equations remain unchanged. |
| Frequency Shifter | RING sideband blend and feedback ramp over the transition block; phase-continuous oscillator and delay glide retained. |
| Resonator | Skip repeated quantised settings; recompute only age or feedback constants for isolated tone/decay edits. Pitch glide and original math retained. |
| Analog Filter Control | Control ownership/ramp path remains the same; physical analog output needs on-unit verification. |
| PLUGIN | Host-level mix/bypass/slot updates benefit from the targeted path. External CLAP/LV2 DSP and latency changes depend on each plug-in; this is not a claim that arbitrary third-party plug-ins are glitch-free. |
| Off, GainTest | Existing idle and internal test paths retained. |

## Verification

- `tests_fx`: all 187 cases pass, including live parameter sweeps through every
  supported built-in slot kind under the real-time allocation guard, existing
  golden/reference checks, spectral/meters and scalar/SIMD parity tests.
- `tests_domain`: all 190 cases pass. The new live-edit regression verifies
  inserts including FX6, send and master, locked/stored values, undo/redo,
  and (final targeted rerun) a running transport without scene reinstalls.
- `tests_engine`: all 644 cases pass; final FX-focused rerun passes all 34 cases.
- Same GNU 14.2 x86-64 host/toolchain: 720 static fingerprints (all non-PLUGIN
  descriptors, 90 supported effect/slot-kind
  combinations × 2 rates × 4 settings) were **identical** to the parent revision.
  Each case runs 256 blocks of deterministic stereo input. This is a static
  signal equality check, not a subjective listening judgement or proof for every
  possible setting. It excludes external plug-in DSP and physical analog output.
- Layer, specific and real-time lints pass. The local release test build needed
  temporary nonfatal warnings for pre-existing GNU 14 optimization diagnostics
  in unrelated Arrangement, Performer and two existing DSP tests. These
  suppressions are not in the change.

Build the fingerprint helper with `cmake --build <build> --target fx_static_fingerprint`.
Run `<build>/tests/fx_static_fingerprint > after.txt`; build the same helper
against the parent with identical compiler, flags, architecture, and sample
rate settings for `before.txt`, then `diff before.txt after.txt`. The hash is
not intended as a cross-architecture golden.

`bench_fx 1 <folder> fx_live_parameter_sweeps` records effect/slot measurements
with one knob changing each block and freshly copied audio. `bench_fx 1 <folder>
fx_live_edit_*` compares the direct scene-install cost and single-slot update
cost on the same engine, with 16 delay inserts, send reverb and master compressor.
This isolates control application, not the entire callback or allocations on the
message thread. Measurements on the desktop are relative, not A9 cycle claims.

### Host timing (GNU 14.2, x86-64, release)

Three alternating before/after runs, 101 timing samples per row; compare the
median of each row's three medians. These are elapsed nanoseconds on a Linux
host, not physical Cortex-A9 cycles.

| Metric | Before | After |
|---|---:|---:|
| Direct control application, one knob (populated scene) | 10,516 ns | 25 ns |
| Direct application p95 | 17,876 ns | 35 ns |
| Median relative stationary effect timing (121 comparable rows) | 100% | 100.0% |
| Median relative live sweep timing (90 comparable rows) | 100% | 100.34% |
| Sum of stationary / sweep row medians | 100% / 100% | 100.55% / 100.59% |

The dominant previous callback work is removed (roughly 421× cheaper in the
isolated direct-control benchmark). The DSP timing is effectively flat as a
whole on this host; individual rows vary, including unmodified effects, so
these measurements do not prove zero additional cost per effect on Cortex-A9.
Small temporary transition costs are intentional and limited to the moving
controls, with no duplicate full DSP instances or reduced audio quality.

## Before declaring stutters solved on hardware

Run a busy 16-track SP-16 project at the unit's normal buffer, repeat encoder
turns and motion/LFO sweeps across all insert/send/master effects, monitor the
maximum callback time and underrun count, and listen for clicks/dropouts. Include
RING tails, running locks, rapid type changes and hosted plug-ins. Compare
against a build from the previous commit using the same project, gain staging
and test duration. Do not infer an ARM CPU percentage from desktop timing.

For a reproducible physical check, prepare two builds at the same revision
apart from this patch, back up the project and stick configuration, and keep
routing, gain, sample rate, period geometry and DSP-thread settings identical.
Start with Plate, Imager, Frequency Shifter and Channel EQ; then repeat with
busy playback and step/motion locks. Record the stereo output into a DAW for
an A/B/A comparison (baseline, candidate, baseline) and allow tails to decay.
With AUDIO DIAGNOSTICS enabled in both versions, exit to the boot menu after
each take to flush the log. Use the log reader described in
[SP-16 audio comparison](core3-ab.md) to inspect MAIN p99.9/max ready-to-write,
minimum queue depth, near-empty probes, recoveries and bridge dropped events.
These metrics complement listening: a late wake may empty the hardware queue
before the ready-to-write timer starts, and an intentional effect modulation
is not, by itself, a dropout. Do not increase the buffer for the comparison.
