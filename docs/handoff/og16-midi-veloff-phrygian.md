# OG 1.6 project import: MIDI velocity OFF + Phrygian scale — handoff

Status: investigated 2026-12-11 against `v0.0.5-alpha` plus stock 1.60 runs in the
SP-16 emulator. One bug confirmed with a fix shape, one reported symptom not reproduced,
two small findings, three loose ends. No fix implemented on this branch. This branch is
based on `v0.0.5-alpha` (`8d50e6e6`); every `path:line` below is at that tag.

You do not need firmware, the emulator, or any file not on this branch to do the fixes:
the repro fixtures are clean-room JSON beside this doc. The emulator runs are recorded
here as the evidence behind the required behavior.

## The report (0.0.5 alpha, OG 1.6 project, MIDI track)

Repro: Pattern 1 has F3 @ velocity 100 on each bar's first step; Pattern 2 copies it with
F#3 @ 100; Pattern 3 copies it with F6/F7, then velocity set to OFF on those steps, then
the track scale changed Chromatic → Phrygian. Observed after import into 0.0.5:

1. Velocity OFF ignored: Pattern 3 still plays the F6/F7 notes.
2. Scale not imported: the project loads with the Chromatic scale instead of Phrygian
   (Patterns 1–2 play the right notes).

## Bug 1 — CONFIRMED: a MIDI step with velocity OFF must be silent

Stock behavior (requirement, observed on verified stock 1.60 in the emulator, MIDI track
with default velocity 100; guest-console `MIDI seq output type=6` lines, identical across
loops; each event on both out ports):

| Step | File locks | Stock sends | Meaning |
|---|---|---|---|
| NOTE 53, vel 100 | `0:53 4:100` | `NOTEON(53,100)` … `NOTEON(53,0)` | sounds at 100 |
| NOTE 54, vel 100 | `0:54 4:100` | `NOTEON(54,100)` … `NOTEON(54,0)` | sounds at 100 |
| NOTE 89, vel 0 (OFF) | `0:89 4:0` | `NOTEON(89,0)` … `NOTEON(89,0)` | SILENT (vel-0 Note On) |
| NOTE 89, no vel lock | `0:89` | `NOTEON(89,100)` … `NOTEON(89,0)` | sounds at track default |

So: an explicit velocity lock of 0 mutes the step; an absent lock uses the track default;
an explicit N plays N. Stock writes OFF as an explicit `0` word in slot 4 of a FULL
(type 15) record — never a cleared word.

DriftOS 0.0.5 gets the import right and the playback wrong:

- Import keeps the 0: slot 4 → `LockSlot::MidiVelocity`, raw
  (`src/services/interop/sp16/Importer.cpp:60`, `MidiVelocity` codec), clamped 0–127 by
  the `midi.velocity` spec (`src/params/catalogue.def:246`, `specialValue = 0` = OFF).
  Pinned by `tests/unit/services/test_interop_import.cpp:123` (`0.0` lock survives).
- Playback drops it: `src/engine/midi_rt/MidiOutGen.cpp:423-424` resolves a 0 lock to the
  trigger velocity (127 for imported steps — the importer never sets a MIDI cell velocity)
  and plays the note. `src/engine/midi_rt/OutScheduler.cpp:77` clamps `vel < 1` to 1, so
  silence is unreachable downstream. Sample tracks have the `kZeroVelocity` path
  (`src/engine/seq/PatternBuilder.cpp:116-120` → `Sequencer` zero-lock fade); MIDI has no
  equivalent. No test covers a `MidiVelocity` lock of 0 at playback.

Constraint (do not break): track-level velocity OFF with NO step lock means "use the
incoming velocity" — pinned by `tests/unit/midi/test_appendix_a.cpp`, case "A.4 VELOCITY:
OFF, 1-127, default 100; OFF = the pad / step velocity". The mute must key off the
presence of a step lock equal to 0.0, not off the resolved value.

