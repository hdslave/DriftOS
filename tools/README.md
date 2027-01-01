# tools/

Helpers the build, CI and the tests call. Shell entry points (unit build, armel check, smoke boots) live in `scripts/`;
run everything from the repository root.

| Folder | What |
| --- | --- |
| `lint/` | CI checks: `check-deps.py` (layer rules), `lint-specifics.py` (OS headers, OS macros, literal counts), `rt-lint.py` (real-time rules), `check-readme-themes.py` (the README opens on one Home frame per theme) |
| `gen/` | generators: `gen_theme.py` (theme header from the spec's and the app's tokens, run by the build), `gen_app_info.py` (app-info note, run by the build), `gen_image.py` (a PNG as raw pixels the program carries: the DRIFTOS and CLOUD POP backdrops and the Bubble Pop frames, run by the build), `gen_atlas.py` (glyph atlases in `resources/atlas/`, run by hand) |
| `prj-dump/` | reference project reader / synthesiser (the interop tests' fixtures) |
| `sixteen-dump/` | canonical JSON dump of a project (C++, built by `tools/CMakeLists.txt`) |
| `universal-drift.py` | UNIVERSAL PROJECT LOADING: what changed in freesp16, LiveSP16 and EMBER16 since the revisions in `src/services/universal/upstreams.tsv` (`--fetch`, `--bump APP`; [guide](../src/services/universal/README.md#when-another-app-changes)) |
| `quick-tests.py` | the quick check: builds and runs only the tests a change touches (`--list` shows which, `--help` how they are chosen); the full suite stays `ctest --preset <preset>` |
| [`driftos-setup/`](driftos-setup/README.md) | source of the desktop installer that shipped up to 0.0.7; no longer built or released |
| `stick-package.py`, `bundled-plugins.tsv`, `shipped-plugins.tsv`, `retired-plugins.tsv` | package the unit executable, the [launcher](https://github.com/PimpMySP16/sp16-bootloader) and the pinned CLAP releases and write checksums through `scripts/stick-package.sh` |

## The release ZIPs

Run `scripts/stick-package.sh --identity` to print the app name and version. After a unit build,
`scripts/stick-package.sh` creates the DriftOS ZIP, the manuals' ZIP, the sampler program, the LV2 and Serd notices and a
checksum file in `deliverables/package/`. The [README](../README.md#development-builds) explains how to use the
`stick-package` CI artifact.

`driftos-<version>.zip` holds `package.txt`, `autoexec.bin` (the launcher), `app/` and `plugins/`.
[The release ZIP](../docs/release-zip.md) says what each is and what the launcher does with it. `app/` has the program,
`app.ini`, `LICENSES.txt`, `splash.png`, `MIDI/presets.tsv` and `Chords/MIDI.tsv`, and `plugins/`
only `.clap` files. The packager refuses any other path, and `scripts/stick-package.sh --check-zip <zip>` checks a finished ZIP; CI runs it again on the release.

`driftos-<version>-docs.zip` holds the manual, `INSTALL.txt`, `PLUGINS.txt`, `LICENSES.txt`, the audio check and a folder
with the documents of each plug-in. Check the generated instructions against the [README](../README.md#run-on-the-sp-16) and
[Quest](../docs/quest/README.md#chapter-01-start-from-a-stick). The interactive manual lives in the source tree.

The source link in Web Display and `INSTALL.txt` uses the matching release archive for a tagged build
and the exact commit for a GitHub Actions development build. The release source archive preserves the
link in `SOURCE-URL.txt`. For a custom build, set `DRIFTOS_SOURCE_URL` to the HTTP or HTTPS location of its
matching source when configuring CMake or running `scripts/unit-build.sh`. Set the same value when
packaging. Use `scripts/stick-package.sh --source-url` to check the resolved link.

The stick packager verifies the ZIP and CLAP SHA-256 pins, validates all paths against the sp16plugins stick rules,
and puts the release's `.clap` in `plugins/`, its documents in the manuals' ZIP and its licenses in `LICENSES.txt`. It
leaves out a plug-in's own `INSTALL.txt`, which is about adding the plug-in by hand.
For older releases, the optional `docs_folder` column identifies a separate `Plugins/<Name>-docs/` folder
with the documents. It accepts the release's install,
readme and third-party notices and its `licenses/` tree there. A bundled plug-in has to be a single `.clap` file: the
packager refuses one that needs other files beside it. The verified download cache is in `build/plugins/`.
Set `PLUGINS_FROM` to a folder containing the named release ZIPs, or set `OFFLINE=1` to build from local ZIPs and
the cache. The ZIP includes Reverie’s [Chord Pads](../docs/chords.md) as `app/Chords/MIDI.tsv`.
Set `MIDI_CHORD_SETS` to use a different bank in a custom build.
An update replaces the bundled file. Personal sets in `Chords/User.tsv` are in the library, `data/driftos/`.

The launcher puts the plug-ins in the stick's shared `Plugins/`. In `package.txt` the packager writes for each its SHA-256
and the earlier versions it may replace, as `old` lines. These come from two lists.

- `shipped-plugins.tsv` has the SHA-256 of every version that was ever pinned. A file in `Plugins/` with any other content
  is the user's own, and the launcher leaves it alone. The packager refuses a pin that is missing from this list.
- `retired-plugins.tsv` has the old file names of plug-ins and their documents, with their replacements and the SHA-256 of
  the released versions. A package may still hold a file under its old name, but never beside its replacement. The scanner
  ranks the old names last (`kRetiredFiles` in `src/plugin/scan/Scanner.cpp`).

The packager puts `boot/autoexec.bin` at the root of the ZIP. `boot/` is a submodule, which
`git submodule update --init` fetches. The packager refuses one that is missing, that differs from the
checksum in `boot/autoexec.txt`, or that was made from another state of `boot/`
([how to make it](https://github.com/PimpMySP16/sp16-bootloader#build-autoexecbin)). `LAUNCHER_FROM` names another folder with both files.
`--without-launcher` makes `driftos-<version>-without-launcher.zip` for tests: CI does that for a branch, never for a
tag. It only updates a stick that has the launcher already, and `--check-zip` refuses it as a release.
