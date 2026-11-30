# tools/

Helpers the build, CI and the tests call. Shell entry points (unit build, armel check, smoke boots) live in `scripts/`;
run everything from the repository root.

| Folder | What |
| --- | --- |
| `lint/` | CI checks: `check-deps.py` (layer rules), `lint-specifics.py` (OS headers, OS macros, literal counts), `rt-lint.py` (real-time rules) |
| `gen/` | generators: `gen_theme.py` (theme header from the spec's and the app's tokens, run by the build), `gen_app_info.py` (app-info note, run by the build), `gen_image.py` (a PNG as raw pixels the program carries: the HDSLAVE backdrop, run by the build), `gen_atlas.py` (glyph atlases in `resources/atlas/`, run by hand) |
| `launch-transition/` | the VHS transition a launcher can play while hdslaveOS-SP16 starts, and the first-frame handoff (`README.md`; C, built for its test only) |
| `prj-dump/` | reference project reader / synthesiser (the interop tests' fixtures) |
| `sixteen-dump/` | canonical JSON dump of a project (C++, built by `tools/CMakeLists.txt`) |
| `quick-tests.py` | the quick check: builds and runs only the tests a change touches (`--list` shows which, `--help` how they are chosen); the full suite stays `ctest --preset <preset>` |
| `stick-package.py`, `bundled-plugins.tsv` | build the app executable, stick ZIP with four pinned CLAP releases, and checksums through `scripts/stick-package.sh` |


The stick packager verifies the ZIP and CLAP SHA-256 pins, validates all paths against the sp16plugins stick rules,
and installs the release's `PluginDocs/` contents.
For older releases, the optional `docs_folder` column identifies a separate `Plugins/<Name>-docs/` folder
that the stick ZIP moves into the shared `PluginDocs/` at the stick root. It accepts the release's install,
readme and third-party notices and its `licenses/` tree there. Leave the column empty for releases whose
support files need to stay beside their plug-in. The verified download cache is in `build/plugins/`.
Set `PLUGINS_FROM` to a folder containing the named release ZIPs, or set `OFFLINE=1` to build from local ZIPs and
the cache.
