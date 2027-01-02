# Contributing

Bug reports, ideas and pull requests for DriftOS are welcome. Open an issue in this repository to discuss larger changes.

- **Bugs:** open an issue here with the app version, the platform (SP-16 or Linux), and steps to reproduce it.
  For an SP-16 report, attach `data/bootmenu/log.txt` from the stick (`bootmenu.log` up to 0.0.7). It includes the app's output.
- **Pull requests:** small, focused changes with tests are easiest to review. Pushes to `main` and `v2/**` branches
  and pull requests run lint, the CLAP SDK check, focused app, plug-in and sync tests, boot smoke tests, a Linux
  Release build, and the unit build and stick packager. Headless CI also checks project recovery, interchange,
  audio files and queue counters. The stick job checks the executable and runs selected OS, panel and codec tests
  under QEMU with a Cortex-A9 CPU. Version tags and manual runs add the full host and ARM test suites,
  which a push to `main` builds without running them. Tests run side by side: tag a case `[serial]` when it watches
  the clock or uses a fixed network port, and write files to the temporary folder, which each test program has to
  itself, or to a folder that no other case uses.
  In the sanitizer builds (`linux-gcc`, `headless`), a sanitizer report fails the test that triggers it. For local
  unit checks, run `scripts/unit-build.sh` followed by `scripts/armel-check.sh sp16-toolchain:v2-gcc13 --smoke`.
- **Audio thread:** new audio-path code adds a benchmark under `tests/bench/` and stays within its time budget. No
  allocation, locks or I/O on the audio thread: the tests and `tools/lint/rt-lint.py` check this.
- **Modules:** a module only depends on the modules below it (`tools/lint/check-deps.py`). New screens, effects and
  controllers register themselves instead of editing shared files.
- **README:** the opening image stays `.github/screenshots/home-themes.gif`, one Home frame for every theme in
  `kTheme`. `tools/lint/check-readme-themes.py` checks this.
