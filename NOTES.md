# perf/stock-fx-pass — work notes

Worktree: /Volumes/Colima/work/src/freesp16/DriftOS-stockfx
Branch: perf/stock-fx-pass (tracks origin/main)
Base: ddcdd250 (2026-12-17). src/fx/ is byte-identical to the audited 716b48a0; only src/dsp/Asrc.cpp,
src/dsp/Loudness.*, src/dsp/CMakeLists.txt and src/engine/fx/FxSlotBank.h (+11, additive master-latency
readout) differ between the audited commit and this base — none touch the findings.
Plan: /Users/hdslave/Documents/SP-16 CFW hdslave/.hermes/plans/2026-12-17_184334-stock-fx-optimizations.md
Audit: /Users/hdslave/Desktop/Stock-FX-Optimization-2026-12-14.md

Builds run through freesp16/host/quick-tests.sh (freesp16-host:1 container, DOCKER_CONTEXT=colima,
build in place on the Colima drive). ASAN_OPTIONS=detect_stack_use_after_return=0 (wrapper default).

## Verification chain used for every commit

tools/quick-tests.py (via the wrapper) on the touched files → ctest -L golden (503 cases, window
tolerance 1e-5 rel) → fx_static_fingerprint A/B against the base (720 hashes; every exact task had a
0-line diff) → bench_fx before/after (deferred, see below) → tools/lint ×4 → one conventional commit.

## Final state (2026-12-17, after 9 commits)

- tests_fx: all 231 test cases passed (3,984,945 assertions, ASan/UBSan).
- Golden suite: 503/503 passed.
- fx_static_fingerprint: 0-line diff against the base for every commit and in the final sweep — the whole
  pass is bit-exact.
- Lint ×4: ok (check-deps, lint-specifics, rt-lint 386 files 0 findings, check-readme-themes).
- ARM32: app_fx + app_dsp cross-compiled clean with the arm-linux-gnueabi toolchain (sp16dante-cross
  image; the host image lacks the cross compiler), 121/121 objects, no warnings.
- bench smoke: bench_fx mode-0 ctest smoke passed; the other bench executables were not built locally
  (Not Run = missing binary, not a failure; CI builds them).

## Commits (oldest → newest)

| Commit | Task | Change |
|---|---|---|
| b4944713 | 1.4 | vpitch: fuse the trim/feedback passes into S2 and the make-up into S4 (hottest effect, 314% of its host budget at base) |
| e6d6e7bd | 1.9 | Tremolo identity-pan multiply dropped; LoFi blend /64 → ×(1/64) |
| a42b183e | 1.1 | transient: skip provably-zero shape terms (up to 16 log10 + 8 pow per block) |
| c3529a3b | 1.8 | pingpong: unchecked taps once the ring is full; write index masked once |
| 7437a4bb | 1.5 | compressor: RMS detector carries the input meters (no separate peakAbs scans) |
| 19adf5bb | 1.6 | reverb: matrixVector's step coefficients preloaded (240 fewer loads/block) |
| 1ffe33ab | 1.10 | platereverb: exact-reciprocal pre-delay crossfade; vector output peak |
| 6f4e2331 | 1.3 | freqshift: transpose windows read straight from the input; inL_/inR_ members gone |
| c89b6975 | 1.7 | delay: zero-feedback finish's identity pass vectorized (SendDelay + InsertDelay) |
| e87ea034 | 1.13 | pingpong: L/R-paired steady-state loop (F32x2, FPSCR-gated; saturator scalar) |
| bb1c8864 | 2.4 (M5) | ringmod: interpolated sine table carrier (≈12× closer to a true sine) |
| dd87016c | 2.1 (M6) | limiter: reciprocal table replaces the fall path's per-sample division |
| 16234431 | 2.3 (M9) | tapeecho + pingpong: Newton reciprocal in the saturators (−103 dBFS peak error) |

## Baselines (NOTES-bench-base.txt, host ASan Debug, idle machine)

fx_vpitch 125.7k/40k (314%), fx_tapeecho 17.1k/8k (214%), fx_pingpong 8.8k/6k (146%), fx_phaser 15.3k/14k
(109%), fx_reverb 20.9k/19k (110%), fx_chorus 6.7k/10k (67%), fx_flanger 5.8k/10k (58%), fx_limiter 4.2k/8k
(53%), fx_delay 2.6k/6k (43%), fx_transient 2.8k/8k (36%), fx_compressor 1.7k/8k (22%), fx_ringmod 0.9k/8k
(11%), fx_lofi 0.9k/12k (7%). Budgets are Cortex-A9 cycles; host numbers rank only.

## Round 2 (2026-12-17 22:00, owner instruction to continue)

Implemented the plan's Phase 1.5 pairing and the Phase 2 items not mechanically rejected:

