# hdslaveOS-SP16

> **Work in progress.**

hdslaveOS-SP16 is an open-source sampler and groovebox for the Pioneer DJ TORAIZ SP-16 and Linux. The
application and its artwork are AGPL-3.0-only. On the SP-16 it runs
from a USB stick through the [boot menu](https://github.com/freesp16/bootmenu). It continues the v2 code from
[hdslaveOS-16](https://github.com/hdslave/hdslaveOS-16) and [freesp16](https://github.com/freesp16/freesp16).

[Releases](https://github.com/hdslave/hdslaveOS-SP16/releases) ·
[Issues](https://github.com/hdslave/hdslaveOS-SP16/issues) · [Contributing](CONTRIBUTING.md) ·
[LiveSP16 core tracking](UPSTREAM.md)

![SP-16 Classic Home with the 16-track pad grid](.github/screenshots/classic-home.png)

| SP-16 Classic Mixer (normal playback) | SP-16 Classic Mixer (solo view) |
| --- | --- |
| ![Classic Mixer during playback](.github/screenshots/classic-mixer.png) | ![Classic Mixer with tracks 2 and 11 soloed and track 6 muted](.github/screenshots/classic-mixer-solo.png) |

In the solo view, tracks **2** and **11** are soloed. Track **6** is muted, and a pale outline marks the other unmuted tracks.

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), MIDI and TORAIZ AS-1 tracks.
- A step sequencer with parameter locks, retriggers, micro-offsets, swing and real-time recording.
- 16 scenes of 16 patterns, pattern chains and an arranger.
- A mixer with sends, separate outputs, headphone cue and the analog-filter loop.
- Three insert effects per track plus send and master effects (chorus, flanger, phaser, EQ, filter, delay, reverb,
  lo-fi, compressor, distortion, ducker), an LFO per track, sampling and time-stretch.
- Opens the projects and samples made with the instrument's own software.

## Plug-in tracks, effects, and workflow

- **PLUGIN tracks and PLUGIN FX** (hdslave's v2 port, on freesp16's `feat/plugin-tracks`): CLAP instruments on
  tracks and CLAP effects in FX1, FX2, FX3, SEND and MASTER, their parameters on the encoders, PRESETS with user presets,
  and RENDER AUDIO with the plug-ins as they play. Plug-ins and user presets live in folders named after no app
  ([below](#plug-in-presets)).
- **LV2 hosting and plug-in DSP budget**: adapted from labestiaroot's [LiveSP16](https://github.com/labestiaroot/livesp16).
  LV2 instruments and effects appear in the existing PLUGIN selectors. On the SP-16, new assignments are checked
  against the audio load and active plug-in limit.
- **Themes**: HDSLAVE, the default, and SP-16 CLASSIC beside freesp16's DARK and LIGHT ([below](#themes)).
- **Nine more insert effects** from tristantinus's SP-16 APP, ported with the author's permission: CHANNEL EQ,
  TRANSIENT, TAPE ECHO, LIMITER, RING MOD, TREMOLO, AUTO PAN, AUTO WAH and PARAM EQ. Find them under SELECT FX in
  FX1, FX2, FX3, SEND, or MASTER. Hold SHIFT in CHANNEL EQ for HI CUT, LO FREQ, MID Q and HI FREQ, or in PARAM EQ for bands 3 and 4.
  Both pages are saved in native projects.
- **ANALOG FILTER CTRL** in FX1, FX2 or FX3 controls the SP-16’s existing analog filter route. Its knobs are
  **HP CUTOFF**, **DRIVE** and **ACTIVE**. Select any of the three on that track’s LFO destination page, or hold
  steps to lock a knob. ACTIVE switches on at the midpoint. The lowest-numbered track and then insert takes
  priority when several controllers are enabled. The mixer’s DRIVE and HP CUTOFF encoders edit the manual
  settings. Bypassing or removing all controllers returns the filter to those settings.
- **FX3** is a third insert in the track chain. Its six main controls support native step locks and modulation.
  MIDI CC 110–115 control FX3. Incoming channel and poly pressure on held MIDI notes feed the track's aftertouch routes.
- **Sample editing and CHOP**: SAMPLING/EDIT can normalize the whole file or selection, snap playback markers to zero
  crossings, and trim to a new copy with rebased slices and region locks. Open CHOP from FILES or BROWSE to export equal,
  BPM-grid, transient, or manually timed cuts to the Samples library. CHOP retains 16-bit and 24-bit PCM and exports
  MP3 slices as 24-bit WAV. In **EDIT SLICES → WAVEFORM**, tap SELECT and touch a slice, or turn the selector.
  START and END let you drag a boundary or nudge it one frame per detent. SPLIT inserts a cut in the selected slice.
  Pads 1–16 audition and select slices. Knob 5 moves the pad window one slice per detent. SHIFT + pad marks a slice.
  AUDITION plays up to 30 seconds of the processed result. STOP or BACK ends the preview.
  In EDIT, choose THIS SLICE, MARKED or ALL to apply reverse, pitch (−24 to +24 semitones), gain, fades or mono.
  Set SOURCE / GRID BPM before opening the editor, then enable TIME STRETCH to match the project tempo.
  Pitch preserves duration and tempo changes preserve pitch. TRIM SILENCE removes quiet ends below or at −60 dBFS
  after mono conversion and before reverse, pitch or tempo processing. Export one slice, the marked set or all slices.
  Set AFTER EXPORT to LOAD TO TRACK and choose a destination to join the exported slices with a playable SET SLICE grid
  (up to 64 slices and 64 seconds). MAKE KIT maps the first 16 exported slices, in order, to tracks 1–16 of the
  current scene. It skips non-sample tracks and slices longer than 64 seconds. Both actions ask before replacing
  samples and support one-step undo. The individual WAV files stay in the Samples library.
  FILES can normalize a long mono or stereo recording to a fresh 24-bit WAV at −0.1 dBFS.
  BACK cancels the operation. SAMPLING/EDIT blends gain across the edges of a normalized selection.
- **FILES** opens the internal sampler folder or the whole USB stick. BACK returns to the parent folder or the list of
  locations. FILES and BROWSE count the visible contents of each folder in the background.
  SYSTEM marks protected entries. Open one for the reason or to copy a file into a writable folder.
- **MIDI mixer**. On MIDI and AS-1 tracks, the first three MIXER encoders send volume, pan and send over MIDI.
  They default to CC 7, 10 and 91. Hold SHIFT to reassign a CC or turn it OFF. Each scene recalls its own settings.
  A control showing `--` stays silent until its first edit. The TRACK MENU tile and MIXER strip show note velocity and
  active pitches. Mirrored DIN and USB output counts once. The note bar turns red after four seconds held while stopped.
- **Mix routing**: press the selector on an audio MIXER track to choose a pre- or post-fader send, output, mute, or solo.
  Muting a MIDI or AS-1 track in STOP SOUND mode ends its external notes immediately, as does soloing another track.
  The FX MODE menu also sets where the send return enters. RENDER AUDIO exports each of the four stereo output pairs.
  In MIXER, SEND and MASTER keep their existing effects and also offer the track effects. TRACK DELAY is the
  insert delay adapted to the bus.
- **Recorded motion**: enable MOTION RECORD on the track, arm REC and play. Mixer, pitch and insert knob moves create
  continuous playback lanes. Open RECORDED LANES on the MOTION page to enable, disable or clear them.
- **Second LFO destination** shares the same waveform and has its own bipolar depth. Hold SHIFT on LFO for
  DESTINATION 2 and DEPTH 2.
- **Envelope and aftertouch routing** lives under LFO → SETTING. Audio tracks have ENV DEST and AT DEST
  with independent bipolar depths. ENV DECAY sets a retriggered decay time or follows the sample amp envelope at AMP.
  MIDI and AS-1 tracks offer live pad pressure under AT MODE (OFF, CHANNEL, or POLY).
- **TRACK MENU MIXER** shows the track meter and puts VOLUME, PAN and SEND on the encoders. Tap the focused
  card to open MIXER.
- **Master Key** is on BPM/QUANTIZE. Each track can use AUTO, FOLLOW or OFF in SET SCALE. A key change updates
  following tracks' scale roots together as one undoable edit.
- **Amp decay and sustain** are on the AMP ENVELOPE SHIFT page. DECAY OFF keeps the original attack, hold,
  and release. The Playback REVERSE control changes direction while a sample plays in OFF or RESAMPLE stretch mode.
- **Aftertouch mappings** in UTILITY → PADS let you assign up to eight destinations with independent bottom
  and top values. Enable AT MAPPINGS in the sample track's LFO settings to use the mappings during play.
  Pressure fades back to the track's normal settings on release. Scene import keeps the destination project's
  mappings and leaves conflicting imported mappings off.
- **Stock arranger rows** come across on import and export, including scene, pattern, repeats and fixed tempo.
- **Stock project sidecars** retain FX3, extra effects, modulation, Master Key, Drum Maps, and CC3/CC4 in packages. An
  adjacent sidecar matching the stock settings also restores these when opening a stock project file.
- **FLAC and MP3** can be browsed, previewed, and loaded alongside WAV and AIFF. Stock package export converts
  these compressed samples to WAV.
- **Ableton Link** is in UTILITY → SYNC. Select it for network tempo and phase, then enable start/stop sync if wanted.
- **MIDI CC3 and CC4** each have six assignable controls for 7-bit CC, 14-bit CC, or NRPN. Press the selector with
  SHIFT or tap a focused card to configure it. Put [midi.guide](https://midi.guide) CSVs in `MIDI/Guides/<Maker>/`
  in the app library or under `PIONEER DJ SAMPLER` on a stick. Pick INSTRUMENT GUIDE in the card's settings to
  find the addresses by name.
- **Drum Maps** are available in MIDI SET SCALE. Choose a pad with encoder 1 or touch, then set its MIDI note
  with encoder 3. In SCALE pad mode it plays the assigned note.
- **Files** in UTILITY → SYSTEM browses the library and removable storage. Mark files to copy or move them
  together. Rename and move show the affected native projects before relinking samples. Trash entries can
  be put back at their original paths. FIND UNUSED SAMPLES checks the open project, saved projects, and
  stock projects on mounted storage. IMPORT TO TRACK inserts a MIDI file into the selected track.
- **Tristan's version 1 sidecars** are read beside stock projects and inside stock packages. Supported FX,
  modulation, key and MIDI extensions are restored from matching units after a stock edit.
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
- **LiveSP16 v2 core**: labestiaroot's audio and display fixes, touch-strip REPEAT targeting, MIDI queue
  handoff, and return to the boot menu, adapted for hdslaveOS-SP16.
  [LiveSP16](https://github.com/labestiaroot/livesp16) · [Core tracking](UPSTREAM.md)
- **Shutdown through the boot menu**: rear POWER saves the open project for the next start, checks the writes, and
  lets the boot menu unmount the stick before cutting power ([below](#run-on-the-sp-16)).
- **VHS launch transition**: the optional VHS boot menu plays rolling VHS tracking, static, and a fade into HOME
  when the sampler's first frame is ready. [Install the VHS boot menu](#run-on-the-sp-16).
- **For developers**: `tools/quick-tests.py` builds and runs only the tests a change touches, and CI also makes the
  unit build and its stick package.

## Themes

UTILITY › DISPLAY › THEME offers four looks:

- **HDSLAVE** (the default on a fresh start): hdslave's skin for the SP-16 display, on the stock display's layout
  (header keys, pad grid, square keys, the stock cursor), with violet inks, sixteen track colours and hdslave's flare
  as the backdrop.
- **SP-16 CLASSIC**: a grey-blue theme with muted accents.
- **DARK** and **LIGHT**: freesp16's own themes. A theme saved before stays as it was.

In the HDSLAVE and SP-16 CLASSIC Mixers, tap a track number to mute it. Hold the number or tap it with
**SHIFT** to solo it.

The HDSLAVE backdrop and app icon are licensed under AGPL-3.0-only. See [LICENSING.md](LICENSING.md).

## Run on the SP-16

Download the [0.0.2 stick ZIP with Slink 0.9.21 and Reverie 0.4.4-sp16.23](https://github.com/hdslave/hdslaveOS-SP16/releases/download/v0.0.2/hdslaveos-sp16-0.0.2-stick-slink-0.9.21.zip).
For the VHS transition, take `autoexec.bin` from the optional `hdslaveos-sp16-vhs-bootmenu.zip` when listed among
the release assets. The regular menu with the power-off handoff is available from
[Boot menu v1.3.0 and later](https://github.com/freesp16/bootmenu/releases).
Put the chosen `autoexec.bin` at the root of a FAT32 USB stick, then unzip the stick package there. For an app-only
install, use the release's `hdslaveos-sp16` executable in place of the stick ZIP.

```text
USB stick/
├── autoexec.bin
├── hdslaveos-sp16
├── hdslaveos-sp16.conf        optional boot-menu settings
├── hdslaveos-sp16-data/
│   ├── hdslaveos-sp16/       projects, samples, and app settings
│   └── hdslaveos-sp16-docs/  app documentation
├── Plugins/                   optional CLAP plug-ins
├── PluginDocs/                shared plug-in manuals and licenses
└── Presets/Plugins/           shared plug-in user presets
```

1. Start the SP-16 without the stick and wait for the stock software to reach its home screen.
2. Insert the stick. When the boot menu appears, turn **SELECT** to **hdslaveOS-SP16** and press it to launch.

The boot menu uses the executable's filename as the app ID, so `freesp16` and `hdslaveos-sp16` can sit side by
side on one stick and open separate projects and settings. It reads `hdslaveos-sp16.conf` as `key=value` lines
and passes those settings as `HDSLAVEOS_SP16_<KEY>` environment variables. The ELF note supplies the displayed
name, version, and icon. See the [boot menu app documentation](https://github.com/freesp16/bootmenu/blob/main/docs/apps.md).

To update, replace `hdslaveos-sp16` on the stick with the new executable. Press the rear **POWER** button to save
the current session and shut down. The boot menu unmounts the stick before asking the panel to cut power.
If a save or the unmount fails, the unit stays on and reports the reason. The boot stick counts as a connected
USB device, so **AUTO STANDBY** is inhibited while the stick is inserted. To save and return to the boot menu,
choose **UTILITY › SYSTEM › EXIT TO BOOTMENU**
or hold **SHIFT + USB STOP** for 1.5 seconds. **USB STOP** still ejects other removable media and protects the
stick the app is running from.

### Move projects from hdslaveOS-16

With the instrument off, back up the stick. Copy v2 projects and samples from `freesp16-data/freesp16/` into
`hdslaveos-sp16-data/hdslaveos-sp16/`. Copy any boot-menu settings you want to reuse from `freesp16.conf` into
`hdslaveos-sp16.conf`. Export v1 projects as SP-16 `.prj` files from the old app and import them here. If a project
uses externally linked samples, keep those files in place or relink them after copying.

Plug-ins and their presets can stay in the shared `Plugins/` and `Presets/Plugins/` at the stick root. For an
older stick layout, copy `freesp16-data/freesp16/Plugins/` and `freesp16-data/freesp16/Presets/Plugins/` to
those shared locations.

## Install CLAP plug-ins

Stick packages built from this revision install the four SP-16 CLAP plug-ins below in `Plugins/`. You can also install an individual release on an existing stick.

| Plug-in | SP-16 release | Type |
|---|---|---|
| Anvil | [0.11.1](https://github.com/hdslave/hdslave-Anvil-Synth/releases/tag/v0.11.1) | Percussion synth |
| Cortex Filter | [0.3.7](https://github.com/hdslave/hdslave-Cortex-Filter/releases/tag/v0.3.7) | Stereo filter effect |
| Reverie | [0.4.4-sp16.23](https://github.com/hdslave/hdslave-Reverie-Synth/releases/tag/sp16-v0.4.4-sp16.23) | Pad and chord synth |
| Slink | [0.9.21](https://github.com/hdslave/hdslave-Slink-Synth/releases/tag/v0.9.21) | Acid bass synth and step sequencer |

The stick ZIP puts their original documentation and [hdslave Plug-in License](LICENSE-hdslave-plugins.txt)
in `PluginDocs/` at the stick root, with one folder per plug-in. The pickers discover plug-ins under `Plugins/`.
`hdslaveos-sp16-data/hdslaveos-sp16-docs/PLUGINS.txt` lists the bundled versions and license paths.
To add a compatible SP-16 plug-in, install its ARM build in `Plugins/` at the root of the stick. On Linux,
install the CLAP build for your desktop architecture.

Choose **PLUGIN** as the track type for an instrument, then use **SELECT PLUGIN** and **OPEN UI** in TRACK
MENU. For an effect, choose **PLUGIN** in an insert, send, or master slot and select the effect.

### Install LV2 plug-ins

Place an entire `.lv2` bundle, including its `manifest.ttl`, in `Plugins/`. On Linux, the scanner also looks
in `LV2_PATH`, `~/.lv2`, `/usr/local/lib/lv2`, and `/usr/lib/lv2`. Choose a bundle's instrument or effect from the
same selectors as CLAP. LV2 uses the encoders for control ports and the project's existing plug-in save, user
preset, and RENDER AUDIO paths. This host accepts mono and stereo audio, Atom MIDI input, tempo and transport
events, and LV2 Worker. Project saves keep control values and portable in-memory LV2 state. Use binaries for the
host's architecture and, on the SP-16, armel soft-float with glibc 2.13 compatibility. The encoders provide the LV2
interface. Bundles that require external-file state or unsupported ports or extensions are excluded from the selectors.

On the SP-16, `plugin_dsp_ceiling=80` (percent of one audio period) and `plugin_max_active=8` are the defaults
for new assignments. Set either to `0` to disable that check. Both default to disabled on Linux. Existing projects,
scene transitions, undo, presets, and offline renders use their saved plug-in assignments.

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
[Linux guide](https://freesp16.github.io/install/linux/) for the key map and settings. For an external analog
filter whose send and return stay connected, set `afs_loop_latency_frames` to its measured round-trip lag in
44.1 kHz engine frames to crossfade when toggling ACTIVE.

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

## Contributors

- [technopop47](https://github.com/technopop47) wrote the [freesp16](https://github.com/freesp16/freesp16) v2 rewrite that this project builds on and the MIDI clock follower.
- [Labestia (labestiaroot)](https://github.com/labestiaroot) developed the LiveSP16 audio and display fixes, LV2 hosting, and plug-in DSP budget checks adapted for hdslaveOS-SP16. See [LiveSP16 core tracking](UPSTREAM.md) for the individual changes.
- [Tristan (Tristantinus)](https://github.com/Tristantinus) designed the nine SP-16 APP effects, including CHANNEL EQ, TRANSIENT, and TAPE ECHO, and gave permission for their port to hdslaveOS-SP16.
- [hdslave](https://github.com/hdslave) created the HDSLAVE theme and app artwork.

## License

The application is [AGPL-3.0-only](LICENSE) and the [plug-in SDK](sdk/sp16-clap) is MIT. See
[LICENSING.md](LICENSING.md) and [THIRD_PARTY.md](THIRD_PARTY.md) for source and dependency licenses.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. This project is
independently maintained.
