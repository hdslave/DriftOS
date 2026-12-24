# UNIVERSAL PROJECT LOADING

DriftOS opens projects saved by other SP-16 apps. This folder holds all of it, so it can be updated on its own
whenever one of those apps changes.

| App | Its projects | Read by |
| --- | --- | --- |
| [freesp16](https://github.com/freesp16/freesp16) | `.sixteen` bundles in its data folder on the stick, and SAVE TO USB's `freesp16-projects/` | `sources/Freesp16.cpp`, `sources/Freesp16Family.cpp` |
| [LiveSP16](https://github.com/labestiaroot/livesp16) (labestiaroot) | `.sixteen` bundles in its data folder | `sources/LiveSp16.cpp`, `sources/Freesp16Family.cpp` |
| [EMBER16](https://github.com/spember16/ember16) (tristantinus) | stock `.prj` files with its extras inline and in `<name>.prj.sp16x`, and `.tpkg` and `.scn` packages | `sp16app/TristanSidecar.cpp`, called by the stock importer in `services/interop/sp16` |

Only EMBER16's own-design features are read, ported with its author's permission.

`upstreams.tsv` pins the revision of each app that its rules were last checked against.

## What the user sees

OPEN lists the other apps' projects next to this app's, with the app's name as the badge (FREESP16, LIVESP16). Opening
one reads it where it is and saves it as a new project in this app's Projects folder, by the same crash-safe save as
any other (`services/store/AtomicWriter`): the new project appears complete or not at all, and the next start finishes
or removes a save that was cut short. A failed import leaves nothing in Projects. The save writes the converted parts
and an independent copy of every other file of the original. OPEN waits while a SAVE is still writing. A bundle that
is a link is not listed. A link inside one is not followed: a manifest or part that is a link refuses the import, and
any other link is left out of the copy with a note. The other app's bundle is never written, and nothing is recovered
in its folder.

The copy's `source/universal-import.txt` lists what was lost, what was approximated and what is kept differently. That
includes the original's own damage (a part that could not be read is lost; one whose checksum did not match but which
still read is approximate), and the project's learned MIDI controls and touch-strip targets on a knob whose meaning
changed. The log gets a one-line summary.

A project the other app imported from a stock file gets its VOLUME and SEND AMOUNT step locks as the unit reads them,
as this app's own older stock imports do (`store::openBundle`): freesp16 and LiveSP16 read the stock file's words 13
and 15 the other way round, as this app's importers before version 12 did. A VOLUME or SEND AMOUNT lock added by hand
in the other app trades places too. The report says in how many scenes they traded places. OFFSET, which freesp16 and
LiveSP16 count in 1/24 step, is doubled to this app's 1/48 by the same store rule as this app's own older projects; a
whole step (±24) becomes ±47, the most OFFSET reaches here, with a note. SWING, which they count in % of a step, shows
as the unit's % by the same store rule as this app's own older projects (three times the number, the same timing),
with a note; a stock import of theirs keeps the stock file's number. Once this app saves a project, its mark
(`ProjectSettings::stockSwing`) stays through their saves: a SWING changed there is read as the unit's %.

EMBER16's extras add their notes to the stock import's report, from the `.prj` and from `<name>.prj.sp16x`. A note
the second pass finds again is not repeated. Every setting of EMBER16 that this app does not use is in that report, by
its name, also one that a later EMBER16 adds: any `sp16app…`, `sp16x…` or `Sp16x…` name the reader does not know. The
screen says it once after opening, as "EMBER16 settings that DriftOS does not use: …". The bundle keeps the original foreign sidecar in
`source/foreign.prj.sp16x` for SAVE AS PACKAGE. The separate `source/original.prj.sp16x` is the DriftOS copy used
when refreshing an import. Its fingerprint accounts for the sample paths after unpacking. An unchanged foreign
sidecar can still fail its own app's fingerprint check after stock fields or sample paths change.

SAVE AS PACKAGE keeps the original properties of imported projects. `sp16app/TristanUpdate.cpp` then compares each of
EMBER16's settings in the package with the project: one that DriftOS changed gets the new value, and one that cannot
hold it is removed and counted in the save's message. Settings this app does not know stay as they are, and none is
added that the original did not have.

Both apps load the same CLAP plug-ins, so EMBER16's PLUGIN tracks open as PLUGIN tracks with their plug-in and its sound.
`sp16app/TristanPlugins.cpp` reads them and writes a changed sound back into the package. EMBER16 finds a plug-in by its
file, which this app does not store: a track whose plug-in was changed here has to be given one again there.

The DriftOS settings go into the package as `driftosExtrasV1`, with a copy of the stock project they belong to. When the
project comes back edited by EMBER16 or by stock firmware, the importer compares it with that copy: a part nobody else
changed has DriftOS's settings, and a changed one its newest value. A package of an earlier release has no copy; the
`.tpkg` beside the project serves as one. Without either, the settings of an edited project cannot be matched: they are
left out, and the screen says so. EMBER16 also keeps a copy of `driftosExtrasV1` in its sidecar, which is read when the
project itself has none. Refreshing a native import also checks the archived project's content ID and keeps the existing
save if that file changed or the archived settings could not be read.

## How a bundle is read

- **Only the import converts.** OPEN of a bundle in freesp16's or LiveSP16's folder (`importBundle`) reads it through
  the adapter, into a copy. Every other open (`app::Document`: this app's Projects and System folders, its USB
  project folders, autosave and resume) reads a bundle exactly as before this facility, with no adapter. A build of
  this app before v0.0.3 kept the other apps' members it did not know through its own saves, and v0.0.2 told users
  to copy their hdslaveOS-16 projects into its folder: no content can prove which app saved such a part last, so a
  project in this app's folders is never converted in place. To convert one, OPEN it from the other app's folder.
- **The writer mark.** Every manifest entry this app writes carries entry keys 5 (`"DriftOS"`) and 6 (the mark's
  revision). An entry without the mark was written by another app, or by this app before the mark existed. The other
  apps keep an entry's extra keys when they carry a part over and drop them when they rewrite it, so in a bundle this
  app saved and another app then edited, only the parts that app rewrote are unmarked: the import converts those and
  reads the marked ones as they are.
- **Who wrote each unmarked part** (`Adapter.cpp`, `Detect.cpp`):
  1. The folder it was found in decides (`Sources.cpp`, `sourceFolders()`): the import's case.
  2. Without a folder (no caller in the app today) each part's own content decides. A part is theirs only when it
     shows a shape only freesp16 or LiveSP16 writes and this app has dropped on every save since v0.0.3. Every other
     part may be one this app saved last, so it is read as this app's. That holds for a part that shows a value of
     theirs this app keeps through its own save (the pad AREA, kept unread; DIRECT OUT 3–12, read into MASTER KEY
     FOLLOW unchecked) too: such values only say which app of the pair the converted parts are.
- **Converting.** The store's `ChunkAdapter` hook (`services/store/Bundle.h`) runs only for an open that passes an
  adapter, which only the import does. `marked()` hears of each marked part. `observe()`, `decide()`, `convert()` and
  `finish()` run only when some part is unmarked.
  - `convert()` rewrites the raw CBOR tree before it is decoded: tags whose meaning differs, and values the model
    would drop.
  - `finish()` applies each app's laws to the decoded project: envelope times, LFO rate, effects that differ.
  - Each part gets its own report, and the reports are merged in part order, so the same bundle always gives the same
    report.

The laws and tag numbers of each app are in the header comment of its rules file. Read that before changing it.

## Files

| File | What it holds |
| --- | --- |
| `Universal.h` / `.cpp` | the public API (`OpenAdapter`, `importBundle`, `otherAppProjects`, `Report`) and the import |
| `Adapter.cpp` | which app wrote each part, and the dispatch to that app's rules |
| `Detect.cpp` | the shapes that only this app writes |
| `Sources.h` / `.cpp` | the other apps' folders and the per-app dispatch |
| `RawTree.h` | helpers for raw CBOR trees, with tags taken from this app's own model fields |
| `sources/<App>.cpp` | one app's tags and laws; `Freesp16Family.cpp` holds what freesp16 and LiveSP16 share |
| `sp16app/` | EMBER16's extras on the stock project tree |
| `upstreams.tsv` | each app's rules files, its source, its pinned revision and the paths of it that define its format |

The tests are `tests/unit/universal/` (target `tests_universal`), the OPEN case in
`tests/unit/app/test_frame_project.cpp` and the ctest `universal: upstreams table`. Their foreign bundles are written
the way the other app writes them: its tags, and no writer mark.

## When another app changes

Run the drift check from the checkout's root. `--fetch` adds a missing remote fetch-only, with push disabled.

```sh
tools/universal-drift.py --fetch
```

For each app with changes:

1. Read the listed commits, then the diff of the watched paths (`--diff`). Look for new or renumbered tags in
   `src/model/fields.def` and the model headers, changed laws (`EnvTime`, `LfoLaw`, `Scales`), new or reordered effects
   (`EffectRegistryOrder`, `fx/knobs/`), a changed bundle or folder layout (`services/store`, the README), and a
   change in how its stock importer reads words 13 and 15 (`services/interop/sp16/Importer`). Both apps read them the
   other way round at their pins and stamp importer version 3. An app that starts reading them as the unit does needs
   `Scene::stockMixerLocks` set on its imports' scenes in `OpenAdapter::finish`, so the store leaves them as they are.
   `origin.importer` alone cannot tell which app imported the file: this app stamped 3–11 too, and a project can pass
   from one app to another. Such a rule needs another sign of the importing app. Their OFFSET unit
   (`kOffsetsPerStep` in `src/engine/seq/Quantize.h`, 24 at their pins) is what makes the store's doubling right, and
   their SWING (`Sequencer::setSwing` in `src/engine/seq/Sequencer.cpp`, swing / 100 of a step at their pins) what
   makes its tripling right.
2. Update the app's rules file: its header comment first, then the code. Something this app cannot hold becomes a
   `Lost` note. Something it can only hold approximately becomes an `Approx` note.
3. Add a test to `tests/unit/universal/` that writes the new shape by hand and checks the conversion. Make sure it
   fails without the change.
4. Run the short checks.

   ```sh
   tools/quick-tests.py src/services/universal
   ```

5. Move the pin, and commit the rules, the test and the table together.

   ```sh
   tools/universal-drift.py --bump freesp16
   ```

A change that touches only paths the rules do not depend on still gets a pin bump, so the next check starts from it.
A checkout that is behind the pin is reported, not compared, and `--bump` only moves a pin forward.

## Adding an app

1. Add its folders to `sourceFolders()` in `Sources.cpp`, a value to `App` in `Universal.h` (with its name and badge),
   and its cases to the dispatch in `Sources.cpp`.
2. Write `sources/<App>.cpp` with its trace (the shapes that identify it), its raw conversion and its scene laws.
3. Add a row to `upstreams.tsv` and tests to `tests/unit/universal/`.

## Rules for this folder

- Only public sources, or what an app's author allows, go in. Nothing from firmware, disassembly or a private group.
- From EMBER16's public source only facts about its files are used, credited to tristantinus. Its code is not copied:
  parts of it reproduce the stock firmware.
- The stock importer's table (`services/interop/sp16`) is not changed from here.
- Never write the other app's files. OPEN always imports a copy.