Suggested fix (agent decides the exact shape): when the step carries an explicit
`MidiVelocity` lock of 0.0, schedule no MIDI note for it. Sending nothing is preferred
over sending NOTEON vel 0: it is equivalent on the wire for any receiver, and it keeps
the `OutScheduler` clamp as a safety net instead of working around it. Mind the AS-1
path (`pitchesOf` mono flag) and the MIDI-FX chain (an OFF step should not feed it).

Suggested tests: an engine-level test that builds a MIDI step with a `MidiVelocity` 0.0
lock and asserts no Note On is emitted, plus the neighboring cases (no lock → track
default; lock 100 → 100). Fixture for import-level coverage:
`tests/interop/synthetic/veloff.json` (added on this branch; Chromatic, midimode 0, the
four steps above). Generate with
`python3 tools/prj-dump/prj-synth.py tests/interop/synthetic/veloff.json OUT_DIR`
and check the decoded steps with `tools/prj-dump/prj-dump.py OUT_DIR/.../VelOff.prj
--steps` before asserting on the import.

## Bug 2 — NOT reproduced: Phrygian imports fine here

`Phrygian` matches `kScales[3]` byte-exactly
(`src/services/interop/sp16/StockNames.h:161-166`) and the importer's loose matcher maps
it to type 3 (`src/services/interop/sp16/Importer.cpp:620-644`, applied to MIDI at :656);
the model order matches (`src/model/Scales.h`). Round-trip is exact: the exporter writes
`kScales[type]` back and `scalePosition = 60 + midiFirstPadDegree(0, degreeOffset)`
(`src/model/Scales.h:108`). Nothing in the 0.0.5 import path turns Phrygian into
Chromatic, and 20 of the 22 `kScales` spellings were verified byte-exact against stock
1.60's own strings (see findings 4–5 for the other two).

Fixture: `tests/interop/synthetic/veloff-phrygian.json` (added on this branch; identical
to `veloff.json` except `scaleTypeMidi: "Phrygian"`). Import must yield
`midiScale.type == 3` with no `unknown scale` line in the `MigrationReport`. If you
reproduce Chromatic with THIS fixture, the bug is above the importer — look at
`store::openBundle` re-import/staleness logic, `ProjectSidecar`, and the SET SCALE
binding (`midi.scale.type`, `src/gui/screens/setscale/SetScaleScreen.cpp`). Otherwise the
reporter's symptom needs their file (loose end 1).

## Finding 3 — stock quirk (no DriftOS action): stock 1.60's MIDI SET SCALE UI garbles Phrygian

