# tools/

Helpers the build, CI and the tests call. Shell entry points (unit build, armel check, smoke boots) live in `scripts/`;
run everything from the repository root.

| Folder | What |
| --- | --- |
| `lint/` | CI checks: `check-deps.py` (layer rules), `lint-specifics.py` (OS headers, OS macros, literal counts), `rt-lint.py` (real-time rules), `check-readme-themes.py` (the README opens on one Home frame per theme) |
| `gen/` | generators: `gen_theme.py` (theme header from the spec's and the app's tokens, run by the build), `gen_app_info.py` (app-info note, run by the build), `gen_image.py` (a PNG as raw pixels the program carries: the DRIFTOS backdrop, run by the build), `gen_atlas.py` (glyph atlases in `resources/atlas/`, run by hand) |
| `launch-transition/` | the VHS transition a launcher can play while DriftOS starts, and the first-frame handoff (`README.md`; C, built for its test only) |
| `prj-dump/` | reference project reader / synthesiser (the interop tests' fixtures) |
| `sixteen-dump/` | canonical JSON dump of a project (C++, built by `tools/CMakeLists.txt`) |
| `universal-drift.py` | UNIVERSAL PROJECT LOADING: what changed in freesp16, LiveSP16 and SP-16 APP since the revisions in `src/services/universal/upstreams.tsv` (`--fetch`, `--bump APP`; [guide](../src/services/universal/README.md#when-another-app-changes)) |
| `quick-tests.py` | the quick check: builds and runs only the tests a change touches (`--list` shows which, `--help` how they are chosen); the full suite stays `ctest --preset <preset>` |
| [`driftos-setup/`](driftos-setup/README.md) | desktop guided installer; one Mac universal build, Windows and Linux builds, file-level backup/recovery and tests, required in every new sampler release |
| `stick-package.py`, `bundled-plugins.tsv`, `bundled-bootmenu.tsv`, `retired-plugins.tsv` | package the unit executable, pinned VHS boot menu and CLAP releases and write checksums through `scripts/stick-package.sh` |

## Stick package and documentation

Run `scripts/stick-package.sh --identity` to print the app name and version. After a unit build,
`scripts/stick-package.sh` creates the stick ZIP, sampler, LV2 and Serd notices, boot menu archives and checksum file in
`deliverables/package/`. The [Setup guide](driftos-setup/README.md#install-a-downloaded-build) explains
which files to select from the `stick-package` CI artifact.

The packager writes `INSTALL.txt`, `BOOTMENU.txt`, `PLUGINS.txt` and `RETIRED.tsv` under `driftos-data/driftos-docs/`.
Check the generated instructions against the [README](../README.md#run-on-the-sp-16) and
[Quest](../docs/quest/README.md#chapter-01-start-from-a-stick). The interactive manual lives in the source tree.

The source link in Web Display and `INSTALL.txt` uses the matching release archive for a tagged build
and the exact commit for a GitHub Actions development build. The release source archive preserves the
link in `SOURCE-URL.txt`. For a custom build, set `DRIFTOS_SOURCE_URL` to the HTTP or HTTPS location of its
matching source when configuring CMake or running `scripts/unit-build.sh`. Set the same value when
packaging. Use `scripts/stick-package.sh --source-url` to check the resolved link.

The stick packager verifies the ZIP and CLAP SHA-256 pins, validates all paths against the sp16plugins stick rules,
and installs the release's `PluginDocs/` contents.
For older releases, the optional `docs_folder` column identifies a separate `Plugins/<Name>-docs/` folder
that the stick ZIP moves into the shared `PluginDocs/` at the stick root. It accepts the release's install,
readme and third-party notices and its `licenses/` tree there. Leave the column empty for releases whose
support files need to stay beside their plug-in. The verified download cache is in `build/plugins/`.
Set `PLUGINS_FROM` to a folder containing the named release ZIPs, or set `OFFLINE=1` to build from local ZIPs and
the cache. The stick includes Reverie’s [Chord Pads](../docs/chords.md) as `Chords/MIDI.tsv`.
Set `MIDI_CHORD_SETS` to use a different bank in a custom build.
Setup updates the bundled file. Personal sets in `Chords/User.tsv` stay with the library.

`RETIRED.tsv` is a copy of `retired-plugins.tsv`: the old file names of plug-ins and their documents, with their
replacements and the SHA-256 of the released versions. A package may still hold a file under its old name, but never
beside its replacement. [Setup](driftos-setup/README.md#existing-libraries-and-recovery) removes an old file only when
the package holds its replacement. The scanner ranks the same old plug-in names last (`kRetiredFiles` in
`src/plugin/scan/Scanner.cpp`).

The packager also installs the pinned VHS boot menu as `autoexec.bin` at the root of the stick ZIP
(`bundled-bootmenu.tsv`, [how it is pinned](launch-transition/README.md#install-the-prebuilt-boot-menu)). It checks the
menu's ZIP, its `autoexec.bin` and its source archive against their SHA-256 pins, and refuses an app without the
first-frame flag or with another name or ID, for which the menu would show its plain splash. The menu's ZIP and
source archive are written beside the stick ZIP and listed in the checksum file. Their verified download cache is
in `build/bootmenu/`; `BOOTMENU_FROM` names a folder containing both files.