- **Commit messages:** an imperative subject of at most 72 characters; the body says why.
- **No firmware:** never commit firmware, keys, update files, disk images, recordings of the instrument, or
  code recovered through disassembly. MIDI chord banks may contain note numbers, chord labels, and pad
  assignments. The [license of contributions](#license-of-contributions) also applies to these banks.
  Test data is generated. One exception, the owner's: 2000 MODE's amp envelope
  (`src/model/Mode2000Envelope.*`, `src/engine/mod/Mode2000AmpEnvelope.*` and
  `tests/unit/engine/test_mode2000_envelope.cpp`) is ported from VMPC2000XL, which models
  the MPC2000XL firmware's envelope timing ([docs/2000-mode.md](docs/2000-mode.md), [THIRD_PARTY.md](THIRD_PARTY.md)).
  It covers that envelope only.

## Keeping DriftOS and DriftMix audio in sync

Use the **same branch name in both repositories** for shared changes. Both apps build offline from their
own source trees. [Shared audio sync](.github/workflows/slot-sync.yml) checks the proposed merge against
the matching companion revision. Without a matching branch, and for forks, the peer is the other app's
`main`. Push both branches before opening paired PRs, rerun after either side changes and merge the pair
together. The scheduled comparison catches a missing second merge. The required check keeps its original
name, **Compare DriftOS and DriftMix effect slots**.

Run from either checkout with both paths in this order. Local edits count.

```sh
python3 -B tools/lint/check_audio_sync.py /path/to/DriftOS /path/to/DriftMix
```

An offline build can also print its own ID with `python3 -B tools/lint/check_audio_sync.py --id DriftOS .`.
The SP-16 build script writes `driftos.audio` next to the executable in `deliverables/unit-armel`.
Run `sha256sum -c driftos.audio` in that directory before comparing the first line of the two files.
An unverified build can still run during development. Only compare verified IDs.
Record the printed audio pair ID and both Git revisions with listening tests. The ID covers the actual
sources and tests, including the reviewed differences. A matching version number on the two apps alone
does not establish audio parity.

### Carry a change across

For a change made in DriftMix, first preview the transfer. Choose a base from the **source** repository
where the two copies still agreed, usually the branch point. Use `--from DriftOS` for the other direction.

```sh
python3 -B tools/lint/check_audio_sync.py /path/to/DriftOS /path/to/DriftMix --from DriftMix --base origin/main
```

Repeat with `--write` to copy the changed shared files, then inspect both diffs and run the focused tests
in both apps. The transfer checks all candidates before copying. It refuses deletions and conflicting
edits, including uncommitted work. Resolve those by hand. The command never commits, pushes or merges.

### Shared code and app differences

- Keep the deck player, window, cue cache, interpolation, stretching, beat analysis, streaming, XY DSP,
  effect processors, mod matrix, pressure and LFO code identical. New files under the managed trees
  enter the comparison automatically. The slot check also follows DSP and SIMD dependencies.
- Keep the live controls, track counts, project formats, clock ownership and physical outputs of each app.
  DriftOS hosts sampler tracks and sequenced cues. DriftMix hosts four player strips, line input and two
  sends. Ducker exposes 16 track sources or four deck sources through the same processing.
- Existing differences are pinned in [audio_adapters.json](tools/lint/audio_adapters.json), one pair of
  content hashes per path in DriftOS / DriftMix order. A dash means the file exists on only one side.
  Review the complete diff before renewing an entry. Move common fixes to both sides first. For a deliberate
  host change, append `--review-adapter src/engine/Engine.cpp` to the local comparison, substituting the
  affected path and repeating the option for each reviewed file. Commit both lock updates. Identical files
  leave the list. A new difference needs an explicit policy review. The shared modulation stage and LFO
  and aftertouch setup still have to match inside their host files.
- Run `python3 -B tools/lint/test_audio_sync.py` and `python3 -B tools/lint/test_slot_sync.py` when
  changing the checker. Exercise the deck, XY, mixer, routing and DSP cases on both hosts before publishing.

## Updating a bundled plug-in

1. Check the published SP-16 release and the commit its tag points to. Download the exact ZIP.
2. Verify the ZIP and the single ARM `.clap` inside it. Record both SHA-256 digests, the version, tag,
   asset name and documentation folder in [the bundle manifest](tools/bundled-plugins.tsv).
   Verify the license file too. A separate notices file needs its own digest in the final column.
   Add the version and the `.clap` digest to [the list of shipped versions](tools/shipped-plugins.tsv) and never remove a
   line from it: the launcher tells its own copies on a stick from the user's by it.
   If the release renames its `.clap` or its documentation folder, add each old file to
   [the list of retired files](tools/retired-plugins.tsv) with its replacement: one line for every released version
   whose SHA-256 you can verify. The packager refuses a ZIP that holds both, and copies of DriftOS Setup already
   installed read the list from older ZIPs. Add the old `.clap` name to `kRetiredFiles` in `src/plugin/scan/Scanner.cpp`.
3. Update the [release table](README.md#install-clap-plug-ins) and any affected license references.
   For roster changes, check chapters 01 and 05 and the summary table in [Quest](docs/quest/README.md)
   and the [web manual](docs/quest/index.html). Keep the release and development lists distinct.
4. Run `python3 tests/unit/app/test_stick_package.py` and package a matching unit executable with
   `scripts/stick-package.sh`. Check `PLUGINS.txt` in the `-docs.zip` and `app/LICENSES.txt` in the ZIP
   against the downloaded binaries and notices.

## Before tagging a release

`boot/` is a submodule with the [SP-16 bootloader](https://github.com/PimpMySP16/sp16-bootloader), which DriftMix has too. Get it with
`git submodule update --init`. Change it there, never here, and pin one of its releases, for example with
`git -C boot fetch --tags && git -C boot checkout v4`. A release needs its `autoexec.bin` made from its current source, and
that takes the unit's key. The tag's run stops without it. [How to make it](https://github.com/PimpMySP16/sp16-bootloader#build-autoexecbin)

1. Check the version in `CMakeLists.txt` and the intended tag suffix. Run `scripts/stick-package.sh --identity`
   with that suffix in `SP16_RELEASE_SUFFIX`. Compare the README, both versions of Quest, the manual and
   the download links with the candidate. Keep development builds and published versions distinct. Leave
   screenshot captions tied to the revisions that produced them.
2. Record the candidate commit SHA. In GitHub Actions, run the **ci** workflow manually on its branch.
3. Check `gh run view RUN_ID --json headSha,event,conclusion` for that run. Confirm the exact SHA,
   a `workflow_dispatch` event and a successful result, including the full host and ARM suites.
   A branch push runs a smaller set of tests.
4. Extract the run’s **stick-package** artifact and verify its versioned checksum file. Its ZIP must not be a
   `-without-launcher.zip`: that run found `boot/autoexec.bin` missing or old, and the tag's would stop. Compare
   `INSTALL.txt` and `PLUGINS.txt` in the `-docs.zip` with the candidate docs and [manifest](tools/bundled-plugins.tsv).
   Check both ISC notices in the ZIP's `app/LICENSES.txt` and the standalone executable’s `driftos-<version>-lv2-notices.txt`.
   The manual run uses the base version. The tag workflow supplies any `-alpha`, `-experimental`, `-fix1` or `-fix2` suffix.
5. Tag the verified commit by SHA. If the candidate changes, run the checks again before tagging.
   Wait for the tag workflow to finish release packaging and create the draft.

## What a release contains

Every new sampler release, including previews, has exactly four files. More files confused people.

- `driftos-<version>.zip`, the one file people need. [The release ZIP](docs/release-zip.md) says what is in it. It has to
  work in two ways: unpacked onto an empty stick, and unopened in the folder `updates` of a stick in use. So nothing goes
  into it that DriftOS does not need to run, no manual, and never a folder that can hold a user's files, like
  `PIONEER DJ SAMPLER` or `data`. The packager refuses anything else in every build, and
  `scripts/stick-package.sh --check-zip <zip>` does again before a release.
- `driftos-<version>-docs.zip`: the manual, `INSTALL.txt`, the plug-ins' manuals and the audio check. For the computer, not
  for the stick.
- `driftos-<version>-source.tar.gz`. The sampler's Web Display and `INSTALL.txt` link to it.
- `driftos-<version>.sha256`, the checksums of the other three.

DriftOS never writes to its own folder in `apps`, because an update replaces all of it.

The launcher's source is `boot/` in the source archive. The sticks up to 0.0.7 carry an earlier boot menu, whose source is
in its own release, as `BOOTMENU.txt` on those sticks says. Never delete a boot menu release.

The tag's CI builds and tests the ZIPs and creates the draft release. The standalone
executable and its notices stay in the run's **stick-package** artifact.
Before publishing, check the draft contains exactly those four files. Follow the README's steps for a new stick
and for an update on disposable sticks, and boot both on real SP-16 hardware.
Keep the [README steps](README.md#run-on-the-sp-16), the [manual](docs/manual/Manual.md), the
[Quest Markdown manual](docs/quest/README.md), the [web manual](docs/quest/index.html) and the generated
`INSTALL.txt` aligned.

DriftOS Setup, the desktop installer that came with 0.0.7 and earlier releases, is no longer built or shipped. Its
[source](tools/driftos-setup/README.md) stays in the repository, and CI still runs its file safety tests, because people
still have copies. Those refuse later ZIPs before they write anything. Say so in the notes of the next release:
an old copy offers the new version and then refuses it.

## License of contributions

By submitting a contribution, you license it under AGPL-3.0-only. Contributions under `sdk/sp16-clap`
are under [MIT](sdk/sp16-clap/LICENSE). You retain copyright in your work. Include the source and license
notices for any third-party material you are allowed to contribute.