On verified stock 1.60, a MIDI track with `scaleTypeMidi='Phrygian'` shows `M. PENTA`
with a collapsed pad map (F4 F4 F4 F#4 / F#4 ×8 / …), while a stock re-save keeps the
`Phrygian` value untouched — the data path is fine, only the UI mapping is wrong.
Isolated by changing one string in a stock-saved file (JapaneseMiyakobushi→Phrygian,
position/root kept): same garble. The same file's MinorPentatonic (`m. PENTA`, root
D#5) and JapaneseMiyakobushi (`JP MIYAKO`) tracks display cleanly. Seen on three
independent files (patched synth, stock re-save, patched stock save).

Implication: a genuine stock-1.60 unit most likely did NOT produce the reporter's file
with a working Phrygian display — ask which firmware wrote it (stock 1.60 vs a
community 1.6x build). Not tested: the sample-track (ScaleSetting) Phrygian display.

## Finding 4 — small DriftOS bug (suggested): stock spells it "MajotrBlues"

Stock 1.60's scale strings include `MajotrBlues` (transposed "o", observed in the 1.60
binary's rodata next to the other 19 scale strings). DriftOS `kScales` says
`MajorBlues`, so a MajorBlues track imports as Chromatic with `unknown scale`.
Suggested fix: accept `MajotrBlues` as an additional spelling mapping to the same index
(`Importer.cpp:620-644`), with a synthetic-JSON test (`scaleTypeMidi: "MajotrBlues"` →
type 14, no `unknown scale`). This alias is additive and zero-risk if unused. Confirm
against a stock-saved MajorBlues file when the bench is available (emulator flow in the
appendix); do not "fix" the export spelling — the exporter must keep writing the
spelling real files use.

## Finding 5 — open, BLOCKED without firmware: scale #11 "Diminish" has no stock string

No `Diminish`/`Diminished` standalone string exists in the 1.60 binary (only
`CombinationDiminish` plus display/picture variants). Any file using scale 11 imports as
Chromatic today, and the true stock spelling is unknown. Do not guess: needs a
stock-saved file using scale 11 (set it in the emulator, save, decode — appendix).

## Loose ends

1. The reporter's `.prj` (asked twice, never provided). Settles bug 2's Chromatic
   symptom: read its `ScaleSettingMidi.scaleTypeMidi` / `scalePosition` / `rootNote` and
   which firmware wrote it (`versionNo`, soundness of the tree). If it says `Phrygian`,
   reproduce with `veloff-phrygian.json` and look above the importer.
2. `veloff.json` has not been through the `[.private]` round-trip gate: the Docker run
   died (exit 137) when its container went away under machine load. Re-run
   `tests_services "[.private]"` with `tests/interop/private/` pointed at generated
   fixtures (or wait for an idle machine) and confirm zero report lines plus an empty
   unedited-export diff.
3. CoreMIDI endpoint capture got zero bytes in every attempt (bridges `ready`, firmware
   sending per the guest console). The console was the better instrument and is all the
   evidence uses; if you need endpoint capture, that path needs debugging first.
4. Track-level velocity OFF combined with step locks on stock (e.g. track OFF + step
   lock 100, track OFF + step OFF) was not measured. The suggested fix does not need it,
   but a thorough test matrix does.
5. Sample-track `ScaleSetting` Phrygian display on stock was not tested (finding 3
   covers the MIDI screen only).

## Appendix A — how the stock behavior was verified (bench, for reruns)

Build `sp16-dev` (research) + firmware `sp16-1.60-ff1cc60c4b6e` (verified stock 1.60),
`--ephemeral`, project on a FAT stick image (`./sp16 usb create/add --image ... --dest
Projects`), `--midi`. Drive with `./sp16 ctl` (`touch`, `turn selector`, `press
selector`, `snapshot`); confirm dialogs need touch sweeps, not selector. MIDI OUT is
gated by firmware settings — enable with
`python3 emulator/menu/sync_source.py --build sp16-dev usb-note-out` (OCR-confirmed),
else PLAY emits nothing. Read firmware MIDI output from the session's `console.txt`
(`MIDI seq output type=6 ... note=N velocity=V`, ALSA NOTEON; each event on two ports).
Save back to the stick with PROJECT → SAVE and decode with
`tools/prj-dump/prj-dump.py FILE --steps`. The Dec 7 stock reference files used for
scale spellings live beside the emulator build (`build/stock-scale-names-check/`;
scales JapaneseMiyakobushi, MinorPentatonic, CombinationDiminish, RagaGamanasrama —
all byte-exact matches for `kScales`).

## Appendix B — files on this branch (beyond `v0.0.5-alpha`)

- `docs/handoff/og16-midi-veloff-phrygian.md` (this file)
- `tests/interop/synthetic/veloff.json` — Chromatic MIDI track, note1 53 @ track vel
  100; steps F3@100, F#3@100, F6@OFF (explicit 0), F6@no-lock. Loaded by explicit name
  only; inert until a test references it.
- `tests/interop/synthetic/veloff-phrygian.json` — same with `scaleTypeMidi: Phrygian`.

Boundary note: no firmware-derived content on this branch — no `.prj`/`.upd`/keys/disk
images/screenshots/disassembly. The fixtures are clean-room JSON written for this
investigation; the "MajotrBlues" lead is flagged for file confirmation before any fix
relies on it.