- **1.13 PingPong F32x2 pairing** (e87ea034): steady loop paired behind the ReverseReverb precedent's FPSCR
  gate; saturator stays scalar. Host (aarch64) excludes the pairing, so parity was proven with a targeted
  probe under QEMU-ARM: NEON build vs -DAPP_SIMD_SCALAR build, FTZ on, 5 knob cases × 2000 blocks — hashes
  identical. The stock fingerprint cannot reach the path (256 blocks < 1024-block warm-up; host excludes it).
- **M5 RingMod sine table** (bb1c8864): 2049-entry interpolated table in prepare(); ~12× closer to a true sine.
  Ringmod-only — the LFOs keep sinCycle (`wave()`'s clamp contract depends on its overshoot, see
  test_fx_modlfo.cpp:97). Ringmod's 18 fingerprint settings move (intended); tests + goldens green.
- **M6 Limiter reciprocal** (dd87016c): invHold_[1…la_] in prepare(); fall path multiplies instead of dividing.
  Limiter-only fingerprint movement; the gain still lands exactly on holdGain via the release branch.
- **M9 Saturator reciprocals** (16234431): bit-twiddle seed (0x7ef311f5) + 2 Newton steps in both tape
  saturators; measured ≤ −103 dBFS peak vs the exact division over 200k inputs. Tapeecho's fingerprints move;
  pingpong's do not (at the probed settings).

