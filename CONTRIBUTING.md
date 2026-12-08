# Contributing

Bug reports, ideas and pull requests for DriftOS are welcome. Open an issue in this repository to discuss larger changes.

- **Bugs:** open an issue here with the app version, the platform (SP-16 or Linux), and steps to reproduce it.
  For an SP-16 report, attach `bootmenu.log` from the stick. It includes the app's output.
- **Pull requests:** small, focused changes with tests are easiest to review. Branch and PR CI runs lint, the CLAP SDK
  check, focused app, plug-in and sync tests, boot smoke tests, and the unit build and stick packager. The stick job
  also checks the executable and runs selected OS, panel and codec tests under QEMU with a Cortex-A9 CPU. Version
  tags and manual CI runs also run the full host test suites. For local unit checks, run `scripts/unit-build.sh`
  followed by `scripts/armel-check.sh sp16-toolchain:v2-gcc13 --smoke`.
- **Audio thread:** new audio-path code adds a benchmark under `tests/bench/` and stays within its time budget. No
  allocation, locks or I/O on the audio thread: the tests and `tools/lint/rt-lint.py` check this.
- **Modules:** a module only depends on the modules below it (`tools/lint/check-deps.py`). New screens, effects and
  controllers register themselves instead of editing shared files.
- **README:** the opening image stays `.github/screenshots/home-themes.gif`, one Home frame for every theme in
  `kTheme`. `tools/lint/check-readme-themes.py` checks this.
- **Commit messages:** an imperative subject of at most 72 characters; the body says why.
- **No firmware:** never commit firmware, keys, update files, disk images, recordings of the instrument or anything
  derived from disassembly. Test data is generated.

## License of contributions

By submitting a contribution, you license it under AGPL-3.0-only. Contributions under `sdk/sp16-clap`
are under [MIT](sdk/sp16-clap/LICENSE). You retain copyright in your work. Include the source and license
notices for any third-party material you are allowed to contribute.
