# Contributing

Bug reports, ideas and pull requests for DriftOS are welcome. Open an issue in this repository to discuss larger changes.

- **Bugs:** open an issue here with the app version, the platform (SP-16 or Linux), and steps to reproduce it.
  For an SP-16 report, attach `bootmenu.log` from the stick. It includes the app's output.
- **Pull requests:** small, focused changes with tests are easiest to review. Branch and PR CI runs lint, the CLAP SDK
  check, focused app, plug-in and sync tests, boot smoke tests, a Linux Release build, and the unit build and stick
  packager. Headless CI also checks project recovery, interchange, audio files and queue counters. The stick job
  checks the executable and runs selected OS, panel and codec tests under QEMU with a Cortex-A9 CPU. Version tags and
  manual CI runs also run the full host and ARM test suites. In the sanitizer builds (`linux-gcc`, `headless`), a
  sanitizer report fails the test that triggers it. For local unit checks, run `scripts/unit-build.sh`
  followed by `scripts/armel-check.sh sp16-toolchain:v2-gcc13 --smoke`.
- **Audio thread:** new audio-path code adds a benchmark under `tests/bench/` and stays within its time budget. No
  allocation, locks or I/O on the audio thread: the tests and `tools/lint/rt-lint.py` check this.
- **Modules:** a module only depends on the modules below it (`tools/lint/check-deps.py`). New screens, effects and
  controllers register themselves instead of editing shared files.
- **README:** the opening image stays `.github/screenshots/home-themes.gif`, one Home frame for every theme in
  `kTheme`. `tools/lint/check-readme-themes.py` checks this.
- **Commit messages:** an imperative subject of at most 72 characters; the body says why.
- **No firmware:** never commit firmware, keys, update files, disk images, recordings of the instrument or anything
  derived from disassembly. Test data is generated. One exception, the owner's: 2000 MODE's amp envelope
  (`src/model/Mode2000Envelope.*`, `src/engine/mod/Mode2000AmpEnvelope.*` and
  `tests/unit/engine/test_mode2000_envelope.cpp`) is ported from VMPC2000XL, which models
  the MPC2000XL firmware's envelope timing ([docs/2000-mode.md](docs/2000-mode.md), [THIRD_PARTY.md](THIRD_PARTY.md)).
  It covers that envelope only.

## Updating a bundled plug-in

1. Check the published SP-16 release and the commit its tag points to. Download the exact ZIP.
2. Verify the ZIP and the single ARM `.clap` inside it. Record both SHA-256 digests, the version, tag,
   asset name and documentation folder in [the bundle manifest](tools/bundled-plugins.tsv).
   Verify the license file too. A separate notices file needs its own digest in the final column.
3. Update the [release table](README.md#install-clap-plug-ins) and any affected license references.
   For roster changes, update chapter 05 in [Quest](docs/quest/README.md) and the
   [web manual](docs/quest/index.html). Keep the release and development lists distinct.
4. Run `python3 tests/unit/app/test_stick_package.py` and package a matching unit executable with
   `scripts/stick-package.sh`. Check `driftos-data/driftos-docs/PLUGINS.txt` inside the stick ZIP
   against the downloaded binaries and notices.

## Before tagging a release

1. Record the candidate commit SHA. In GitHub Actions, run the **ci** workflow manually on its branch.
2. Check `gh run view RUN_ID --json headSha,event,conclusion` for that run. Confirm the exact SHA,
   a `workflow_dispatch` event and a successful result, including the full host and ARM suites and Setup.
   A branch push runs a smaller set of tests.
3. Tag the verified commit by SHA. If the candidate changes, run the checks again before tagging.
   Wait for the tag workflow to finish release packaging and create the draft.

## Release requirement: DriftOS Setup

Every new tagged release (including previews) must ship the desktop Setup applications alongside the stick ZIP:

- `DriftOS-Setup-macOS-universal.zip` (Intel and Apple Silicon in one app)
- `DriftOS-Setup-Windows-x64.exe`
- `DriftOS-Setup-Linux-x64.tar.gz`
- `driftos-setup.sha256` (checksums for all three downloads)

The tag's CI builds and smoke-tests these downloads and blocks the draft release if any are missing. Run the
[installer tests](tools/driftos-setup/README.md#maintenance) when changing the installer or stick package layout.
Before publishing, check the draft contains the four named assets, test fresh and populated disposable sticks,
verify interrupted-update recovery and boot on real SP-16 hardware, and document platform signing status.
Keep the [Quest Markdown manual](docs/quest/README.md), [web manual](docs/quest/index.html), and generated stick
`INSTALL.txt` aligned with the Setup workflow. Do not publish an incomplete asset set or silently fall back to
replacing entire folders.

## License of contributions

By submitting a contribution, you license it under AGPL-3.0-only. Contributions under `sdk/sp16-clap`
are under [MIT](sdk/sp16-clap/LICENSE). You retain copyright in your work. Include the source and license
notices for any third-party material you are allowed to contribute.