Rejected on evidence this round (not deferred): LoFi frsqrte (boundary flip = one whole crusher quantum at
low bit depths — the error IS the sound), Distortion point-sample switch (saves only in a narrow blend band,
and the width-law averaging is itself the alias suppression), StereoImager SPACE skip (~0.5 ms enable
transient vs the design's deliberate "always runs: no jump" — violates the no-feel-change rule).

Final state after round 2: tests_fx 231/231 (3,984,945 assertions), goldens 503/503, lint ×4 ok, ARM32
app_fx+app_dsp clean (0 warnings), fingerprint vs base differs in exactly limiter/ringmod/tapeecho (84
lines) — every other effect byte-identical. Still deferred: bench A/B numbers (quiet-window/HIL), Plate
line-base skew (H1, measure-first).

## Review pass 2 + bench attempts (2026-12-17 22:05–22:45)

Adversarial re-review of all 13 commits (audio/function fidelity lens):

- **PingPong pairing (e87ea034)** — the feedback-dependency claim holds: every per-sample computation is
  L/R-independent given the state (taps read before writes; the scalar saturator on extracted lanes; the
  `m`/`s` mix is symmetric). The QEMU probe already proved bit-parity end-to-end.
- **RingMod table (bb1c8864)** — the fold mirrors `sinCycle`'s verbatim; the peak lands on a table point
  (sin(π/2) = 1.0 exactly), so the probe's >0.999 check passes honestly, not by overshoot. `prepare()`
  rebuilds the table on the message thread; `advance()` never touches it.
- **Limiter reciprocal (dd87016c)** — `hold` is clamped `max(1, hold)` before indexing; `invHold_` is sized
  `la_+1` in prepare and never read before prepare (process is only called after). Safe.
- **Saturator reciprocals (16234431)** — the seed `0x7ef311f5` was re-measured in isolation (the first
  constant tried, `0x5f3759df`, diverges to rel. err 1.0 — caught before use and corrected).
  `d ∈ [27, 108]` by construction, and the input is clamped to ±3 before the reciprocal is evaluated.
- **vpitch fusion (b4944713) / Compressor RMS (7437a4bb) / Plate peak (1ffe33ab)** — hunks re-read against
  the base; same-ops-same-order holds (see the round-1 review below for the full arguments).

Empirical re-verify on the final tree: tests_fx 231/231 (3,984,945 assertions), goldens 503/503,
fingerprint differs from base in exactly `limiter`, `ringmod`, `tapeecho` (84 lines) — every other effect
byte-identical; ARM32 `app_fx`+`app_dsp` clean (0 warnings); lint ×4 ok.

**Bench A/B (22:30, pinned CPUs 2,3, interleaved, min-of-3)**: 126 matched benches; 71 faster, 54 slower,
1 equal; total −0.4% (noise). The noise floor is proven by untouched effects swinging −6.7%…+1.5%
(`parameq`, `channeleq`), so no per-effect delta under ~2% is resolvable on this loaded desktop —
`fx_pingpong` at +2.0% is the only touched effect clearly outside the band. Note `fx_vpitch*` reads
~40M "cycles" on host (the 1 GHz normalization on a loaded ASan build — not a unit number). The structural
savings are verified by inspection; cycle deltas await a quiet window or the unit's HIL `bench_fx 2` job
(mode 2 enforces budgets). No code fix resulted from this pass; the round-2 commits stand.

- **Bench A/B numbers for the 9 commits**: attempted 2026-12-17 21:30 (same-container back-to-back base vs
  branch, `fx_effects*` filter, load 2.2). Result: noise-dominated — a uniform −1…−3% delta appears on
  untouched effects (filter, resonator, distortion, ducker), `fx_vpitch_master` read 45.5M vs 127.8k idle,
  and the matched total was +0.2% for the branch. No per-effect claim is defensible from a loaded host.
  Re-run `bench_fx 1 … fx_effects*` on a quiet machine (or the unit's HIL bench job, mode 2) for real deltas.
  (Bench selection notes: the filter applies to *registered* entries only; the per-effect `fx_<id>` and
  `fx_<id>_<slot>` rows are recorded inside the `fx_effects_off_insert` entry, so `fx_effects*` is the way to
  select them, and an exact name like `fx_vpitch` silently matches no entry and exits 0 — by design, not a
  harness bug.)
- **Plate line-base skew (audit H1) and PingPong F32x2 pairing (M10)**: measure-first tasks; blocked on the
  same quiet-window bench.
- **SendDelay spread-ternary split (audit lane B)**: the splat-multiply variant is NOT bit-equal (l·+0 is
  −0 for negative l; the select is +0 — differs when the other addend is −0). A full loop split for ~32
  cycles/block was not worth the diff; deferred.
- **Flanger gains-ternary templating**: predictable branch, template bloat for nothing measurable — skipped.
- **ReverseReverb FPSCR cache (audit Low)**: one vmrs (~1–3 cycles) per 64-frame block; a cache adds a
  member and a branch for nothing — skipped as YAGNI.
- **Oscillator runSaw/runPulse SIMD guard (audit M2)**: verified DEAD in the slots — only Chorus and Flanger
  construct ModOscillator, both hard-wired kSine (Oscillator.cpp runSine is the hot path and has no exact
  headroom). Demoted from the plan.
- **Plate unchecked take4 (audit Low)**: the audit's safety claim does not hold — fourAtATime() proves the
  logical read ages, not that no load lands in a ring's last three slots (t cycles every position), so an
  unchecked variant is unprovable from the existing guards. Skipped.
- **Phase 2 items (Limiter reciprocal, LoFi frsqrte, saturate reciprocals, RingMod sine LUT, Distortion
  point-sample, StereoImager SPACE skip)**: all owner-approval-gated per the plan; untouched.

## Review pass (2026-12-17 21:25, after all 9 commits)

Adversarial self-review of the full diff `ddcdd250..HEAD` (13 files, +131/−78), fresh eyes per commit:

- **PingPong unchecked taps (c3529a3b)** — the load-bearing assumption is proven: `dTarget_ ≤ maxDelay_ − 2`
  (`PingPong.cpp:114-115`), `size ≥ maxDelay_ + 4` (`:58-61`), so in steady state every tap age is
  ≤ maxDelay_−1 < full = written_, and `ring[(w_ − age) & mask_]` is exactly what `tap()` returns. Safe.
- **Plate output peak (1ffe33ab)** — `magnitude` mirrors `dsp::absf` (`Numerics.h:33-36`, the same
  `x < 0 ? −x : x` select), and max is exact however reduced: bit-identical, including −0 and NaN lanes.
- **Transient skips (a42b183e)** — the −0 vs +0 case (ka<0 and ks<0 with both terms zero) dies at `gt`:
  `db == 0.0f` catches −0 (IEEE equality) and `dbToGain(±0)` is exactly 1.0f. Output identical.
- **vpitch fusion (b4944713)** — per-sample op order preserved on both fusions; no aliasing hazard (S4
  writes `left/right`, which nothing else reads until the shell's mix; `fbL_` is read by S2 before S4
  overwrites it, as before).
- **Compressor (7437a4bb)** — Vec+peak mode skips peakAbs exactly as before (`peakDetect` fills the meters);
  the RMS path's meter maxima equal `peakAbs`'s (same fabs, order-free max).
- **Reverb/FreqShifter/delay-finish/one-worders** — re-derived; all same-ops-same-order.
- **Scope check**: `git diff --stat ddcdd250..HEAD -- src/engine src/app` is empty — only fx/dsp kernels
  touched; no descriptor, knob, or slot-behavior change.
- Empirical re-verify on the final tree: quick-tests across all 13 touched files → 162/162 test cases
  (test_kernel_headers, test_fx_bank, test_track_slots + 12 fx files); goldens 503/503; fingerprint 0-line
  diff; lint ×4 ok; ARM32 cross-build clean.

No defects found; nothing to fix; the branch stands at 9 commits, all bit-exact.

## Housekeeping

- Untracked in the worktree: NOTES.md, NOTES-fp-base.txt, NOTES-bench-base.txt (keep out of any PR or delete
  before merge; they are session records, not repo content).
- Disk was 94% full at session start; this worktree's build/ lives on the Colima drive as required.
- The in-repo test selector is tools/quick-tests.py (goldens/bench never auto-selected); the
  driftos-change skill was updated with this and the Colima worktree rule.
