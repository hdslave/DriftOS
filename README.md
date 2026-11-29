# hdslaveOS-16

hdslave's own build of [freesp16](https://github.com/freesp16/freesp16), the free, open-source sampler and groovebox
app for the Pioneer DJ TORAIZ SP-16. It is freesp16's v2 rewrite with hdslave's features on top: plug-in tracks and
plug-in effects, the bundled hdslave plug-ins, two more themes, eight more insert effects and the fixes listed below.
Like freesp16, it runs on the instrument from a USB stick, without flashing or changing anything on the instrument,
and on the Linux desktop.

**This fork: [github.com/hdslave/hdslaveOS-16](https://github.com/hdslave/hdslaveOS-16)**
([releases](https://github.com/hdslave/hdslaveOS-16/releases), [issues](https://github.com/hdslave/hdslaveOS-16/issues))
· **freesp16: [github.com/freesp16/freesp16](https://github.com/freesp16/freesp16)**, its website and user guide
[freesp16.github.io](https://freesp16.github.io) ([source](https://github.com/freesp16/freesp16.github.io)) ·
**Chat:** [Discord](https://discord.gg/DedpwtE6EK)

hdslaveOS-16 keeps freesp16's program name and files: on the stick the program is still `freesp16`, with its
`freesp16-data/` folder and `freesp16.conf`, so a stick set up for freesp16 takes it as it is. The boot menu lists it
as hdslaveOS-16 with hdslave's logo. The rest of this page is freesp16's, with this fork's parts added.

![The home screen](.github/screenshot.png)

What freesp16 does:

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), MIDI and TORAIZ AS-1 tracks.
- A step sequencer with parameter locks, retriggers, micro-offsets, swing and real-time recording.
- 16 scenes of 16 patterns, pattern chains and an arranger.
- A mixer with sends, separate outputs, headphone cue and the analog-filter loop.
- Two insert effects per track plus send and master effects (chorus, flanger, phaser, EQ, filter, delay, reverb,
  lo-fi, compressor, distortion, ducker), an LFO per track, sampling and time-stretch.
- Opens the projects and samples made with the instrument's own software.

## What hdslaveOS-16 adds

They come from this fork's branches, each merged into its `main` on top of freesp16's v2. Some are also offered to
freesp16 as pull requests; until freesp16 takes them they are this fork's alone.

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
  menu release the stick before the power goes ([below](#install-on-the-instrument)).
- **Launch transition**: the app tells a launcher when its first frame is on the screen, so a transition played over
  the start-up can end then ([the handoff](tools/launch-transition/README.md)).
- **For developers**: `tools/quick-tests.py` builds and runs only the tests a change touches, and CI also makes the
  unit build and its stick package.

## Themes

UTILITY › DISPLAY › THEME offers four looks:

- **HDSLAVE** (the default on a fresh start): hdslave's skin for the SP-16 display, on the stock display's layout
  (header keys, pad grid, square keys, the stock cursor), with violet inks, sixteen track colours and hdslave's flare
  as the backdrop.
- **SP-16 CLASSIC**: the stock display's look in the same layout, with a grey-blue palette and none of HDSLAVE's
  artwork; HOME is drawn as the stock display draws it.
- **DARK** and **LIGHT**: freesp16's own themes. A theme saved before stays as it was.

The flare and the logo are hdslave's artwork, all rights reserved; see [THIRD_PARTY.md](THIRD_PARTY.md).

## How it runs on the instrument: the boot menu

freesp16 does not replace the instrument's software. It is started by the
**[boot menu](https://github.com/freesp16/bootmenu)**, a separate community project: an `autoexec.bin` that the
instrument runs from a USB stick when the stick is plugged in. The boot menu shows the apps it finds on the stick and
the official software, and starts the one you choose.

```
USB stick (FAT32)
├── autoexec.bin       the boot menu (from github.com/freesp16/bootmenu)
├── freesp16           this app: the hardware build, a plain ARM executable
├── freesp16-data/     created for the app: its projects, samples and settings (in freesp16-data/freesp16/)
├── Plugins/           CLAP plug-ins (.clap), shared with every app on the stick that hosts them
├── Presets/Plugins/   the plug-ins' user presets, created with the first one saved, shared the same way
├── freesp16.conf      optional settings
├── freesp16.ini       optional: how the menu lists and starts it
└── bootmenu.log       written by the boot menu
```

How the two fit together (the menu's side:
[docs/apps.md](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md)):

- The boot menu lists every compatible executable (32-bit ARM, armel, glibc 2.13 or older) in the stick's root or
  in `apps/`, by its content, not its name. The id is the file name without `.bin`, `.elf`, `.app` or `.enc`:
  `freesp16` for the release file. A copy renamed `freesp16-v2` is its own app, with its own `freesp16-v2-data/` and
  `freesp16-v2.conf`, so two builds can share a stick.
- freesp16 carries its name, version and 128 × 128 icon in an ELF note (`.note.appinfo`, generated by
  `tools/gen/gen_app_info.py` from `resources/icons/app-icon.png`), so the menu shows them without running the app.
  This fork's note names it hdslaveOS-16 with hdslave's logo; the file and its id stay `freesp16`.
  The note's `FRM1` flag tells a launcher that plays a transition over the start-up that freesp16 creates the file
  named in `BOOTMENU_FRAME_READY` once its first frame is on the screen, so the launcher can lift the transition then
  ([the handoff and a VHS renderer](tools/launch-transition/README.md)).
- When you start it, the menu exits and freesp16 gets the screen, the panel and the audio to itself, running from a
  RAM copy. Its data folder is `/root/data/<id>`, which the menu maps to `<id>-data/<id>/` on the stick, so nothing
  is written to the instrument's internal memory. The `key=value` lines of `<id>.conf` on the stick reach the app as
  `<ID>_<KEY>` environment variables (`FREESP16_AUDIO_PERIOD` for `audio_period=` in `freesp16.conf`), which it
  reads as its settings; the command line (`args=` in `freesp16.ini`) wins over them.
- The menu also runs on the DJS-1000. freesp16 is for the SP-16 only: started on another unit (`BOOTMENU_UNIT`), it
  quits before touching the panel and the menu comes back.
- When freesp16 quits, the boot menu comes back. The menu remembers the last app and starts it on its own after a
  short countdown next time.
- The menu can also run a copy encrypted with the unit's key (`freesp16.enc`, made with the menu's
  `tools/encrypt-app.py`); it is decrypted into RAM and listed as **ENCRYPTED**.

The app still reads the projects and samples made with the stock software, on the instrument and in a
`PIONEER DJ SAMPLER` folder on any stick.

## Install on the instrument

1. Format a USB stick as **FAT32**.
2. Download `autoexec.bin` from the [boot menu's latest release](https://github.com/freesp16/bootmenu/releases/latest)
   and hdslaveOS-16's `freesp16`, or its stick package with the bundled plug-ins, from
   [this fork's releases](https://github.com/hdslave/hdslaveOS-16/releases) (CI attaches both to a draft release for
   each version tag), or build it, see below: `deliverables/unit-armel/freesp16`. freesp16's own build is in
   [freesp16's releases](https://github.com/freesp16/freesp16/releases/latest).
3. Copy both files to the **root** of the stick. Keep the name `autoexec.bin` exactly; `freesp16` may be renamed (the
   name, without `.bin`, `.elf`, `.app` or `.enc`, names its data folder and settings file).
4. Switch the instrument on without the stick and wait for the home screen of the stock software.
5. Plug the stick in. The boot menu appears after a few seconds: turn **SELECT** to choose hdslaveOS-16 (the file
   `freesp16`), push it to start.

To switch the instrument off, press the **POWER** button on the back, as with the stock software: freesp16 saves its
state, unsaved changes and preferences, checks each write and quits, and the boot menu then releases the stick and
powers the instrument down (AUTO STANDBY takes the same way). If a write fails, the instrument stays on and the
screen says why; press POWER again once it is fixed. This needs a boot menu with the standby handoff (it passes
`BOOTMENU_STANDBY_READY`; freesp16 writes that receipt and exits with status 76): with an older one, POWER only shows
a message and the instrument stays on. At the next start the project reopens where you left it, unsaved changes
included (they stay unsaved until you SAVE).

To update freesp16, copy a new `freesp16` over the old one; `freesp16-data/` stays. To go back to the stock software,
choose it in the boot menu, or remove the stick and switch the instrument off and on. The
[installation guide](https://freesp16.github.io/install/hardware/) on the website has screenshots and troubleshooting.

## Bundled plug-ins

hdslaveOS-16's packages carry hdslave's own CLAP plug-ins in their SP-16 builds. The stick package,
`freesp16-<version>-stick.zip`, holds the app and the plug-ins laid out for the USB stick: unzip it at the root of the
stick, next to `autoexec.bin`. The plug-ins land in `Plugins/` at the root of the stick, each plug-in's documentation
and licences beside them, and `freesp16-data/freesp16-docs/PLUGINS.txt` lists every plug-in with its release and
hashes. Projects, samples, presets and settings already on the stick stay. Plug-ins and user presets of earlier
versions were in `freesp16-data/freesp16/Plugins/` and `freesp16-data/freesp16/Presets/Plugins/`: move them to
`Plugins/` and `Presets/Plugins/`.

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
git clone https://github.com/hdslave/hdslaveOS-16.git
cd hdslaveOS-16
cmake --preset linux-gcc && cmake --build --preset linux-gcc -j8 && ctest --preset linux-gcc -j8
tools/quick-tests.py --preset linux-gcc                     # only the tests a change touches (--list shows which)
deliverables/linux-gcc/freesp16                             # the desktop app
scripts/unit-build.sh                                       # the hardware build -> deliverables/unit-armel/freesp16
scripts/stick-package.sh                                    # its stick ZIP with the bundled plug-ins -> deliverables/package/
scripts/smoke-boot.sh build/linux-gcc/src/app/freesp16 --display=none   # boots, plays a test tone into a WAV file
```

Every build copies its programs (the app and `sixteen-dump`) to `deliverables/<build>/` (`deliverables/linux-gcc`,
`deliverables/unit-armel`, …); Release builds copy them stripped, and `build/<build>/` keeps the originals with their
debug info.

The hardware build runs in a Docker cross toolchain (`toolchain/Dockerfile`: GCC 11, Debian wheezy armel sysroot) and
checks that the binary needs nothing newer than glibc 2.13. CI (`.github/workflows/ci.yml`) runs the layer and lint
checks (`tools/lint/`), the desktop and headless builds with their tests and the boot smoke check; in hdslaveOS-16 it
also makes the unit build and its stick package, and attaches them to a draft release for a version tag.

### Desktop settings

Settings are `key=value` lines in `~/.config/freesp16/freesp16.conf`, environment variables with the `FREESP16_`
prefix (for example `FREESP16_WINDOW_SCALE=1.6`) or `--key=value` on the command line (`freesp16 --help` lists them
all):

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

Bug reports and ideas about this fork's own features go to its [issues](https://github.com/hdslave/hdslaveOS-16/issues).
Everything else is freesp16's: see [CONTRIBUTING.md](CONTRIBUTING.md), open an
[issue](https://github.com/freesp16/freesp16/issues) there or talk to us on [Discord](https://discord.gg/DedpwtE6EK).

## Credits

hdslaveOS-16 is built on [freesp16](https://github.com/freesp16/freesp16) and its contributors' work; freesp16's v2
rewrite, which this fork now follows, is technopop47's, as is the MIDI clock follower it builds on. The eight SP-16
APP effects are tristantinus's designs, ported from the SP-16 APP with the author's permission. The themes, the
bundled plug-ins and the other additions above are hdslave's.

## License

freesp16 is dual-licensed: AGPL-3.0-only ([LICENSE](LICENSE)), free of charge, or a paid commercial licence for
products that cannot follow the AGPL. Making and selling music with it needs no commercial licence. See
[LICENSING.md](LICENSING.md) for what each covers and how to buy one. The plug-in SDK
([`sdk/sp16-clap`](sdk/sp16-clap)) is MIT. Fonts and other components are listed with their licences in
[THIRD_PARTY.md](THIRD_PARTY.md).

This is an independent community project. It is not affiliated with or endorsed by Pioneer DJ or AlphaTheta.
TORAIZ and SP-16 are their trademarks, used here only to say which hardware this runs on. No firmware, firmware data
or factory content is included, and nothing is written to the instrument's firmware.

## hdslave plug-in license

The bundled plug-ins are under the hdslave Plug-in License, not this repository's licences. You may use these plug-ins
to make, perform, record and sell music, including paid client work, without royalties or credit to hdslave. You may
share complete, unchanged official releases for free with their notices intact. Selling the software, including it in
a paid product or subscription, or distributing a modified version requires prior written permission from hdslave.
Third-party components keep their own licenses. [Full plug-in license](LICENSE-hdslave-plugins.txt).
