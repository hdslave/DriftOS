# hdslaveOS-SP16

hdslaveOS-SP16 is an open-source sampler and groovebox for the Pioneer DJ TORAIZ SP-16 and Linux. It runs
from a USB stick through the [boot menu](https://github.com/freesp16/bootmenu). It continues the v2 code from
[hdslaveOS-16](https://github.com/hdslave/hdslaveOS-16) and [freesp16](https://github.com/freesp16/freesp16).

[Releases](https://github.com/hdslave/hdslaveOS-SP16/releases) ·
[Issues](https://github.com/hdslave/hdslaveOS-SP16/issues) · [Contributing](CONTRIBUTING.md)

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), MIDI and TORAIZ AS-1 tracks.
- A step sequencer with parameter locks, retriggers, micro-offsets, swing and real-time recording.
- 16 scenes of 16 patterns, pattern chains and an arranger.
- A mixer with sends, separate outputs, headphone cue and the analog-filter loop.
- Two insert effects per track plus send and master effects (chorus, flanger, phaser, EQ, filter, delay, reverb,
  lo-fi, compressor, distortion, ducker), an LFO per track, sampling and time-stretch.
- Opens the projects and samples made with the instrument's own software.

## Plug-in tracks, effects, and workflow

- **PLUGIN tracks and PLUGIN FX** (hdslave's v2 port, on freesp16's `feat/plugin-tracks`): CLAP instruments on
  tracks and CLAP effects in FX1, FX2, SEND and MASTER, their parameters on the encoders, PRESETS with user presets,
  and RENDER AUDIO with the plug-ins as they play. Plug-ins and user presets live in folders named after no app
  ([below](#plug-in-presets)).
- **The bundled plug-ins**: the stick package carries hdslave's CLAP plug-ins ([below](#bundled-plug-ins)).
- **Themes**: HDSLAVE, the default, and SP-16 CLASSIC beside freesp16's DARK and LIGHT ([below](#themes)).
- **Eight more insert effects** from tristantinus's SP-16 APP, ported with the author's permission: CHANNEL EQ,
  TRANSIENT, TAPE ECHO, LIMITER, RING MOD, TREMOLO, AUTO PAN and AUTO WAH, on FX1 and FX2 of every track (not on SEND
  or MASTER, as in the SP-16 APP).
- **Delays**: in DIGITAL, turning TIME crossfades to the new time instead of fading the echo out and back in; a new
  MODE option offers TAPE, where the read head glides to the new time, so the echo bends in pitch, and each repeat
  gets darker.
- **Track swap**: TRACK SETTING swaps two tracks of a scene, with their patterns' columns, as one undo step and
  without a break in what plays; PLUGIN instruments and inserts move with their tracks.
- **Pads and keys**: every track's pad lights, empty or not, and a muted one is off (MUTE LED BRIGHTNESS in
  UTILITY › PADS & STRIP keeps it lit at a level you choose); the STOP key is lit while the transport is stopped;
  TRACKS goes back to HOME from any other screen.
- **CPU TEMP** (UTILITY › DISPLAY) shows the CPU temperature in the status row, where the platform has a sensor.
- **TRACK MENU**: the envelope thumbnail keeps each knob on its own scale, so it no longer jumps while you turn.
- **Live takes**: an edit, undo, swap or OPEN that would replace the track of an unsaved take or one still recording
  is refused, with a message, and UNLOAD puts back the track's sample from before the take.
- **MIDI**: the clock follower (technopop47's, from freesp16 PR 13) keeps the clock's tempo through late, lost and
  catch-up ticks and pauses in the clock; a MIDI port that stops taking data no longer plays its queued notes all at
  once when it comes back, and its Stop and Note-Offs still go out.
- **Standby through the boot menu**: POWER and AUTO STANDBY write everything, check each write, then let the boot
  menu release the stick before the power goes ([below](#run-on-the-sp-16)).
- **Launch transition**: the app tells a launcher when its first frame is on the screen, so a transition played over
  the start-up can end then ([the handoff](tools/launch-transition/README.md)).
- **For developers**: `tools/quick-tests.py` builds and runs only the tests a change touches, and CI also makes the
  unit build and its stick package.

## Themes

UTILITY › DISPLAY › THEME offers four looks:

- **HDSLAVE** (the default on a fresh start): hdslave's skin for the SP-16 display, on the stock display's layout
  (header keys, pad grid, square keys, the stock cursor), with violet inks, sixteen track colours and hdslave's flare
  as the backdrop.
- **SP-16 CLASSIC**: a grey-blue theme with muted accents.
- **DARK** and **LIGHT**: freesp16's own themes. A theme saved before stays as it was.

The flare and the logo are hdslave's artwork, all rights reserved; see [THIRD_PARTY.md](THIRD_PARTY.md).

## Run on the SP-16

Download `autoexec.bin` from the [boot menu releases](https://github.com/freesp16/bootmenu/releases) and the
stick ZIP from [hdslaveOS-SP16 releases](https://github.com/hdslave/hdslaveOS-SP16/releases). Put the boot menu
at the root of a FAT32 USB stick, then unzip the stick package there. For an app-only install, use the release's
`hdslaveos-sp16` executable in place of the ZIP.

```text
USB stick/
├── autoexec.bin
├── hdslaveos-sp16
├── hdslaveos-sp16.conf        optional boot-menu settings
├── hdslaveos-sp16-data/       created by the boot menu
│   └── hdslaveos-sp16/       projects, samples, and app settings
├── Plugins/                   optional CLAP plug-ins
└── Presets/Plugins/           shared plug-in user presets
```

1. Start the SP-16 without the stick and wait for the stock software to reach its home screen.
2. Insert the stick. When the boot menu appears, turn **SELECT** to **hdslaveOS-SP16** and press it to launch.

The boot menu uses the executable's filename as the app ID, so `freesp16` and `hdslaveos-sp16` can sit side by
side on one stick and open separate projects and settings. It reads `hdslaveos-sp16.conf` as `key=value` lines
and passes those settings as `HDSLAVEOS_SP16_<KEY>` environment variables. The ELF note supplies the displayed
name, version, and icon. See the [boot menu app documentation](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md).

To update, replace `hdslaveos-sp16` on the stick with the new executable. The rear **POWER** button and **AUTO
STANDBY** use the boot menu's checked standby handoff. With an older boot menu that lacks the handoff, the app
shows a message and stays on.

### Move projects from hdslaveOS-16

With the instrument off, back up the stick. Copy v2 projects and samples from `freesp16-data/freesp16/` into
`hdslaveos-sp16-data/hdslaveos-sp16/`. Copy any boot-menu settings you want to reuse from `freesp16.conf` into
`hdslaveos-sp16.conf`. Export v1 projects as SP-16 `.prj` files from the old app and import them here. If a project
uses externally linked samples, keep those files in place or relink them after copying.

Plug-ins and their presets can stay in the shared `Plugins/` and `Presets/Plugins/` at the stick root. For an
older stick layout, copy `freesp16-data/freesp16/Plugins/` and `freesp16-data/freesp16/Presets/Plugins/` to
those shared locations.

## Bundled plug-ins

hdslaveOS-SP16's packages carry hdslave's own CLAP plug-ins in their SP-16 builds. The stick package,
`hdslaveos-sp16-<version>-stick.zip`, holds the app and the plug-ins laid out for the USB stick: unzip it at the root of the
stick, next to `autoexec.bin`. The plug-ins land in `Plugins/` at the root of the stick, each plug-in's documentation
and licences beside them, and `hdslaveos-sp16-data/hdslaveos-sp16-docs/PLUGINS.txt` lists every plug-in with its release and
hashes.

| Plug-in | Kind | SP-16 build | Source |
|---|---|---|---|
| Anvil | percussion synth with an 8-step sequencer | 0.10.0 | [hdslave-Anvil-Synth](https://github.com/hdslave/hdslave-Anvil-Synth/releases/tag/v0.10.0) |
| Cortex Filter | stereo morphing filter effect with a filter sequencer | 0.3.5 | [hdslave-Cortex-Filter](https://github.com/hdslave/hdslave-Cortex-Filter/releases/tag/v0.3.5) |
| Reverie | pad and chord synth | 0.4.4-sp16.18 | [hdslave-Reverie-Synth](https://github.com/hdslave/hdslave-Reverie-Synth/releases/tag/v0.6.6) |
| Slink | bass synth with a generative step sequencer | 0.9.11 | [hdslave-Slink-Synth](https://github.com/hdslave/hdslave-Slink-Synth/releases/tag/v0.9.11) |

Each is pinned in `tools/bundled-plugins.tsv` by its release asset and the SHA-256 of the ZIP and the `.clap`.
`scripts/stick-package.sh` (after `scripts/unit-build.sh`) runs `tools/bundle-plugins.py`, which fetches the ZIPs,
checks both hashes, that each `.clap` is a 32-bit soft-float ARM object and that the program's app-info note carries
the version of `project()` in `CMakeLists.txt`, and writes the stick ZIP reproducibly to `deliverables/package/`, with
the program and their SHA-256s. Offline, give it the ZIPs with `PLUGINS_FROM=<folder>` (and `OFFLINE=1`). To move a
plug-in to a new release, replace its row.

## Plug-in presets

Open **PRESETS** on a PLUGIN track or a PLUGIN FX slot. **SAVE PRESET…** saves the plug-in's sound under a name; it
is listed under **USER** for the same plug-in in every project on the stick, and insert, send and master slots share
one library. User presets are kept in `Presets/Plugins/` at the root of the stick, beside `Plugins/`. Neither folder
is named after an app, so any app on the stick that hosts CLAP plug-ins the same way finds the same plug-ins and
presets; copy `Presets/Plugins/` to another stick, with the matching plug-ins, to take the library along. A project
keeps its own copy of its plug-ins' settings when it is saved, so changing a preset later leaves saved projects as
they were.

## Run on the Linux desktop

The same app runs natively on Linux x86-64 in an 800 × 480 window, with ALSA audio (PipeWire and PulseAudio work
through `default`), the computer keyboard laid out like the panel and the mouse as the touch screen. See the
[Linux guide](https://freesp16.github.io/install/linux/) for the key map and settings.

## Build

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker for the hardware build. For the
desktop build on Debian / Ubuntu: `libasound2-dev libx11-dev libxext-dev libxi-dev libegl-dev libgles-dev` (Wayland:
also `libwayland-dev libxkbcommon-dev wayland-protocols`).

```bash
git clone https://github.com/hdslave/hdslaveOS-SP16.git
cd hdslaveOS-SP16
cmake --preset linux-gcc
cmake --build --preset linux-gcc -j8
ctest --preset linux-gcc -j8
deliverables/linux-gcc/hdslaveos-sp16
```

Build and package for the SP-16 with the cross-toolchain image described in [toolchain/Dockerfile](toolchain/Dockerfile).

```bash
scripts/unit-build.sh
scripts/stick-package.sh
```

Every build copies its programs (the app and `sixteen-dump`) to `deliverables/<build>/` (`deliverables/linux-gcc`,
`deliverables/unit-armel`, …); Release builds copy them stripped, and `build/<build>/` keeps the originals with their
debug info.

The hardware build runs in a Docker cross toolchain (`toolchain/Dockerfile`: GCC 11, Debian wheezy armel sysroot) and
checks that the binary needs nothing newer than glibc 2.13. CI runs lint, Linux and headless tests, an SDK
build, and the unit package. A version tag creates a draft release with the stick package, the executable,
the exact tagged source archive, and SHA-256 checksums.

### Desktop settings

Use `--key=value`, environment variables such as `HDSLAVEOS_SP16_WINDOW_SCALE=1.6`, or a settings file
passed as `--config=/path/to/hdslaveos-sp16.conf`. Run `hdslaveos-sp16 --help` for the full list. Desktop
projects and settings use the `hdslaveos-sp16` subdirectory of the corresponding XDG data and config paths.

| Setting | Values |
|---|---|
| `display` | `x11`, `wayland` (the default when `WAYLAND_DISPLAY` is set), `none` |
| `window_scale` | `1` (800 × 480) or `1.6` (1280 × 768); by default the largest that fits the screen |
| `render` | `soft` (default) or `gles2` (OpenGL ES 2 through EGL) |
| `audio_device` | a device id from `--list_audio`, `jack`, or `file:<path.wav>` to record the output in real time |
| `screenshot` | write the last frame (PPM) when the app quits |

On the desktop, **Ctrl + mouse wheel** plays the touch strip (releasing Ctrl lifts the finger), **F11** is the strip's
MODE and **F12** its HOLD.

## Source layout

| Folder | What's in it |
|---|---|
| `src/base` | threads, real-time helpers, OS wrappers, logging |
| `src/model`, `src/params`, `src/edit` | the data model, the parameter catalogue, commands and undo |
| `src/dsp`, `src/fx`, `src/engine` | DSP kernels, the effects and the real-time audio engine (voices, mixer, sequencer) |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK, USB audio interfaces |
| `src/domain`, `src/services` | the instrument's operations; sample library, projects, stock import / export, rendering |
| `src/surface`, `src/gui` | the panel's controls; screens, popups, widgets and the renderers |
| `src/plugin` | the CLAP host |
| `src/hal`, `src/platform` | the hardware interfaces and their implementations: `imx6` (the instrument), `linux` (the desktop), `headless` |
| `src/app` | the composition root |
| `tests/` | unit, snapshot, golden audio and benchmark tests |
| `sdk/sp16-clap` | the plug-in SDK (MIT) |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `packaging/` | build, packaging and checks |

`src/` is the include root. Modules register themselves, so new screens, effects and controllers don't require
editing shared files; `tools/lint/check-deps.py` and `tools/lint/rt-lint.py` enforce the dependency rules between modules and the
real-time rules of the audio thread.

## Contributing

Report bugs and propose changes in [this project's issues](https://github.com/hdslave/hdslaveOS-SP16/issues).
Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a pull request.

## Credits

The v2 base is from [freesp16](https://github.com/freesp16/freesp16). Thanks to technopop47 for the v2 rewrite and
the MIDI clock follower. The eight SP-16 APP effects are tristantinus's designs, ported with the author's
permission. The themes, bundled plug-ins, and other additions are hdslave's. See the Git history for contributors.

## License

The application is [AGPL-3.0-only](LICENSE) and the [plug-in SDK](sdk/sp16-clap) is MIT. See
[LICENSING.md](LICENSING.md) and [THIRD_PARTY.md](THIRD_PARTY.md) for source and dependency licenses.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. This project is
independently maintained.

## hdslave plug-in license

The bundled plug-ins are under the hdslave Plug-in License, not this repository's licences. You may use these plug-ins
to make, perform, record and sell music, including paid client work, without royalties or credit to hdslave. You may
share complete, unchanged official releases for free with their notices intact. Selling the software, including it in
a paid product or subscription, or distributing a modified version requires prior written permission from hdslave.
Third-party components keep their own licenses. [Full plug-in license](LICENSE-hdslave-plugins.txt).
