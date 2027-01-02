# DriftOS

> **[DriftOS 0.0.8-fix2](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8-fix2)** is available for the SP-16.
> Check **UTILITY › INFORMATION › Version No.** on your sampler.
> For [0.0.6-alpha](https://github.com/hdslave/DriftOS/releases/tag/v0.0.6-alpha),
> see the [Quest guide for that version](https://github.com/hdslave/DriftOS/blob/v0.0.6-alpha/docs/quest/README.md).

DriftOS, formerly hdslaveOS-SP16, is an open-source sampler and groovebox for the Pioneer DJ TORAIZ SP-16
and Linux. The application and its artwork are AGPL-3.0-only. On the SP-16 it runs from a USB stick through
the [bundled launcher](https://github.com/PimpMySP16/sp16-bootloader). It continues the v2 code from
hdslaveOS-16 and [freesp16](https://github.com/freesp16/freesp16).
[hdslave](https://github.com/hdslave) built and maintains DriftOS, porting and combining features from freesp16,
LiveSP16 and EMBER16 into one app. See [Contributors](#contributors).

[Releases](https://github.com/hdslave/DriftOS/releases) ·
[USB stick setup](#run-on-the-sp-16) · [New in 0.0.8](#new-in-008) ·
[Plug-in downloads](#install-clap-plug-ins) · [Build](#build) ·
[Issues](https://github.com/hdslave/DriftOS/issues) · [Contributing](CONTRIBUTING.md) ·
[LiveSP16 core tracking](UPSTREAM.md) · [DriftOS Quest](docs/quest/README.md) · [User Manual (PDF)](docs/manual/DriftOS%20User%20Manual.pdf)

The i.MX6 build also has an experimental DJS-1000 profile, and the bundled launcher starts it there. This launcher
[has not been tried on a DJS-1000 yet](https://github.com/PimpMySP16/sp16-bootloader#the-djs-1000). The
[freesp16 boot menu](https://github.com/freesp16/bootmenu/releases) has, and starts DriftOS too. The profile uses stereo MAIN, PHONES and LINE IN, with the DJS-1000 panel and DJ controls. See the [Deck integration notes](UPSTREAM.md#deck-hardware-integration) for the supported controls.

![DriftOS Home in DRIFTOS, SP-16 CLASSIC, DARK, LIGHT, NOIR and CLOUD POP](.github/screenshots/home-themes.gif)

| SP-16 Classic Mixer (normal playback) | SP-16 Classic Mixer (solo view) |
| --- | --- |
| ![Classic Mixer during playback](.github/screenshots/classic-mixer.png) | ![Classic Mixer with tracks 2 and 11 soloed and track 6 muted](.github/screenshots/classic-mixer-solo.png) |

In the solo view, tracks **2** and **11** are soloed. Track **6** is muted, and a pale outline marks the other unmuted tracks.

- Sixteen tracks: Sample, Thru (the audio input through the track's effects), External MIDI, PLUGIN and DECK
  tracks. A DECK plays a whole song from the stick, two at once, with scratching, hot cues, loops, beat sync, key and an
  XY pad.
  In SLICE mode hold a step and press a lit pad to sequence its hot cue. Use step 1 to launch on the downbeat.
  Arm REC and tap lit SLICE pads or on-screen hot cues to record a performance. SEQUENCE shows each cue as a
  MIDI note in the piano roll. Notes 36–51 recall cues 1–16 on the deck's input channel and record the same way.
  Plain steps and empty cues leave playback alone. STOP stops a deck as well, unless STOP in its TRACK MENU says OFF.
- Up to 128 steps per pattern, with a piano roll, parameter locks, retriggers, micro-offsets, swing and live recording.
- 16 scenes of 16 patterns, pattern chains and an arranger.
- A mixer with sends, separate outputs, headphone cue and the analog-filter loop.
- Six insert effects per track in a Device Rack, plus send and master effects (chorus, flanger, phaser, EQ, filter,
  delay, reverb, lo-fi, compressor, distortion, ducker), an LFO per track, sampling and time-stretch.
- Opens the projects and samples made with the instrument's own software.

## New in 0.0.8

**0.0.8-fix2** adds a choice when you paste onto a row in ARRANGER. INSERT adds a row before it. OVERWRITE
replaces that row's scene, pattern, repeat and BPM without changing the patterns. CANCEL is selected first.
Paste at END OF ARRANGEMENT to append. SCENE MANAGER also asks before pasting over an existing scene or pattern,
including one with hidden steps or automation. One undo restores the previous contents.

**0.0.8-fix1** stops all samples on the first STOP by default. Live synth notes release and effects ring out until the second STOP.
It puts stock packages where the stock player can find them on either disk. SAVE TO stays visible with a computer
connected. Classic HOME uses the same size for deck and sample names. The PROJECT icon and page captions stay
consistent across themes. In UTILITY, hold SHIFT and turn the selector to move vertically within a column.

Coming from **0.0.7**? The stick has a new launcher, so this update needs
[one extra step](#move-a-stick-to-the-new-launcher): copy the new `autoexec.bin` too. Back up the stick first. 0.0.8 opens
projects from 0.0.7. 0.0.7 does not know what is new here, such as a DECK track, so keep a copy of a project that you may
open there again. The list of 0.0.7 is in
[its own README](https://github.com/hdslave/DriftOS/blob/v0.0.7/README.md#new-in-007).

| What to try | Where to start |
| --- | --- |
| Update without a computer program | Drop a ZIP into `updates` on the stick: a new DriftOS, a plug-in, EMBER16 or a folder of sounds. [The launcher](#programs-plug-ins-and-samples) installs it at the next start and finishes the job if the stick is pulled out halfway. |
| Play whole songs | A **DECK** track plays a song from the stick, two at once, with scratching, hot cues, loops, slip, beat jumps, beat sync and key. Hot cues can be sequenced and recorded. |
| Build beats | [GENERATE](docs/quest/README.md#generate-in-depth) is new: kits, beats, MORPH and MY PARTS. NOTES adds a bass, a lead and chords in one key. DRUM MACHINE puts the whole kit on one track. |
| Cut up a sample | [SLICE](#sample-editing-and-files) is rebuilt for touch, and each slice can have its own REVERSE, PITCH and LEVEL. |
| Draw and edit movement | CLIPS shows recorded motion and plug-in automation in one place, and [MOTION RECORD](#motion-record-with-plug-ins) records plug-in controls. |
| Play patterns in new ways | Hold several pattern keys to chain them. A track can run forwards, backwards or in other [directions](#sequencing-and-automation). |
| Record while the song plays | [LIVE SAMPLING](#live-sampling) records one track to a pad and keeps the take going when you leave the page. |
| Move a project | SAVE copies a project's samples into its folder. **SAVE AS PACKAGE › DRIFTOS** also packs the plug-ins and the files they play. [SAVE TO](#save-on-the-stick-or-inside-the-sp-16) chooses the stick or the internal storage. |
| Add sounds | The 23 [plug-ins](#install-clap-plug-ins) include Palette in 0.0.8-fix1, and SELECT PLUGIN sorts them into categories. |
| Change the look | The [CLOUD POP](#themes) theme, and pads in the stock colors with [PAD PALETTE](#playback-and-panel-controls). |

**What sounds or works differently**

- Notes start and end as on the stock software: a hit fades in from silence, and CURVE for ATTACK and RELEASE has the
  stock shape. A CURVE release therefore rings longer than in 0.0.7.
- RETRIGGER in imported stock projects runs at the stock speed. Older imports are corrected when they open.
- In imported stock projects with SWING, a MIDI note at MIDI OUT ends where it does on the stock software. A note that you
  recorded there with an older DriftOS can end a little earlier on a swung step. More LENGTH on that step brings it back.
- MIDI and EXTERNAL SYNTH are one track type, **EXTERNAL MIDI**. Projects with either open as they were.
- In the MIXER a tap on a track number mutes it at once and no longer selects the track.
- In SCENE MANAGER one tap on a pattern switches to it, as on the stock software.
- GENERATE no longer has SLIDE.
- **SHIFT + BACK** undoes the last 16 edits, and SHIFT + HOME brings them back. It was 4. SHIFT + the UTILITY key
  lists them with what each one changed, and goes straight to the one you pick.
- **POWER** switches the unit off without a question. What you had not saved is in the recovery copy.
- Web Display connects without a code. Use it only on a network that you trust.
- The desktop installer is gone, and the one from 0.0.7 can't install 0.0.8.

For the interactive manual, extract the [source ZIP](https://github.com/hdslave/DriftOS/archive/refs/heads/main.zip)
and open `docs/quest/index.html` in a browser. Keep the folder together for the pictures and rhythm controls.

## Plug-in tracks, effects, and workflow

- **PLUGIN tracks and PLUGIN FX** (built by hdslave, who started freesp16's `feat/plugin-tracks`): CLAP instruments
  on tracks and CLAP effects in any rack device, SEND and MASTER, their parameters on the encoders, PRESETS with user
  presets, and RENDER AUDIO with the plug-ins as they play. Plug-ins and user presets live in folders named after no app
  ([below](#plug-in-presets)). **FREEZE** records a PLUGIN track to audio and unloads its plug-in until UNFREEZE
  ([below](#freeze-a-plug-in-track)).
- **LV2 hosting and plug-in DSP budget**: adapted from labestiaroot's
  [LiveSP16](https://github.com/labestiaroot/livesp16). LV2 instruments and effects appear in the existing PLUGIN
  selectors. On the SP-16, new assignments are checked against the audio load and active plug-in limit.
- **[Themes](#themes)** include SP-16 CLASSIC (the default), DRIFTOS, DARK, LIGHT, NOIR and CLOUD POP.
- **Nine more insert effects** from tristantinus's EMBER16: CHANNEL EQ,
  TRANSIENT, TAPE ECHO, LIMITER, RING MOD, TREMOLO, AUTO PAN, AUTO WAH and PARAM EQ. Find them under SELECT FX › NEW
  in any rack device, SEND, or MASTER. Hold SHIFT in CHANNEL EQ for HI CUT, LO FREQ, MID Q and HI FREQ, or in PARAM EQ
  for bands 3 and 4. Both pages are saved in native projects.
- **PLATE REVERB** from tristantinus's EMBER16: a plate reverb beside REVERB
  in any rack device, SEND and MASTER. Its knobs are PRE DELAY, ROOM SIZE, DECAY, DAMPING, TONE and MIX. ROOM SIZE
  glides, and the plate goes quiet on its own once its input and tail fall silent. An EMBER16 project's track insert
  REVERB opens as PLATE REVERB.
- **ANALOG FILTER CTRL** in any rack device controls the SP-16’s existing analog filter route. Its knobs are
  **HP CUTOFF**, **DRIVE** and **ACTIVE**. Select any of the three on that track’s LFO destination page, or hold
  steps to lock a knob. ACTIVE switches on at the midpoint. The lowest-numbered track and then insert takes
  priority when several controllers are enabled. The mixer’s DRIVE and HP CUTOFF encoders edit the manual
  settings. Bypassing or removing all controllers returns the filter to those settings. The FX page shows which
  insert controls the board and flags a missing send/return loop.
- **STEREO IMAGER, FREQ SHIFTER and RESONATOR** from freesp16 are available in any rack device, SEND and MASTER with
  factory presets. The shifter and resonator are also available in XY FX.
- **XY FX → SYNTH SWEEP and NOISE SWEEP** each have an **ECHO** switch. It repeats just the generator every
  half beat at the tempo of the gesture. Short taps ring out after you lift. Both switches start off and DriftOS
  remembers them separately.
- **XY FX → MARBLE** lets you flick the point across the pad. Touch again to catch it. The button splits to
  reveal **GRAVITY**. Tap it or press the selector to cycle **OFF → ON → ZERO → OFF**. **ON** curves the throw
  downwards and lets you drop the point from rest. **ZERO** keeps a flick moving and bouncing at constant speed
  without **HOLD**. Switch back to **OFF** to let the throw slow and fade over **RELEASE**.
  In OFF and ON, enable HOLD before throwing to sustain the bounce. Switch HOLD off to start the fade.
  With HOLD on, switching the effect keeps the point rolling; without HOLD the switch catches it and releases.
  Switching MARBLE off resets GRAVITY. Both start off each session.
  If RELEASE is at its 10 ms minimum, MARBLE temporarily uses 1.50 s. Turn the RELEASE knob to save a different time.
- **XY FX → TRACKS** lets you tap pads to process a group together. The first tap from **FULL MIX** picks just
  that track. Tap more to add or remove them, then press **DONE** to play the pad. **XFADER A** and **XFADER B**
  follow the playing pattern’s groups without moving the fader. Tap **BYPASS** to hear the dry mix. Tap it again
  to resume the same assignment, or choose a new one. DriftOS remembers the assignment and bypass state across
  effects and restarts. On MASTER, selected tracks pass through XY after their faders and before
  Master FX, leaving sends and the input monitor separate. On an output pair or jack, only the selected tracks
  already feeding that output are affected. **FULL MIX** restores the original whole-output effect.
  **LIMIT**, beside HOLD and STRIP on XY FX, is ON by default. It keeps the effect's wet signal under −0.3 dBFS and
  lets go over 50 ms, and below that level it changes nothing. Turn it OFF to hear the effect unlimited.
- **PING PONG DELAY** is available in any rack device, SEND and MASTER. Its repeats alternate stereo sides in
  PING PONG or CROSS mode. It includes tempo sync, feedback, hi and lo cuts, width, mix and four factory presets.
- **[DYNAMIC EQ](docs/dynamic-eq.md)** has four stereo-linked bands in any track, SEND or MASTER rack.
  Tap a band, drag its handle for frequency and gain, then turn RANGE to cut or lift it above or below a threshold.
  The graph shows the input spectrum and the changing EQ response. Five presets include De-ess and Tame Kick.
- **MULTI MODE FILTER**'s response diagram is touch-driven. Drag its cut-off line handle left or right for **CUT OFF**
  and up or down for **RESONANCE**; hold pattern steps while dragging to lock both to those steps. A readout shows
  the two values while dragging.
- **REVERSE REVERB** is available in any rack device, SEND and MASTER. Its reflections grow louder up to the set TIME,
  80 to 1200 ms after the sound, and then stop, like a reverb played backwards. Its knobs are TIME, SHAPE, TONE,
  WIDTH and MIX RATIO.
- **TRANCE GATE** is in SELECT FX › NEW for any rack device, SEND or MASTER. Start with one of 16 presets or
  drag across the 16 steps to draw a rhythm. Tap a step number to silence it. Set LENGTH to loop just the first
  1–16 steps. DIVISION follows the transport from 1/1 to 1/64 with dotted and triplet choices. The gate keeps
  cycling when playback stops. WIDTH sets the pulse length, ATTACK and RELEASE soften the edges and DEPTH
  sets how far the gate closes. Hold SHIFT for the four groups of step levels (0–3), SWING and ROTATE.
  STEREO can link the channels, delay the right pattern by 1, 2 or 4 steps, read it backwards (MIRROR) or use
  opposite levels (SPLIT). SPLIT matches the two fade times during a handoff to keep mono playback steady.
  DUCK inverts the pattern for rhythmic dips without a sidechain input. At full depth, WIDE GATE puts the two
  middle levels at −30 and −10 dB. SOFT GATE puts them at −6 and −2 dB. Each has a DUCK version too.
  Try Wide Pulse for deep accents or Soft Shimmer for a gentler rhythm.
- **USB OUT** in MIXER › OUTPUT SETTING routes a track to a channel or pair on the selected USB audio interface.
  If those channels are unavailable, the track uses its internal OUT ASSIGN.

### Projects and shortcuts

- **PROJECT › OPEN** scans storage in the background. Tap NAME, TIME, SIZE, SCENES or LOCATION to sort.
  Tap the same heading again to reverse the order. TIME lists the most recently changed projects first.
  SCENES counts scenes with a name, a loaded track or a populated pattern. A dash means the count is unavailable.
  Drag to scroll, or hold SHIFT and turn the selector to go eight projects at a time. Tap a project to select it,
  then tap it again to open it or use
  **ACTIONS** to rename, duplicate or delete it. **REFRESH** picks up changes on a stick.
- **SAVE** keeps a project and its samples together. The first SAVE asks for a name and a place, and later ones update the
  same project. Each SAVE and SAVE AS checks the samples in use. If audio is missing, choose **CANCEL** to reconnect
  the files or **SAVE ANYWAY** to keep the references without the audio. A resume copy can restore patterns and sample
  names without the sample files or plug-in states. SAVE reports files that do not fit. To leave samples where they
  are, set **UTILITY › SYSTEM › COPY SAMPLES INTO PROJECT** to **OFF**. The first SAVE of an older project takes longer
  because of the copying. **CREATE NEW** opens an empty project at once, and its first SAVE names it.
- **What plug-ins play is saved too**: the WAV files on Foundry's drums, and Palette's SoundFont, or its SFZ instrument
  with all the samples. The project then plays its own copies, whatever happens to the files in your library. To use a file that
  you have changed since, load it again in the plug-in and SAVE. Copies that nothing plays any more stay in the project,
  as samples do. Another plug-in's own files are not included.
- If the power goes or the stick is pulled out during a SAVE, the project is there as it was before or as it was saved. On
  a FAT32 stick DriftOS may then ask you to check the drive for errors on a computer, and also after it happened while a
  stock package was opened. Until you have, keep what ends in **.orphan-1**: it may share data with a project.
- **SAVE TO USB** on the first SAVE or in SAVE AS writes a native project under `PIONEER DJ SAMPLER/Projects/` on
  the chosen stick. When booted from USB, new projects go there by default and new samples go to `PIONEER DJ
  SAMPLER/Samples/`. OPEN still lists projects in `Projects/`, in the old library and in earlier USB export folders.
- **SAVE AS PACKAGE › DRIFTOS** puts the whole project into one `.driftos` file for another machine with DriftOS: every
  scene, the samples its tracks play, frozen tracks, and the plug-ins it uses with their settings. Anything it cannot
  find is named before it saves. OPEN lists the file and makes a project of it. If plug-ins in it are not installed,
  **PLUG-INS** offers to install them. A plug-in you have already is never replaced.
  The files that plug-ins play go along as in a SAVE.
- **SAVE AS PACKAGE › STOCK SP-16** puts a `.tpkg` without plug-ins in `PIONEER DJ SAMPLER/Projects/` at the root of
  the USB stick or internal storage. Choose **SAVE TO USB** or **SAVE TO INTERNAL**. The selector uses your default.
  Confirm before replacing an existing package. Wait for SAVING PACKAGE to finish before removing the drive.
  **RENDER AUDIO** with DESTINATION **EXTERNAL** writes its WAV files to `PIONEER DJ SAMPLER/RenderedAudio/` on the
  stick.
- **PROJECT › COPY CURRENT SCENE TO** copies the current scene into the destination you confirm.
  Undo restores the previous scene in one step. The clipboard stays intact.
- **Undo and redo** the last 16 edits. Hold SHIFT and tap BACK to undo or HOME to redo.
  Release BACK promptly. Holding SHIFT + BACK for two seconds returns to the menu when available.
  Hold SHIFT and touch the UTILITY key (the gear) for **UNDO / REDO**, on any screen that shows the key. It lists the
  steps: what each one changed, where, and the value before and after it if it has one. NOW marks where you are.
  Pick a step and push the selector to go straight there. SHIFT + UTILITY again closes the page.
- **Touch shortcuts**. On NOTE, drag the overview to change octaves. Tap a key to set and hear the root.
  Lift your finger or leave the screen to release it. In SET SCALE, drag the map to move AREA and tap a pad
  to hear its pitch. Hold SHIFT and tap an editable knob or readout to restore its displayed default.
  A small slip of the finger still counts as a tap. A longer drag edits the value.
  Hold SHIFT and tap a device in TRACK MENU to toggle bypass.
- **BPM/QUANTIZE › COUNT IN** sits beside LIVE QNT. Choose OFF, 1 BAR or 2 BARS.

### Meters and device racks

- **MIXER** opens the SEND or MASTER device chain from the corresponding FX row. BACK returns to MIXER.
  Tap the MASTER meter on HOME or MIXER to open MASTER METER. Tap PHASE for STEREO IMAGE. Tap
  STEREO FIELD to switch it to GONIOMETER and back. Tap the small OSCILLOSCOPE panel to open the full
  page and compare two inputs. The **TUNER** and **SPECTRUM** tabs share the same audio. On LEVELS or
  STEREO IMAGE, hold SHIFT and turn knob 5 to choose **METER**. On TUNER and SPECTRUM use knob 1.
  Choose MAIN OUT, DRIFTNET, a track or EXT IN 1-2.
  Tune a single note against an adjustable A4 with the needle or strobe. Drag across the spectrum to read
  frequency, note and level. **HOLD** freezes both analysis pages so you can switch between them.
  For oscilloscope art, turn **VIEW** to **XY**. Leave **INPUT 2** off to plot left across and right up.
  Tap **FLIP Y** for upside-down art or **FLIP X** for a mirror image. Both work during **HOLD**.
  **PHASE** and **XY** share an 80 ms trail. Turn **TRAIL** down through 40 and 20 ms to **1 FRAME** (one screen
  refresh, about 17 ms on the unit) for a sharper moving trace.
  [Meter controls and examples](docs/quest/README.md#check-pitch-and-frequency)
- **Device Rack** replaces the audio insert cards on TRACK MENU. It spans the former FX1–3 positions, with Mixer and LFO on its right.
  Swipe the chain to see more devices. A touch becomes a swipe or a drag only after it moves 25 pixels, so a tap
  that wanders a little on the SP-16's screen still reaches its device. Drag a device by its grip to reorder it
  in one undo step. Tap anywhere on a device to edit it, or tap **+ ADD** to choose an effect.
  Turn the selector onto the chain to step through its devices: the six knobs edit the device it is on, without
  opening it, and a push opens it (or adds one on the empty place). Past the first or last device it moves on.
  To bypass a device, turn on **BYPASS** at the top of TRACK MENU and tap the device. Tap **BYPASS** again
  to return to editing. In the rack editor an empty device offers **ADD EFFECT**
  and, where the track can take one, **ADD PLUG-IN**. A track holds six devices. In the rack editor the MOVE keys, a
  drag along the device row or SHIFT + a turn of the selector change the playback order on Track, Send and Master,
  while each device keeps its step locks, motion, modulation and MIDI address. SHIFT + turn moves the device the
  selector is on. The dot at a device's right end turns BYPASS on or off, so drag a device by the rest of its tile.
  A playing Send or Master chain dips for a few milliseconds as the order changes, to avoid a click. A device moves past its
  neighbour and never into the empty places after the chain, so the devices stay together. An empty place between
  devices, from an imported project or an effect chosen on a later FX page, stays open to add a device until a
  device moves. Stock FX1 and FX2
  open as the first two devices. An EMBER16 project with a third insert opens it as device three. MIDI CC 110–115
  still control that insert after a move.
  A plug-in with a touch panel opens inside the chain. Tap the outward arrows at its upper-right corner for the full-size view, the plug icon
  to choose another plug-in, or **×** to remove it. **XY PAD** opens a touch pad for this device. Tap **X PARAMETER**
  or **Y PARAMETER** to assign a control. Each device saves its own assignments with the project. BACK returns from the full-size panel to the same device.
  In SP-16 CLASSIC an effect's knobs sit above the encoders that turn them, on the editor and the effect pages.
  The rack editor offers Track, Send and Master. To adjust the selected track’s send, drag the fader beside the four Send slots or tap the amount for precise entry. Master has six slots.
  On **MIXER**, tap the **SEND** or **MASTER** row under **FX SETTING › TYPE** to open the same DEVICE CHAIN on that bus,
  at its first device; BACK returns to MIXER. The row names the device that runs first, wherever it sits, and **+1**, **+2**…
  for the devices after it.
  Older projects retain their separate scene rack settings when saved. Those devices are inactive during playback.
  Incoming channel and
  poly pressure on held MIDI notes feed the track's aftertouch routes.

### Sample editing and files

- **Every wave screen** (PLAYBACK, SAMPLING/EDIT and CHOP on a file) has the same touch and the same row under the
  waveform: the overview, **−** and **+** to zoom, and, except in CHOP on a file, **UNDO** (REDO with SHIFT held), which
  names what it undid. Drag
  the overview's window to move the view and its ends to zoom. Hold or drag a line to move it: a loupe shows the frames
  under your finger. A double tap fills the screen, again shows everything. As on the stock unit the rotary zooms and
  SHIFT + rotary zooms the height. The zoom goes to the S, L or E flag you used last, which is filled. Tap that flag to let
  go, and the zoom keeps the middle of the screen.
- **SAMPLING/EDIT** works as on the stock unit: the same six knobs (REC QUANTIZE is on SHIFT + REC LENGTH, which goes to 8
  bars), and a selection of its own that opens as the whole sample and never changes what a pad plays. From there it goes
  further. Drag across the waveform to select, tap to hear it. **LOOP** repeats the selection, and its ends can be moved
  while it sounds. The keys under the overview act on the selection: **SLICE**, **TO PAD**, **TRIM** and **PAD PLAYS
  SELECTION**, which makes it the track's PLAYBACK range. **EDIT** has BAR and BPM, then trim, auto trim, normalize (the
  selection or the whole sample), fades, silence, reverse and snap to zero, one tap each. A take can be sliced
  straight away, and BACK returns from SLICE.
- **Correct a loop in SAMPLING/EDIT → EDIT**. Set **BPM** to the original tempo or select a known length and
  set **BAR** to its bar count. SHIFT gives fine steps. The track follows project tempo immediately using
  MASTER TEMPO, or keeps its existing RESAMPLE, MASTER TEMPO or TWO BAND mode. The project saves the correction
  for this track without writing a WAV or changing other pads. Moving the selection later leaves the track's
  source BPM alone. **AUTO BPM** returns to the file tempo or estimate. Use **PAD PLAYS SELECTION** to change
  the playback range too. On an empty pad, **BROWSE** turns on MASTER TEMPO for loops with both a bar count
  and a valid BPM in the stock sidecar. Replacing an assigned sample keeps the pad's stretch mode.
- **SAVE CHANGES** in SAMPLING/EDIT opens **SAVE RECORDING** for an unsaved take. Keep its name to
  retain the full take in `Recordings/`, or enter a new name to write a copy there. For a saved sample,
  the same button opens **SAVE SELECTION**. Use **EDIT › SAVE SELECTION** to export just the highlighted
  audio to `Samples/Saved/<project>/`. In either dialog, **SAVE** keeps the current pad
  assignment and **SAVE & REPLACE** loads the saved audio.
- **PAUL STRETCH** renders a new WAV offline. Select a region in **SAMPLING/EDIT**, choose
  **EDIT › PAUL STRETCH**, set **STRETCH** from 1× to 16× and choose a **WINDOW**. Larger windows soften attacks.
  Tap **RENDER** to check duration, sample memory and disk space before naming the copy. The track loads
  the result with playback stretch off. Undo restores the track and leaves the file in `Recordings/`.
  In **CHOP › EDIT SLICES**, enabling PAUL STRETCH replaces reverse, pitch and tempo matching for the
  selected slices.
- **SLICE** (SET SLICE on the stock unit) changes the slices of the loaded sample in place. What it shows is what the
  pads play. Open it from PLAYBACK, SAMPLING/EDIT or SHIFT + lit SLICE. While it is open the pads play the slices, and
  leaving it brings back the pad mode you had. Tap a slice or hit its pad to select and hear it. **PADS** steps through
  the slices in sixteens. Push the rotary to hear the selected slice, turn it to choose another or, on CUTS, to zoom.
  On HOME in SLICE pad mode, hit a pad, then a step key to put that slice on the step, or hold the step and hit the pad.
  - **SOUND** gives the slice its own **REVERSE**, **PITCH** (−24 to +24 semitones) and **LEVEL** (−60 to +12 dB) on top
    of the track's. SHIFT gives the knobs cents and tenths of a dB. RESET SLICE takes them off, USE FOR ALL gives them to
    every slice. Nothing on this page moves a cut.
  - **CUTS** has the cutting tools. Drag the **START** or **END** grip of the selected slice to move its cut. A tap puts
    the green line, knob 2 moves it, and **CUT HERE** cuts there. With **TAP TO CUT** lit, each tap cuts. **JOIN** adds
    the slice to the one before. **GRID SLICE** makes up to 64 equal slices or one of the whole sample. **AUTO SLICE**
    shows the cuts at the hits while you set SENSITIVITY, and APPLY makes them. Slice steps in the patterns
    follow their cuts to the new numbers.
  - **COPY / SAVE** copies the slice, or it and those after it, to the pads you tap. That track plays the copy with the
    source's pitch, direction, TIME STRETCH and AMP ENVELOPE VELOCITY, through its own effects. Both share one sample in
    memory, and UNDO brings a replaced sample back. **SAVE SLICE** and **SAVE ALL** write WAV files to Samples with each
    slice's sound and the track's PITCH, REVERSE and TIME STRETCH, without envelope or effects.
- **TO PAD** on SAMPLING/EDIT copies the selection to a pad in the same way and leaves the pad's VELOCITY alone.
- **ZERO SNAP** is one switch for every wave screen. It starts ON and is not saved. A touch lands on the zero crossing
  nearest to it within 10 ms, and a knob turn moves to the next one. Hold SHIFT to place a line freely: a knob moves one
  frame a detent and a drag an eighth of your finger's travel. In PLAYBACK, GRID SNAP decides instead while it is on.
  SLICE › CUTS › GRID SLICE › SNAP CUTS TO ZERO snaps the cuts you already have. Its equal slices stay exact.
  CHOP on a file snaps every cut it makes while the switch is on, so turn it off to export EQUAL or BPM GRID slices of
  exact length.
- **CHOP on a file**: open it from FILES or BROWSE for equal, BPM-grid, transient, or manually timed cuts. Typed cut
  times set CUT MODE to MANUAL.
  **CHOP IN PLACE** plays the file itself on a track in up to 64 slices, with no export. On a track that already plays
  the file, slice steps, pad colors, AREA and tempo stay with their slices. EXPORT TO SAMPLES writes the
  slices to the Samples library: CHOP retains 16-bit and 24-bit PCM and exports MP3 slices as 24-bit WAV.
  **EDIT SLICES** lists the slices and what you changed on each, such as `REV +12 -6 dB`. The pads play and select them,
  edits included, sixteen at a time. The editor stays open after an export, a CANCEL or an error. BACK asks before it
  drops slices that you changed and did not export. HOME or a screen key closes the editor and keeps them until DriftOS
  is turned off: open the file in CHOP again and choose GO ON. Slices that you left alone then have what SLICE changed
  meanwhile.
  **EDIT SLICES → WAVEFORM** has lines to drag, TAP CUTS, SPLIT, DELETE SLICE, ZERO SNAP and TO PAD, which
  exports that slice and loads it on the pad you hit. Knob 5 moves the pads to the next sixteen slices. SHIFT + pad marks
  a slice.
  Open a slice, or tap EDIT on the waveform, to change it. You hear each change at once unless the pattern plays. LISTEN
  plays up to 30 seconds of the processed result. STOP, BACK or HOME ends the preview. Choose THIS SLICE,
  MARKED or ALL to apply reverse, pitch (−24 to +24 semitones), gain, fades or mono. SOURCE BPM starts at the tempo
  the track or the file has, else at the project's. Type the right one, then turn on TIME STRETCH to match the project
  tempo. Pitch preserves duration and tempo changes
  preserve pitch. TRIM SILENCE removes quiet ends below or at −60 dBFS after mono conversion and before reverse, pitch
  or tempo processing. Export one slice, the marked set or all slices. CHOP IN PLACE gives REVERSE, PITCH and GAIN
  to the track's slices as their own sound. Slices with other edits reach a track through an export: set
  AFTER EXPORT to LOAD TO TRACK to join them with a playable slice grid (up to 64 slices and 64 seconds) on the
  destination track. MAKE KIT maps
  the first 16 exported slices, in order, to tracks 1–16 of the current scene. It skips non-sample tracks and slices
  longer than 64 seconds. Both actions ask before replacing samples and support one-step undo. LOAD TO TRACK
  says so when the track would lose its other slices. The individual WAV files
  stay in the Samples library. SLICE › COPY / SAVE › OPEN IN CHOP opens this editor with that track's
  cuts and slice sounds. FILES can normalize a long mono or stereo recording to a fresh 24-bit WAV at −0.1 dBFS. BACK cancels the
  operation.
- **FILES** opens the internal sampler folder or the whole USB stick. BACK returns to the parent folder or the list of
  locations. FILES and BROWSE count the visible contents of each folder in the background.
  SYSTEM marks protected entries. Open one for the reason or to copy a file into a writable folder.
- **Long lists**. Hold SHIFT and turn the selector to go faster. Each click goes to the next folder, preset group or
  section, however long it is. Folders in a row go a screenful at a time. So do lists without groups, such as OPEN
  PROJECT, and the rows of the last group. In TRACK MENU it goes from line to line, and in the SOURCE list from device to
  device. In ARRANGER it moves the row.
- **Loading**. A moving waveform shows when DriftOS is reading a folder, searching, or opening a project.
  Tap **CANCEL** to stop waiting. **REFRESH** retries a project scan. If an import has already started writing,
  it finishes in the background and your current project stays open. Sample loads leave BROWSE available.
- **SORT** in BROWSE and FILES orders by name or size in either direction, or by TIME (newest first).
  Folders come first. Drag the BROWSE list to scroll.
  Changing the order keeps the selected sample in view and preserves expanded folders.
- **Recording a sample**. Check the input meters before REC in SAMPLING/EDIT or LIVE SAMPLING.
  SAMPLING/EDIT draws the waveform as you record. With REC LENGTH set in bars, it saves the recorded
  tempo and actual duration in a `.wav.dat` file beside the WAV. Keep the pair together when moving files.
- **A take goes on when you leave SAMPLING/EDIT**, armed or recording, so you can play other tracks into it. It lands
  on the track and scene where REC was pressed. **REC T04** (or **ARMED T04**) stays in the status row: tap it to go
  back and stop the take. Once it is saved or discarded, BACK returns to the page and track you left. Until the take
  ends no second take starts and SOURCE stays as it is.
- **Naming recordings**. When leaving SAMPLING/EDIT with an unsaved take, choose SAVE… to name the recording
  or accept the suggested name.
  LIVE SAMPLING keeps recording without a name prompt. SAVE and SAVE ALL LIVE TAKES keep their automatic
  names. Select a track in the waveform view and tap **RENAME** to name its live take, or use BROWSE to name
  any file in Recordings. DISCARD restores the previous pad and keeps the
  audio if another pad, a project save or a recovery copy might need it.
- **BROWSE › SAMPLE ACTIONS › RENAME FILE** keeps the audio and its tempo file together. Connect any sticks
  containing projects that use the sample before renaming. Review the linked projects and tap APPLY to update
  them. Updating the open project clears its undo history. A stock project or recovery copy using the file
  blocks the rename.
- **BROWSE starts at the track's sample**. From a SAMPLE track, by TRACK MENU › BROWSE, SHIFT + pushing the
  selector on HOME or a BROWSE key, BROWSE opens the folder that holds the track's sample, on the library or a
  stick, with the file focused. On an empty track, or when the sample's file was moved or deleted, it opens where
  you last left it; the first time after power-on, at the locations. Search results stay open until
  you press **BACK** or choose **BROWSE BY › FOLDERS**.
- **[Sample search](docs/sample-search.md)**. Hold SHIFT and push the selector on a file to toggle its FAV mark.
  BROWSE BY opens favorites, recent loads, sound groups and matches for the project tempo and key.
  In SEARCH, use the **123** keyboard for queries such as `kind:loop bpm:117-123`.

### Mixer and MIDI controls

- **MIDI mixer**. On EXTERNAL MIDI tracks with AUDIO OFF, the first three MIXER encoders send volume, pan and send over MIDI.
  They default to CC 7, 10 and 91. Hold SHIFT to reassign a CC or turn it OFF. Each scene recalls its own settings.
  A control showing `--` stays silent until its first edit. The TRACK MENU tile and MIXER strip show note velocity and
  active pitches. Mirrored DIN and USB output counts once. The note bar turns red after four seconds held while stopped.
- **MIDI Program Change per pattern**. Under UTILITY › MIDI › PROJECT SETTING (MIDI OUT), set PROGRAM CHANGE to
  PATTERN. Use BANK SELECT and PROG CHANGE in TRACK MENU to set an EXTERNAL MIDI track's patch for the pattern.
  Unedited values use the scene settings. Choose USE SCENE in either picker to restore inheritance. The patch is
  recalled on pattern entry or when you press PLAY. SCENE is the default, and the choice is saved with the project.
  Hold a step and turn the knobs of BANK SELECT or PROG CHANGE to lock a patch to that step. It goes out just before
  the step's notes and stays until another step locks a patch. PLAY and a change of pattern or scene bring
  the track's own patch back. A lock passed while the track is muted goes out before its next note that sounds;
  with MUTE MODE on STOP STEPS a muted track's steps do nothing, patch locks included.
- **Mix routing**: press the selector on an audio MIXER track to choose a pre- or post-fader send, output, mute, or
  solo. Muting an EXTERNAL MIDI track in STOP SOUND mode ends its external notes immediately, as does soloing another
  track. The FX MODE menu also sets where the send return enters. RENDER AUDIO exports each of the four stereo output
  pairs. INDIVIDUAL TRACKS writes one file per track: the pattern, or the whole song with ARRANGEMENT. SELECT FX
  offers one DELAY per slot.
- **SELECT FX groups**: SELECT FX opens on STOCK, NEW and PLUGIN, each card showing how many it holds. STOCK
  holds the recreations of the SP-16's own effects, the same eleven in every slot, REVERB and DUCKER included, in the
  SP-16's insert order with REVERB after DELAY. NEW holds every effect DriftOS adds, its EQs first and then A to Z,
  and PLUGIN opens the effect plug-in picker. BACK, or the BACK key at the foot of the grid, returns to the groups.

### Sequencing and automation

- **TRACK MENU › AUTOMATION** shows four lanes at a time. Turn the rotary to scroll, tap a name to select a lane,
  or draw step locks directly on its graph. Push the rotary to zoom a lockable lane and press BACK to return.
  Open MOTION to switch individual recordings on or off without losing their curves.
  Step pitches, velocity, length and strum stay in the sequencer when you clear automation.
- **Piano roll**. On an EXTERNAL MIDI or PLUGIN track, open **TRACK MENU › SEQUENCE › ROLL**.
  Tap an empty cell to add a pitch. Tap a note to select it, and again for its whole chord. A step key selects
  the chord first, then each of its notes. The rotary walks the notes in time. Knob 2 changes the velocity of the
  selected note or chord, knob 4 moves it by a step (with SHIFT by a tick, 480 to the quarter note), knob 5 changes
  its length and knob 6 its pitch. Each note of a chord has its own start, length and velocity, as played while
  recording. Drag up or down in the VEL lane to change a velocity. A drag on another chord's stem changes that whole
  chord. Double-tap a note to remove it. Push the rotary to remove the selected note or chord. With no note selected,
  knob 1 moves the pads' AREA, and SHIFT gives ROTATE on knob 1 and TRANSPOSE for the whole pattern on knob 4.
  **QUANTIZE** offers grids from 1/1 to 1/32 and 1/8T to 1/32T with swing. **ORIGINAL** brings the played timing back.
  The separate note starts, the wider QUANTIZE with ORIGINAL and the knobs come from mtslp's
  [opensp](https://github.com/mtslp/opensp).
  [Zoom, navigation and editing](docs/quest/README.md#edit-notes-in-the-piano-roll)
- **Recorded motion** from tristantinus's EMBER16: turn on MOTION RECORD for a
  track, arm REC and play. Moves of VOLUME, PAN, SEND, PITCH, AMP ENVELOPE, GRAIN and WAVE controls and the insert FX knobs
  record as lanes. WAVE FRAME SIZE is excluded. So do the parameters of a track's plug-ins, the instrument and those in
  its rack ([below](#motion-record-with-plug-ins)). On an EXTERNAL MIDI track, PITCH BEND, AFTER TOUCH and
  CC1–CC4 rows record while ACTIVE. The touch strip records too: PITCH
  writes PITCH (PITCH BEND on an EXTERNAL MIDI track), USER1 and USER2 write their items' parameters, HOLD included, and on
  release the lane returns to the parameter's own value. Each 1/8 step keeps the first value of a move, and the lane
  rests while you move the control, so you hear what you play. On an EXTERNAL MIDI track a PITCH BEND, AFTER TOUCH or CC
  row goes out with the track's triggers: a turn is heard at the next trigger, and the strip's moves on those rows only
  when the lane plays back. An M badge in the theme's accent marks anything with a lane in the current pattern: knob
  columns, HOME tiles, and MIXER and OUTPUT SETTING strips. It is grey when the lane is OFF and red while recording. Tap
  a badge to open MOTION on that lane, or SHIFT + tap to clear after a question: a knob column's lane, every
  lane of a HOME tile's track in the pattern, a MIXER strip's VOLUME lane (else PAN, else SEND), an OUTPUT SETTING
  strip's VOLUME lane (else PAN). MOTION (also AUTOMATION › MOTION) pictures each lane as it plays, with
  ON / OFF, CLEAR and CLEAR ALL, each one undo step; during a recording pass they join the pass, which SHIFT + REC
  undoes as one. Recording into a lane that is OFF turns it ON; with UTILITY › PLAYBACK › SEQUENCE › REC INTO OFF
  LANE at LEAVE OFF it stays OFF and keeps what you recorded for when you turn it ON. A new TRACK TYPE drops the
  track's lanes in that scene.
- **Eight-bar sequencer.** Patterns can run for up to 128 steps. BAR 1–4 selects bars 1–4, and SHIFT + BAR 1–4 selects
  bars 5–8. The numbered indicators show bars 1–4 and the lights inside the buttons show bars 5–8. The edit bar lights
  steadily and the playing bar flashes. Press the same bar again to follow playback. In LENGTH mode (SHIFT + PATTERN),
  use the same buttons to set the pattern length. Increasing LENGTH fills the added space by repeating the current
  pattern's steps and their parameter locks. Native projects and packages save all eight bars. Stock plays the first four.
  UTILITY › PLAYBACK › SEQUENCE › BAR MODE switches between 8 BARS (the default)
  and 4 BARS, which plays and shows only the first four bars and hides the bar 5–8 indicators and page.
  Bars 5–8 stay saved and come back in 8 BARS.
  **SEQUENCE FOLLOW** is in the same menu. **AUTO** follows playback in 8 BARS and keeps the selected bar in 4 BARS.
  **ON** follows playback in either mode. Select a bar to pin it, then select it again to resume following.
  **OFF** keeps the edit bar where you select it. When following, holding a step key or touching a step keeps the
  edit page in place until release. Playback and the playhead keep moving.
- **Copy and paste a step.** Hold SHIFT, tap the source step key, then tap each destination. Each paste replaces the
  step and its locks. Copy a blank step to erase a destination. Release SHIFT to end the copy. On SEQUENCE, hold the
  step first, then press SHIFT to edit its locks with the knobs. The gesture follows [EMBER16](https://github.com/spember16/ember16).
- **POLYMETER** from tristantinus's EMBER16: each track can loop its own steps
  at its own rate. In TRACK MENU › SEQUENCE, hold SHIFT for RESET (knob 4: FREE, PATTERN, 1/2/4/8/16 BARS), RATE
  (knob 5: 1/32 to 1/4, with triplets) and LENGTH (knob 6). Hold a step and press another to set the loop. SHIFT +
  PATTERN works the same on every page: the first press shows LENGTH, the second TRACK LENGTH, and BACK leaves. A
  pattern still ends on its own length; each track wraps on its own. Saved in native projects.
- **Track direction**. In **TRACK MENU › SEQUENCE › STEP**, leave all steps unselected and turn **SHIFT + knob 1**.
  Each pattern remembers the direction of each track. FORWARD and REVERSE loop in one direction. PENDULUM
  turns around after playing each end once. PING-PONG plays each end twice. Use RESET FREE to hear the return
  trip across pattern boundaries. Holding or selecting steps keeps knob 1 on OFFSET.
- **PATTERN CHAIN**, the idea after tristantinus's EMBER16: press PATTERN, then hold down the pattern keys you want.
  Those patterns play from left to right and loop, starting with the leftmost: at once when stopped, at PATTERN
  QUANTIZE while playing. Patterns between the keys stay out. A key joins as long as another is still down, so you can
  also hold one and tap the rest. The chain plays on when you let go. **UTILITY › PLAYBACK › SEQUENCE › CHAIN ORDER**
  at ORDER HELD plays the patterns in the order you pressed them instead, starting with the first. LEFT TO RIGHT is
  the default, and a change counts from the next chain. The chain's keys light dim white. SHIFT + a pattern key keeps the
  chain: that pattern plays next, at the end of the current one (at once when stopped), and its key blinks until
  then. One of the chain goes on from there; one outside it plays once, then the chain resumes with the entry after
  the one that was playing. A single pattern key, a switch from SCENE MANAGER or MIDI, another scene or opening a
  project ends the chain, stopped or playing. Song mode does not take a chain, as it takes no pattern switch.
- **FOLLOW ACTIONS** from tristantinus's EMBER16: after COUNT plays, with
  CHANCE, a scene, a pattern or a single track moves on by NEXT, PREV, FIRST, LAST, RANDOM, OTHER or GOTO; scenes and
  patterns can also STOP. In SCENE MANAGER, hold SHIFT on the PATTERN tab to edit the focused scene's or pattern's rule
  on knobs 3–6. A scene counts plays or bars. On the TRACK tab, knobs 3–6 edit the chosen track's rule. Switches land
  on the pass end. A pattern chain counts as one pattern, and the action ends it. Song mode and your own scene or
  pattern choices go first. RENDER AUDIO repeats the same choices every time. Saved in native projects.
- **Conditional trigs** on SEQUENCE. Hold SHIFT and turn knob 2 for CONDITION. Hold a step or select targets to
  edit just those steps. With no selection, you set the track default. ALWAYS overrides a track condition.
  Pick 1ST for the first pass after PLAY or a pattern change, !1ST for every later pass, or A:B for pass A of
  each B passes (2–8). A fill on 4:4 at 50% has a one-in-two chance on every fourth pass. SHIFT shows the
  conditions and chances under the triggers. These settings travel with the project and the stock sidecar.
- **STEP PROBABILITY** from tristantinus's EMBER16: each step can have a chance
  to play, from 0 to 100 %, and each track has a default (100 %, always). On SEQUENCE, hold SHIFT and turn knob 3.
  With a step held, it sets that step's PROBABILITY. With target steps it sets those steps; otherwise it sets the
  track's default. TRACK MENU shows the track's default as PROB on the SEQUENCE card; with the card focused, knob 6
  sets it. With a step held on TRACK MENU, knob 6 sets that step's chance whichever card has the focus: 0 to 100 %,
  then the CONDITIONs from 1ST to 8:8 (from mtslp's [opensp](https://github.com/mtslp/opensp)). A step that loses
  plays nothing: no note, locks or ratchets.
  This works on SAMPLE, THRU, EXTERNAL MIDI and PLUGIN tracks, and on a POLYMETER track's own steps. Every
  start rolls again. RENDER AUDIO rolls the same way on every render, so stems match the mix. Native projects and exported packages keep both values for DriftOS.
- **GENERATE**, a rhythm generator for each track. Tap the **GENERATE card on TRACK MENU**, which also shows whether it
  is on and what it plays (a THRU track has none), or GENERATE beside STEP or ROLL on SEQUENCE, or the knob strip tab
  there. SHIFT + strip HOLD opens and closes it from any screen, and STEP or BACK returns. It starts as a Euclidean
  rhythm of four hits in 16 steps. Tap GEN OFF or the ring's centre to hear it, and drag the ring to turn it. PLAY uses
  the generated rhythm, GATE plays only the stored steps it hits, and ADD fills the gaps between them. Eight tabs
  change the panel beside the wheel and the knobs. Knobs 5 and 6 are WOGGLE and its RATE, with SEED and CLOCK on SHIFT,
  except on BEAT, FEEL and JAM, which use them for the kit, and on NOTES. A **green loop** in the top row means the
  same steps play even if rolls, accents or timing vary. A **colour-shifting die** means the pattern can change between
  passes. Tap it to see why. The **selector** reaches every control but the loop or die and the step cells on TRACKS:
  turn it to move, push to press a key or take hold of a value, turn to set it, and push again or press BACK to let go.
  SHIFT + turn jumps from group to group, and sets a value in fine steps while you hold it.
  - **RHYTHM** has 84 named rhythms from around the world. Tap **LIBRARY** for its eight pages: BASICS, AFRICA,
    CARIBBEAN, SOUTH AMERICA, MIDDLE EAST, EUROPE, SOUTH ASIA and EAST ASIA. BASICS also has EUCLID, and RANDOM, which
    gives each step a chance of HITS in LENGTH. Rhythms in 5, 7, 9 and other counts are here too. Set the pattern or the
    track's loop to a multiple of the rhythm's length, or it starts over early where the loop ends. Pick BODY, ECHO
    (half a cycle later), GHOST (the rests) or HALF. Knobs 1–4 are CELL, HITS, LENGTH and ROTATE. A LENGTH of 0 follows
    the track's loop. Named rhythms bring their own count and length.
  - **MOTION** decides what moves. FIXED repeats the figure, REACT also answers the kit and plays the four-bar phrase,
    and EVOLVE lets WOGGLE move the hits too. Try SON on REACT with WOGGLE at 45%, RATE at 1/4 and SEED 01: accents and
    small timing shifts fade in together, the start of each cell stays on time and weaker notes move by up to 1/8 of a
    track step. Programmed notes keep their velocity and, in ADD, their timing. RANDOM still redraws its hits. EARLY,
    LATE and the VEL range show the largest moves. On EVOLVE, connect HITS, ROTATE and VEL beside the scope and drag
    each one's depth. ROTATE turns the whole cell. VEL shapes accents on generated notes, from 40 to 127 at full WOGGLE
    and depth. INPUT feeds them the WOGGLED value or the STEPPED one. CLOCK switches from SYNC, 1/16 to 4 bars, to FREE,
    0.05 to 20 Hz, which keeps its speed in seconds when the tempo changes. **DRIFT** times every step that plays by the
    woggle's voltage at that moment, up to half a step early or late at 100%, even with WOGGLE at zero. The voltage
    never sits still: at each clock it heads for the new sample, overshoots a little and settles, at a speed SMOOTH
    sets. It leaves the rhythm alone, and rolls move with their note. CLEAR takes all movement off in one undo.
  - **BEAT** picks what the whole kit plays. **KIT STYLE** sets how it grooves. ORIGINAL plays it as DriftOS did before
    styles, and new kits start there. The others are HATS (an open hat answering the closed hat over a tight kick and
    snare), DRIVE (four on the floor), SHUFFLE, LAZY, HALF TIME, CLAVE (built around the rhythm one of its tracks
    plays), NEW JACK (hard triplet swing), TRAIN (rolling in two on soft snare strokes), BOOGALOO (a Latin kick and
    bell), FUNK (one drum at a time, with ghosts around the backbeat) and ELECTRO (a drum machine for breakers, dead on
    the grid). Picking one brings GROOVE to 50% and a light FUNKY ROLL. Every style but ORIGINAL has **six beats** of
    its own, each with its own kick, backbeat, hats and percussion. Tap a tile for BEAT A, then set TILES SET to BEAT B
    and tap another. **MORPH** walks the kit from one to the other a step at a time, and every setting between them is a
    beat that holds together. **AUTO MORPH** goes there and back by itself over 4 to 32 bars. **KIT SEED** gives every
    part of the kit a new beat in one tap, 32 of them in every style, and MORPH works with those too. CHANGES says
    whether a tap reaches the WHOLE KIT or only this track's part, so you can keep the drums and change the hats. With
    **MY PARTS** on, steps you programmed, recorded or imported play as you wrote them and the rest of the kit fits
    around them. The clap joins your snare, the kick stays off it (DRIVE keeps its four), the hats share the steps, and
    percussion and toms answer in the gaps. Tracks without a generator count too, and stay bare. With one, GROOVE can
    add soft strokes around your steps and a turn at the end of every fourth bar. Morphing to BEAT B hands your tracks
    over a step at a time, and turning it back returns them. With MY PARTS off, PLAY puts the generated part in place of
    your steps. Your steps stay in the pattern either way. The first style you pick for a kit turns it on.
  - **FEEL** is a pad: up for busier, down for thinner, left to push, right to lay back. **GROOVE** sets how much of the
    style you hear: accents, late weak sixteenths and soft ghost strokes. From 40% the kit holds its bar and leans into
    the turn at the end of every fourth; FIXED repeats one. A named rhythm keeps all its strokes, with accents that
    follow its long and short gaps. From 70% hats, percussion and toms add a soft stroke at the end of its longer gaps.
    A track you have not used GENERATE on joins the style and amounts of the kit already playing. With GROOVE up,
    **FUNKY ROLL** belongs to the hats, percussion and toms. Their rolls build into the next beat or die away after a
    hit. Every roll keeps strict time, and one that builds lands on the next step. SHUFFLE, NEW JACK and TRAIN roll in
    triplets. HATS, LAZY and ELECTRO keep to even strokes, and the other styles may gallop or drag. The snare rolls only
    its ghost strokes, and the kick and the open hat stay single. Turn it up for more places over the four-bar phrase,
    then for longer rolls. Without GROOVE it adds quiet doubles at 25%, answers on offbeats at 45–65% and four-stroke
    pickups above 75%. The roll leaves the first pulse clear on multi-step cells. It reads nearby programmed and
    generated hits. With a linked kit, even different rates and loop lengths contribute where their steps line up.
    Otherwise the rates and lengths must match. Live mutes, solos, conditions and track or step probability decide which
    hits count. The roll shortens around busy beats and swing. Muting the rolling track cancels pending roll taps. Old
    BURST settings play as saved until you edit FUNKY ROLL. Tap a step below the pad to pin a hit, rest it or let it go.
  - **KIT** lets generators play together. Enable GENERATE on several tracks and tap **LINK ACTIVE GEN**. AUTO assigns
    parts by sample name. Leave your programmed drums as they are, even with GENERATE off. A clap can catch a skipped
    snare, closed hats cover a muted open hat and percussion can move to a quieter subdivision. The first two drums with
    the same role get different parts. Choose a role yourself for an unfamiliar sample. ROLE BEAT plays the suggested
    part and MY RHYTHM the cell you chose. Under **LISTEN TO**, pick a drum that has programmed steps: the part answers
    it at once. OFF removes the role from one track. **UNLINK ALL** clears the scene's roles in one undoable edit.
    **DRUM MACHINE** on KIT plays the whole kit from one PLUGIN or EXTERNAL MIDI track, each drum on a note of
    its own: for Foundry, or a drum machine on a MIDI cable. AUTO finds the notes by the plug-in's pad names or uses
    the General MIDI drum map. Tap a drum to hear it, see its part, change its note or switch it off. It is off by
    default.
  - **NOTES** gives the kit a **BASS**, a **LEAD** and **CHORDS**, one part to a track. BASS and LEAD play one note at
    a time. They take their rhythm from the KIT STYLE and its beat like the drums, so the bass sits on the kick, except
    in DRIVE, CLAVE and TRAIN, where it has a part of its own. All of them share one **KEY**, one **SCALE** and four
    bars of chords. Every beat brings its own chords. Tap a bar and a degree from I to VII to choose another, and STYLE
    to bring the beat's back. A new part joins the key and the chords already playing. The key starts on MASTER KEY and
    follows it. **LINE** has 24 lines for every beat. **MOVEMENT** at 0 keeps a line on one note of each chord, at 50
    plays it as written, and higher up makes it jump around more. **LENGTH** goes from short stabs to held notes.
    OCTAVE moves the part, and CHORD SIZE goes from fifths to ninths. A fourth part, **TECHNO**, is a short
    percussive riff, made for a strange synth sound. It hammers on one note, and a few harder strokes step out to
    another note of the chord. It plays in the gaps, off the kick and the backbeat and out of the way of the other
    parts, and it hears the steps you wrote too. MOVEMENT at 0 leaves only the rhythm. MORPH brings in BEAT B's chords,
    FILL and TURNAROUND lead into the next one, TRADE HITS lets the parts answer the drums and STRIP BACK leaves the
    drums alone. The parts work on SAMPLE, PLUGIN and EXTERNAL MIDI tracks. On a SAMPLE track, set **SAMPLE NOTE** to the
    note the sample holds. The AS-1, slices and TIME STRETCH play one note at a time, so CHORDS gives them the root.
  - **TRACKS** shows eight tracks at a time with their mutes, steps and chance.
  - **JAM** shapes a four-bar phrase in one tap per bar and holds or latches live gestures. STRIP BACK leaves the kick,
    the backbeat and an offbeat hat. LAY BACK drops the kit behind the kick. TRADE HITS keeps the closed hat's time
    while the other parts answer the kick and snare. TURNAROUND runs into every next bar. **FILL** queues one bar whose
    second half builds across the whole generated kit. **CATCH BAR** repeats the last full sequenced bar with its rolls
    until RELEASE BAR. [Open the eight-track listening lab](docs/quest/generator.html) from an extracted checkout or see
    the [Quest walkthrough](docs/quest/README.md#generate-in-depth).

  WRITE STEPS saves the roll count, speed and accents, prints the timing into each step's OFFSET within its range and
  resets DRIFT. GROOVE stays on: written steps keep the timing and level they were written with. On FIXED and REACT it
  also resets WOGGLE so the timing is only applied once.
  SEED at LINK (0) shares one stream between the tracks and draws it again on every PLAY. SEED 1–16 gives the track its
  own stream, which plays the same from every PLAY at the same place, after a reload and in RENDER AUDIO.
  **WRITE STEPS** prints the current cycle into the pattern as one undo step, within the loop and BAR MODE. GENERATE
  stays on after writing, so turn it off to hear the steps alone. Native projects and exported packages keep the
  generator for DriftOS.
  On a **PLUGIN track whose plug-in has its own sequencer**, turning GENERATE on hands the plug-in the track's notes,
  and turning it off gives its own pattern back unless the track has steps to play. After you close and reopen the
  project, choose that pattern on the plug-in's own page. If the plug-in is playing its own pattern while GENERATE is
  on, tap **PLAY … BY NOTES** above the wheel.
- **Lock end modes** from tristantinus's EMBER16: hold a step and tap a locked
  column in the knob strip to change how the lock ends. STEP ends at the next step without a lock of that parameter.
  LATCH holds the value until the next lock of it, a transport start or stop, or another pattern or scene. On a rack
  device's effect knob a third tap gives RING: at the next step the effect's input goes back to the knob value while
  its tail keeps ringing with the locked values, so a delay throw keeps echoing. The mode is shown under the value.
  VOLUME, PAN, SEND AMOUNT and MUTE take STEP and LATCH; the effect knobs of all six devices take all three (PLUGIN FX
  and ANALOG FILTER CTRL end as STEP). A value edit keeps the mode, and each tap is one undo step. To take a lock off,
  hold the step, then hold SHIFT and tap the locked column: only that parameter's lock goes, from every held step.
  The step's own notes stay. On a second page of knobs that SHIFT opens, a lock with end modes, such as DYNAMIC EQ's
  MIX, changes its mode instead. AUTOMATION clears that one, except on EXTERNAL MIDI tracks, whose effects have no
  lanes there.
  When an insert knob's lock ends, a continuous knob glides back over about 11 ms instead of jumping.
- **MUTE / SOLO MEMORY** in UTILITY, from tristantinus's EMBER16: PATTERN, the
  default, keeps mutes and solos with the playing pattern. SCENE keeps them for the whole scene. Saved projects play
  the same in both modes; the setting only decides where the next mute or solo is stored. In SCENE, unmuting a track
  also clears its pattern mutes in that scene. Mute and solo show what actually plays.

### MIDI input and chords

- **[MIDI Touch-n-Turn](docs/quest/README.md#midi-touch-n-turn).** Tap **SHIFT** three times, tap a parameter
  and move a MIDI knob or fader. Repeat for more controls. Tap a linked parameter to unlink it. Triple-tap
  **SHIFT** again to apply the map, then save the project to keep it. The top bar switches between absolute CCs
  and two relative encoder formats. A link remembers the input, channel, CC and track across page changes.
- **MIDI IN to EXTERNAL MIDI tracks** from tristantinus's EMBER16. A keyboard on
  an EXTERNAL MIDI track's MIDI IN channel plays the synth through that track: the track's NOTE plus the key's distance
  from note 60, at the key's velocity, held until you let go. Turn it off in UTILITY › MIDI › MACHINE SETTING › MIDI IN
  TO MIDI TRACKS. With REC on, the keys you play on a step are recorded as its chord, each with its own velocity and the
  length you held it, and they follow QUANTIZE. A key whose NOTE would fall outside C0–B9 plays but is not recorded.
  SHIFT + REC undoes the take. Mutes, STOP SOUND and solo silence live keys too, and a key's note-off always reaches the
  note it started. A CC or key that a synth echoes straight back is ignored. A key you let go and play again at the same
  velocity plays, unless it comes within about 50 ms of the last press (longer at a large audio buffer) or MIDI FX held
  that press back past its release. CHANNEL MAPPING (MIDI IN) shows "TRACK n SENDS HERE" when a track listens where a
  MIDI track sends.
- **Live audio on PLUGIN tracks.** Instruments that support the optional `org.sixteen.audio-input/1`
  extension receive LINE IN L/R alongside pad, sequencer and MIDI notes. Choose the input channel in the
  instrument. A separate THRU track can double the dry signal. As a chain effect the same plug-in receives
  the track audio. Other instruments keep silent inputs.
- **Listening to other tracks.** A plug-in that supports the optional `org.sixteen.track-input/1` extension, such as
  a vocoder, can take the sound of any other track on its own inputs. Choose the track in the plug-in. It works on a
  PLUGIN track, as a chain effect and in the SEND and MASTER slots. The plug-in hears the track after its effects, pan
  and mute and before its fader, one 64-frame block (1.5 ms) late, so turn the track down with its fader to hear it
  through the plug-in alone. A muted track gives nothing. FREEZE and INDIVIDUAL TRACKS renders print one track by
  itself, so the plug-in hears no other track there.
- **TRANSPOSE on PLUGIN tracks.** An instrument that supports the optional `org.sixteen.transpose/1` extension
  adds the track's TRANSPOSE itself: to the steps, to the notes you play live and, while it runs, to a sequence of
  its own. Any other instrument gets the steps' keys transposed.
- **A plug-in's own page and your steps.** An instrument that supports the optional `org.sixteen.steps/1` extension
  shows and edits the steps of the pattern on screen on its own page: the same notes as on the step keys and in the
  piano roll, in the bar the step keys show. Locks stay, and one drag there is one step to undo. If the plug-in names
  its pads while its page is open, untouched pads change to them, and back when it takes the names away. One that plays
  drums and a synth on one track can keep them apart: REC, or a pad on a held step, then replaces the notes of the part
  you play and leaves the others on the step.
- **Foundry step lights.** Open a version of Foundry with step focus and select a drum. Its hits light up on the
  step keys in its own colour. The playing step stays white. Tap a step key to add or remove just that drum, even
  when several drums share the step. Change bars with **BAR**. Close the page to see the whole track again.
- **Muting PLUGIN tracks.** In STOP SOUND mode a mute silences everything the instrument plays, held notes, drones
  and a sequence of its own included. In STOP STEPS mode the instrument's own sequence stops with the track's steps
  and comes back in time.
- **MIDI IN to PLUGIN tracks.** A keyboard on a PLUGIN track's MIDI IN channel plays its instrument: keys 0–127,
  pitch bend, sustain and the other CCs, channel and poly pressure, and program changes, with the
  transport stopped or playing. Enable the keyboard's input in **MIDI PORTS** and give it the **INSTRUMENT** role
  under **CONTROLLERS**. In **UTILITY → MIDI → PROJECT SETTING (MIDI IN)** turn **NOTE/CC** on and set the track's
  **CHANNEL MAPPING** to the keyboard's channel: track 1 defaults to channel 1, track 2 to channel 2, and so on, and
  OFF stops it. The instrument decides how many voices sound. On such a channel notes 0–15 trigger no track and CC0 /
  CC32 select no scene or pattern; a SAMPLE or EXTERNAL MIDI track on the same channel still gets its own notes. A held
  key keeps playing through a scene switch until you let go, and the sustain pedal is lifted on the instrument you
  leave. A key plays from the track's NOTE: at its default of 60 it plays itself.
- **[Chord Mode](docs/chords.md)** previews and writes up to eight pitches on plug-in, EXTERNAL MIDI and pitched
  sample tracks. Choose **TRACK MENU › NOTE › CHORD MODE**. For samples set TIME STRETCH to OFF and
  open **PLAYBACK › SET SCALE › CHORDS**. Strum up or down over 5–200 ms in 5 ms increments.
  Choose from the built-in sets, Reverie’s bundled pad sets, or your own. Hold a chord pad to sustain a plug-in preview.
  Save a native project to keep all eight notes and their timing.
- **Notes on PLUGIN tracks.** Set NOTE, LENGTH and the first three intervals (NOTE2–4) on the **NOTE** card in TRACK
  MENU. Hold a step and turn a knob to edit that step's notes or length. LENGTH there moves every note of the step's
  chord. The piano roll sets one note's length. On the NOTE page a held step takes the key you tap, and SHIFT + tap
  adds a chord note to it. NOTE defaults to 60 and sets the root for steps, pads and keys. Pads play the chord and MIDI
  IN keys play individually. REC saves the chord you play on each step, each note with its own velocity and the length
  you held it. SCALE pads record their pitch too. Steps imported from a MIDI file play the same way, a chord at its
  lowest note's velocity and length.
- **Pitches on steps from the SCALE pads.** With SCALE lit, hit a pad and press a step key to put that pitch on the
  step, or hold a step key and hit the pad. Pads held together write a chord on a PLUGIN or EXTERNAL MIDI track. It works on
  SAMPLE, PLUGIN and EXTERNAL MIDI tracks, and the step holds the notes REC would store for the same pads. Each track
  keeps the pad you hit last on it, so another track, scene or pad mode in between changes nothing.
- **PLUGIN velocity** starts ON. Use knob 4 on HOME, knob 2 on TRACK MENU › NOTE or knob 1 on TRACK SETTING.
  OFF sends steps, pads and keys at 127 before MIDI FX. REC keeps the velocities you played either way, so turning
  VELOCITY back ON restores the dynamics.
- **SAMPLE velocity** starts ON for one-shots. DriftOS uses the track's LOOP setting to choose the default.
  Turning LOOP on sets VELOCITY to OFF for a fixed level set by AMP ENVELOPE. Turning LOOP off sets VELOCITY to
  ON. One UNDO restores both settings. You can override VELOCITY in TRACK SETTING. Loading another sample leaves
  that choice alone. Old machine-wide PAD VELOCITY settings are ignored. PAD CURVE still shapes the pads.
- **EXTERNAL MIDI velocity** defaults to 100 for pads and steps. Set the track's NOTE velocity to OFF
  to follow the pad or step velocity. Set a step's own VELOCITY lock to OFF to silence its notes.
- **[MIDI FX](docs/performance-midi.md)**. EXTERNAL MIDI and PLUGIN tracks have three slots per scene.
  Choose from 17 effects, including HARMONIZER, QUANTIZER, STRUM, HUMANIZE, CHANCE, UNISON, PLAY FX,
  MIDI DELAY and GRID GROOVE. The first 13 follow tristantinus's EMBER16. On the TRACK
  MENU, the first tap on a MIDI FX tile puts its values on the knobs. The second opens the MIDI FX page with SLOT,
  SELECT FX, BYPASS, PATTERN OFF and FREEZE TO PATTERN. Hold SHIFT for values past the sixth. PATTERN OFF plays the
  current pattern's steps dry. FREEZE TO PATTERN (EXTERNAL MIDI tracks) writes what the effects play into the next
  empty pattern as steps and locks, and queues it. UNDO in its report restores both. With no empty pattern, or with
  SHIFT held, it asks before replacing the shown pattern. Freeze captures whole A:B cycles starting on pass one.
  Freeze keeps 1ST and !1ST notes on their intended passes. Other tracks keep counting their original passes.
  Freeze leaves the pattern unchanged if the loop, conditions or first-pass echoes need more bars than BAR MODE
  allows, or if different first and later chords need the same step. With GENERATE on, Freeze writes its rhythm
  into the steps too.
  Tap PATTERN OFF again to hear the live generator and effects.
  Live MIDI IN keys on an EXTERNAL MIDI track play through its effects too.
  REC records the keys as you played them. Native projects and exported packages keep MIDI FX for DriftOS.
  EMBER16's MIDI FX load with its projects.

### Sample playback

- **Sound Mode** in UTILITY → AUDIO offers **Drift**, **SP16**, and **2000** and is saved with the project.
  **SP16** changes how SAMPLE tracks play in OFF, RESAMPLE and MASTER TEMPO.
  Octave-up playback decimates at whole-frame positions. Pitching down rolls off highs and lowers the level.
  The read phase and filter state carry across successive hits on the track. RESAMPLE follows the sample BPM with
  a 0.25–4× speed range. OFF loops wrap directly and require at least 128 frames.
  MASTER TEMPO uses time-domain splices and linear pitch interpolation, with the tempo ratio limited to 0.5–2×.
  Sample retriggers close the outgoing note in about 1 ms before starting the next note. The amp envelope uses stock
  timing and cubic shapes for curved attack and release. The internal RESAMPLE recorder takes the selected OUT 1–2
  pair at half level and follows its mute gate. The stock main bus sums in float without the optional soft limiter.
- **2000** in UTILITY › AUDIO › Sound Mode gives SAMPLE tracks linear repitching and the VMPC2000XL amp
  envelope. LEVEL, ATTACK and DECAY run from 0 to 100. DECAY MODE selects START or END. ATTACK and DECAY
  show the ramp time beside the number. AMP ENVELOPE › SETTING adjusts how velocity changes attack and level.
  TUNE runs from −120 to +120 in estimated 10-cent steps. AMP ENVELOPE, PLAYBACK and SLICE flag one-shots
  too short for the 30 ms rule. Switching modes keeps the original control values. Older 2000 projects may sound
  different with this mapping. [Details](docs/2000-mode.md)
- **TIME STRETCH → TWO BAND** adapts tristantinus's EMBER16 master tempo algorithm for streaming playback.
  On HOME, turn TIME STRETCH past WAVE to use it on one sample track. Longer grains carry the bass, shorter grains
  carry the highs, and both line up at detected hits. Pitch stays independent of tempo over ±12 semitones.
  To use TWO BAND for MASTER TEMPO in Drift or 2000, choose **UTILITY → AUDIO → STRETCH ENGINE → TWO BAND**.
  WSOLA remains the default for those modes.
  Playback and RENDER AUDIO use the sample’s saved BPM, then its bar count, and estimate the tempo from length if neither is available.
  The track mode saves with the project. The engine preference stays on the machine and also applies to RENDER AUDIO.
  A stock SP-16 reads TWO BAND as MASTER TEMPO. DriftOS restores TWO BAND from its saved settings in the package.
- **TIME STRETCH GRAIN and WAVE** from tristantinus's EMBER16. Set TIME STRETCH
  on a sample track to GRAIN to play its sample as a cloud of short grains, or to WAVE to play its region as a
  wavetable oscillator at the pad's pitch. Hold SHIFT on PLAYBACK for each mode's knobs: GRAIN has JITTER, SPEED,
  SIZE, DENSITY, SPRAY and SPREAD; WAVE has POSITION, SCAN, FRAME SIZE, MORPH, DETUNE and TONE. Every knob except
  FRAME SIZE can be step-locked and chosen as an LFO, envelope or aftertouch destination. The waveform shows the live
  grains, or the frame WAVE is playing. Both modes are saved in native projects; a stock export plays them as TIME
  STRETCH OFF.
- **16- and 24-bit sample memory** (the idea from tristantinus's EMBER16): mono and stereo 8- and 16-bit WAV, AIFF
  and FLAC files at the project's sample rate stay 16-bit in memory, and 24-bit ones stay 24-bit. They use half (16-bit)
  or three quarters (24-bit) of the RAM and sound bit for bit as before. Playback, GRAIN and WAVE, SLICE, waveforms,
  render, preview and sample edits all read them. 32-bit, float, MP3, resampled and multichannel files stay float. The
  memory meter shows the smaller size.
- **Slice 1 can start later** (the idea from tristantinus's EMBER16): in SLICE › CUTS, select slice
  1 and drag its START grip or turn knob 3, to skip silence or a count-in. A detent moves 1/128 of the view; SHIFT moves one frame. GRID keeps
  the moved start and divides only what follows. Pads and slice step locks play from it. Native projects and exported
  packages keep it for DriftOS. In CHOP's **EDIT SLICES → WAVEFORM**, knob 1 selects a slice and knobs 3
  START and 4 END move its lines (1/128 of the view a detent, SHIFT one frame). **AUTO SLICE** in EDIT SLICES cuts again with the CHOP settings between slice 1's start
  and the end.
- **Slice pad colors.** In SLICE mode the pads light in the track's color, as in the stock software. To give a slice a
  color of its own (from LiveSP16), select it in SLICE › CUTS with knob 1 or hit its pad, then turn knob 6 for PAD COLOR.
  AUTO takes it off again. Colors are saved in the project and follow the slice when cuts are moved. To give every slice
  a different color in slice order, set **SLICE PAD COLOR** in UTILITY › PADS & STRIP to PER SLICE. The default is TRACK
  COLOR. The setting is kept on the machine.
- **AUTO SLICE** finds the hits from the current first slice to the end. It shows the cuts before APPLY
  makes them, and slice step locks follow in one undo. In SAMPLING/EDIT, **AUTO TRIM** removes quiet ends from the
  selection and **REVERSE SELECTION** renders it backwards to a new file. Every edit in EDIT keeps the sample's
  resolution: a 24-bit or float sample stays one.

### Live sampling

- **LIVE SAMPLING on 16 tracks.** The screen opens on the current scene. An empty SAMPLE track is framed
  red with a bar showing REC LENGTH, or RECORDABLE below one beat and at MANUAL. Unsaved take names are red.
  In PLAY or TRACK pad mode, hit an empty SAMPLE pad to record. With RETRO off, it starts immediately
  outside a count-in while stopped, or at the next PATTERN QUANTIZE boundary during playback.
  Hit the same pad again to finish early: the take ends on the next PATTERN QUANTIZE boundary (its tile blinks until
  then), so it begins and ends on the grid. With PATTERN QUANTIZE OFF, or while stopped, it ends at once.
  While stopped, REC arms the track and waits for PLAY.
  Each track has its own SOURCE for the session. Simultaneous recordings must share an input pair, or one track.
  Use knob 1 to select the track and **SHIFT + knob 1** to set SOURCE. Set track 12 to LINE IN L
  and track 13 to LINE IN R, then hit both pads before the same bar line with PATTERN QUANTIZE set to BAR
  and playback running. [Record two mono takes](docs/quest/README.md#record-two-mono-takes-at-once)
  SAVE and UNLOAD act on the chosen track. Push the selector, or tap the framed
  track, for one mono waveform or separate L and R waveforms on stereo takes, plus NORMALIZE, OVERDUB and SAVE ALL
  LIVE TAKES. Takes are named as the stock unit names them (`bpm120_4beat_0.wav`). REC LENGTH runs 1/4 BEAT …
  32 BEATS and MANUAL. Choose **TRACK CYCLE** to record one cycle of the selected track's sequencer length and rate.
  Start playback and tap an empty Sample pad to arm it for the next start of that track's cycle. This setting uses
  the track's grid even if PATTERN QUANTIZE is set to another boundary. With RETRO on, the take ends at that
  boundary and captures one cycle of preceding audio. INPUT MONITOR (knob 6; SHIFT + knob 6 for MONITOR LEVEL) starts OFF.
- **Sample one track while the whole song plays.** SOURCE also lists **TRACK 1 … 16 OUT** (the picker's ONE TRACK): that
  track alone, after its FX and fader, without the other tracks, the SEND and MASTER FX or the monitored input. Print a
  vocoder part to a pad over the running song, also with RETRO, OVERDUB and LOOP AFTER REC. A muted track records
  silence. SAMPLING/EDIT has the same list. There the input is not heard while SOURCE is RESAMPLE or a track, so the
  microphone stays out of a RESAMPLE take.
- **LIVE SAMPLING overdub** is in the waveform view after a take is looping. Select an input source, then arm OVERDUB.
  Another track's output works too, the take's own does not. At the recorded tempo the pass starts at the next loop wrap. A stretched loop cannot overdub. UNDO LAYER recalls the previous mix from up to eight saved layer versions.
- **LIVE SAMPLING RETRO**. Turn knob 5 to RETRO ON to capture what just played. With REC LENGTH below 32 BEATS,
  REC takes the latest completed window shown in the ring view. The window advances on each bar line for 4, 8 and
  16 BEATS, and on each beat for shorter lengths. With fresh input history, REC can arm for the first available
  bar or beat. At 32 BEATS, the window ends at the next PATTERN QUANTIZE boundary. LIVE SAMPLING buffers input from
  when RETRO goes on with the screen open (or the screen opens with RETRO on), or from the first REC. Any earlier
  part of the window is silent. Quantized RETRO follows both ends of the phrase across internal tempo changes.
  A take lands on its track as a looped sample with TIME STRETCH on (the track's own mode, else MASTER TEMPO),
  with its BPM in a `.wav.dat` beside the WAV. LOOP AFTER REC plays it as
  recorded at its own tempo. When the tempo moves away (or back), the loop plays on until its next pass in the bars,
  then starts again there, stretched (or as recorded), so its phrase stays where it was. A PLAY-key pause fades the
  loop. A MIDI Stop can leave it sounding. Continue resumes at the loop's position in the phrase and plays the
  whole loop again from its next pass. A stretched loop follows later tempo changes through TIME STRETCH.
  OVERDUB waits until the tempo is the take's again. A followed clock's tempo moves all the time, so the loop
  plays stretched. With a steering clock or missing timing history, the length uses the tempo at the end of
  the take. A 32-beat take with PATTERN QUANTIZE OFF uses that tempo too. A length over 64 seconds is halved until it fits.
  Switching input pairs, opening a project or creating one starts fresh history. Missing audio is silent and the take
  still ends on the selected beat. The WAV in `Recordings/` keeps a beat on either side for NUDGE. Pads and saved
  projects use the selected window. LOOP AFTER REC is canceled if its track is in another scene.
  SAVE keeps the chosen track's take, and SAVE ALL LIVE TAKES in the waveform view keeps outstanding live takes across
  scenes. An unsaved take does not hold up OPEN or CREATE NEW. Its WAV stays in `Recordings/`, and the question about
  unsaved changes says so. A take that is armed or recording has to stop first.

### Touch strip and pads

- **Touch-strip SCRATCH** from LiveSP16. Press SHIFT + touch-strip MODE to enter or leave SCRATCH. Start a sample and
  move along the strip to scrub its playback region. HOLD keeps the platter in place when you lift. Under
  UTILITY › PADS & STRIP › TOUCH STRIP, SCRATCH LAW switches between VELOCITY and DIRECT position, and STRIP ACTS ON
  chooses held pads, the selected track or all tracks. XFADER and XY FX take priority when assigned to the strip.
- **Touch strip quick map**. Hold strip **MODE** and turn a control that ASSIGN offers, on its usual page: a
  track's VOLUME, PAN, PITCH, VELOCITY or SEND AMOUNT, an EXTERNAL MIDI track's CC1 and CC2 controls, or a MIDI FX knob.
  It joins the next free place on USER 1, and the strip switches to USER 1 so you can play it right away. When
  the strip is already on USER 2, it joins USER 2. Hold MODE and turn a mapped control again to remove it. Each
  control maps once per hold, so you can map several in one hold. Let go of MODE without turning anything to open
  the editor, or to clear a place when a bank already has all eight. MIDI-learned CCs coming in from outside do
  not map. UNDO takes back each mapping.
- **Touch strip and MIDI FX**. Hold strip **MODE** and let go to open the editor. Tap USER 1 or USER 2,
  select an EXTERNAL MIDI or PLUGIN track, then choose **PRESETS › GATE ARP**. Set the track's NOTE and NOTE2–4
  to a chord, or switch NOTES to HELD KEYS and hold scale pads or keys on the track's MIDI input. Touch the
  strip to start. Slide up for longer notes, turn knob 1 to move the phrase in scale, and press HOLD to keep
  it playing after lift. Tap STRIP to change between gate, rate and pitch. Touch Arp plays directly to the
  selected track without using a chain slot. With HELD KEYS selected, live keys supply the chord while that
  bank is armed. HOME shows **ARP KEYS** over the knobs while keys feed the arp. Switch Touch Arp off
  to play those keys normally. Record captures the input notes. The generated phrase is live only.
- **Live root and scale**. Tap **SCALES** on PLAY. Tap a root and one of 14 scales, or turn knob 5 for
  root and knob 6 for scale. The next arp trigger uses the new key, even under HOLD. Each USER bank
  remembers its own root. Tap **TRACK** to follow the track again. Tap **PIANO ROLL** or press BACK
  to return to PLAY, where knob 5 controls octaves. You can press the hardware **SCALE** button and
  play pads with either screen open. Turn on **LINK PADS** on the grid to give the pads the same root
  and scale as the arp. Drum Map keeps its assigned notes. Choose **NOTES › HELD KEYS** to feed the pads to the arp.
  [Scale order and controls](src/gui/screens/touchstrip/Commands.md#live-scales)
- **ASSIGN** gives each USER bank eight simultaneous controls. The quickest way is the quick map above. Or turn
  a parameter on its usual page, open the editor, choose a USER bank and tap **ASSIGN › ADD** with its name. Or tap an empty place, then
  a group, slot and control. To sweep a running MIDI FX chain, leave Touch Arp off, set ACTS ON to the selected
  track on PLAY and assign the chain's ARP rate or NOTE ECHO feedback. Check that CC rows are active. The six
  ASSIGN knobs set bottom, top, curve, smoothing, direction and active state. Tap the selected place again
  to replace it. With Touch Arp off, tap a meter on PLAY to edit that mapping with the same six knobs.
  Presets leave mappings intact. The two banks are saved with the project.
- **Touch-strip REPEAT layouts** from LiveSP16. In UTILITY › PADS & STRIP › TOUCH STRIP, REPEAT ZONES offers the
  original four rates, six rates with 1/8 and 1/16 triplets, or eight rates from 1/2 to 1/64. REPEAT PRIORITY defaults to
  HELD PADS. Choose STRIP ACTS ON to give the configured target precedence. HOLD keeps the rate for held pads.
  REPEAT VELOCITY sets how loud the repeats play. PRESSURE, the default, follows how hard you hold the pad. FIXED
  plays every repeat as loud as the first hit (with PAD CURVE FIXED, at the fixed velocity).
  In SCALE mode on a PLUGIN track, each held pad repeats its own note. For a drum roll, hold a hi-hat, slide
  up the strip for faster hits, then tap a snare. Releasing the snare leaves the hat rolling. This works with
  chromatic scales and drum maps. The running transport supplies the grid. With playback stopped, the first
  hit sounds immediately and the repeats follow the current tempo.
- **USER2 XY FX** (UTILITY › PADS & STRIP › TOUCH STRIP): turn it ON and the strip in USER2 mode plays the current
  XY FX: its position moves X and Y together, as the XY FX screen's STRIP does, and letting go releases it. With the
  strip's HOLD on, the effect stays where you left it until HOLD goes off or the strip changes mode (from mtslp's
  [fork](https://github.com/mtslp/DriftOS)). That holds for the screen's STRIP too, whatever the screen's own HOLD is
  set to. Other strip modes and USER1 are unchanged.
- **Touch-strip PITCH on plug-in tracks, and PITCH MODE**. The strip's PITCH now bends PLUGIN tracks too, on a fixed
  ±2 semitones. UTILITY › PADS & STRIP › TOUCH STRIP › PITCH MODE switches between BIPOLAR (the middle is 0,
  ±PITCH RANGE) and UP (the bottom is 0, up to +PITCH RANGE). Plug-in tracks always bend ±2 (UP: 0…+2) whatever PITCH RANGE the samples
  use; a MIDI-dialect plug-in bends within its own range. MOTION RECORD of PITCH follows the mode.
- **Aftertouch feel** from tristantinus's EMBER16: UTILITY › PADS & STRIP ›
  AFTERTOUCH FEEL sets AT SENSITIVITY, AT CURVE, AT THRESHOLD and AT ATTACK for the machine. AT RELEASE, set per project (a
  UTILITY row, or AFTERTOUCH SETTING encoder 4) and per AFTERTOUCH SETTING place (RELEASE, encoder 3), sets how a
  pressed sound settles back after a lift. MIDI channel and poly pressure out follow the same times. The defaults
  play as before.
- **Live modulation on the knobs**: when an LFO, envelope, aftertouch, touch strip row, step lock or motion lane moves
  an effect knob of any of the six rack devices, the knob shows a dot at the value the effect hears now, a lock's
  return glide included. FX page and TRACK MENU columns show a tick, and the effect pictures follow it. VOLUME, PAN, SEND and PITCH show their heard
  values as a tick on the HOME dock, TRACK MENU's MIXER card, PLAYBACK and the MIXER dock, and the MIXER and OUTPUT
  SETTING strips mark the heard volume on the meter and the heard send and pan on the S and P rings. The readout
  stays the set value.
- **Send hint**: when DESTINATION, DESTINATION 2, ENV DEST, AT DEST, an aftertouch place or a touch strip USER row
  targets SEND AMOUNT but the send cannot be heard, a caution toast names the reason for 3 s. The reasons are FX MODE MASTER, no SEND
  FX, SEND return 0, or POST with VOLUME 0. It shows once per change and after a project opens; tracks that fall silent
  together share one toast. The log keeps it.

### Display and monitoring

- **WAVEFORM STYLE** (UTILITY › DISPLAY): STANDARD, the default, or TWO TONE from tristantinus's EMBER16. TWO TONE
  draws the peaks in a muted tone and the loudness in a strong tone. It applies to every sample waveform in
  PLAYBACK, SLICE, SAMPLING/EDIT, the TRACK MENU thumbnail and LIVE SAMPLING, in every theme.
- **ANIMATED FX ICONS** (UTILITY › DISPLAY, ON by default, from tristantinus's EMBER16): while a track plays or has
  just sounded, its FX cards in TRACK MENU move with their effect at the rate and depth set on the effect's page.
  Modulation effects sweep, TREMOLO swells, delays and reverbs echo, and dynamics move with the level. Bypassed
  effects stay still; choose OFF for still icons.
- **PAD TRIG FLASH** (UTILITY › PADS & STRIP, ON by default): ON flashes a track's pad white each time the track
  plays, from a step, a MIDI note or a retrigger as well as a pad press, in PLAY, TRACK and MUTE modes. It is the same
  flash as a press. Muted and empty tracks, and SLICE and SCALE pads, keep their own lamps. The setting is kept on
  the machine.
- **TRACK TRIG FLASH** (UTILITY › DISPLAY, ON by default): OFF keeps the track tiles on HOME and TRACK SETTING still
  when a track plays or its pad is pressed. The level bars still move.
- **SCROLL NAMES** (UTILITY › DISPLAY, ON by default, in every theme): a name too long for its place, such as a
  track's sample or plug-in name, scrolls after a short hold. The PLUGIN card keeps its caption in place.
  In LIVE SAMPLING, only the selected track's sample name scrolls.
  Long encoder values, including plug-in filter names, scroll within their own column. OFF shortens long names
  in the middle instead.
- **TOUCH BUTTON RESPONSE** (UTILITY › DISPLAY, from tristantinus's EMBER16): ON TOUCH, the default, makes the
  header keys, the side buttons and a message's buttons act as soon as you touch them. ON RELEASE lights them on the
  touch and acts when you lift your finger on the same button, as the stock firmware does; sliding off before lifting
  cancels. Screens, lists, tiles and drags respond to the touch either way.
- **PREVIEW MONITOR** (BROWSE › SETTING, from tristantinus's EMBER16): MASTER + HEADPHONES, the default, or
  HEADPHONES to hear the preview only in the headphones, so it never reaches MAIN or a resample. Without a headphone
  output (the desktop builds) the preview plays on MAIN either way. PREVIEW MONITOR and PREVIEW VOLUME are kept after a
  power-off, and FILES uses the same choices (its PREVIEW SETTING).
- **1.60 LFO speed and volume knob** (measured on the stock firmware by tristantinus for EMBER16): a free-running
  LFO's SPEED runs as on 1.60, where a higher value is slower: 16 Hz at 0, about 2 Hz at 21 (the default) and one cycle
  in 16 s at 127. Projects keep their SPEED values, so an LFO set earlier now plays at the 1.60 rate. The MAIN VOLUME
  knob sets PHONES and OUT 3-8 on 1.60's curve: about −7 dB at three quarters, −14 dB at half, −25 dB at a quarter and
  −44 dB just above the stop. MAIN itself only goes silent at the stop.
- **TRASH AUTO-EMPTY** (UTILITY › SYSTEM, OFF by default, from tristantinus's EMBER16): choose 7 DAYS or 30 DAYS to
  delete older Trash entries for good each time FILES opens. This covers the library and every writable volume, skips
  read-only ones, and never runs while the clock is unset.

### Modulation and envelopes

- **Second LFO destination** shares the same waveform and has its own bipolar depth. Hold SHIFT on LFO for
  DESTINATION 2 and DEPTH 2.
- **STEP PROB and STEP MUTE** are under SEQUENCE in either LFO destination list on every track type.
  STEP PROB adds up to ±100 percentage points to the step’s locked chance or the track default, limited to 0–100%.
  STEP MUTE skips the step, its locks and repeats. Live pads, ringing notes and saved mutes stay as they were.
  Turn up DEPTH to skip more of the positive half of the wave. Negative DEPTH 2 selects the opposite half.
  Try FREE mode with SQUARE, SYNC, SPEED 2 steps, PHASE 0 and DEPTH 127. STEP MUTE lets steps 2, 4, 6… through.
  The sequencer samples the LFO before swing and offsets, after checking CONDITION and before the hit can restart
  the LFO. POLYMETER and GENERATE use the same rule. PLAY and scene changes clear earlier LFO step locks.
  FREEZE TO PATTERN keeps the decisions in the take. If a synced cycle exceeds BAR MODE, the take can
  cover only part of the cycle. On GENERATE, PRE LFO shows the pattern before live step modulation.
- **Modulation envelope** on sample tracks. On AMP ENVELOPE, tap ENV DEST or turn knob 6 to choose a target
  such as a filter's CUT OFF. Hold SHIFT to see the second envelope. Drag A, H and D or turn knobs 1, 2 and 5
  for attack, hold and decay. Knob 6 sets signed depth (−64 to +63). Zero depth or NONE switches it off.
  Set ENV DECAY to AMP to follow the volume envelope instead.
- **Envelope and aftertouch routing** is also available under LFO → SETTING. Audio tracks have ENV DEST and AT DEST
  with independent bipolar depths.
  EXTERNAL MIDI tracks offer live pad pressure under AT MODE (OFF, CHANNEL, or POLY).
- **TRACK MENU MIXER** shows the track meter and puts VOLUME, PAN and SEND on the encoders. Tap the focused
  card to open MIXER.
- **Master Key** is on BPM/QUANTIZE. Each track can use AUTO, FOLLOW or OFF in SET SCALE. A key change updates
  following tracks' scale roots together as one undoable edit.
- **Amp decay and sustain** stay on AMP ENVELOPE with SHIFT held, knobs 3 and 4. AMP DECAY OFF keeps the original attack, hold,
  and release. The Playback REVERSE control changes direction while a sample plays in OFF, RESAMPLE or GRAIN
  stretch mode; in MASTER TEMPO and TWO BAND it applies from the next trigger, and WAVE ignores REVERSE. A GRAIN
  track saved with REVERSE on by an earlier DriftOS build now plays backwards; turn REVERSE off for the sound it had.
- **Aftertouch mappings** in UTILITY › PADS & STRIP › AFTERTOUCH SETTING let you assign up to eight destinations
  with independent bottom and top values. Enable AT MAPPINGS in the sample track's LFO settings to use the mappings during play.
  Pressure fades back to the track's normal settings on release. Scene import keeps the destination project's
  mappings and leaves conflicting imported mappings off.

### Stock projects and interchange

- **Stock arranger rows** come across on import and export, including scene, pattern, repeats and fixed tempo.
- **SWING reads as on the unit**: every second step is late by SWING / 300 of a step, so 100 %, the unit's most, is a
  third of a step, and a stock project's 52 % is 52 % here. DriftOS goes on to 225 % (three quarters of a step); the
  unit cannot play more than 100 %, so an export writes 100 % and a package's sidecar keeps the rest. A project saved
  by an earlier DriftOS build counted SWING in % of a step: it shows three times the number when it opens and plays
  as before. A stock project imported by an earlier build keeps its number, which is the stock file's, so it now
  plays as the unit does; a SWING you changed after such an import keeps its number too and plays a third as late as
  it did. Opening the stock `.prj` again imports it afresh.
- **Stock MIDI note length with swing** follows the unit on imported MIDI and AS-1 tracks, MIDI OUT included. Swing
  delays the onset and the release uses the note's length and offset on the straight grid. When the swing delay
  reaches the end of a very short note, DriftOS plays its programmed length from the delayed start. Recording, WRITE
  STEPS and FREEZE TO PATTERN add the swing to the LENGTH they store on such a step, so it lasts as long as it did.
- **Stock QUANTIZE** comes across as the unit has it: OFF, 1/32, 1/16T, 1/16, 1/8T and 1/8, and live recording on a
  track without its own POLYMETER loop follows that grid. PATTERN QUANTIZE keeps STEP, BAR and PATTERN. A stock
  project imported by an earlier build keeps the QUANTIZE that build gave it; open the stock `.prj` again for these.
- **Project exchange** has partial support for SP-16 Shared Standard draft 0.1. SAVE AS PACKAGE carries forward the
  imported project tree, including unfamiliar properties and nodes. DriftOS stores bars 5–8, track names, extra
  effects, modulation, Master Key, Drum Maps and CC3/CC4 in the project's `driftosExtrasV1` property and, when
  available, its `.prj.sp16x` sidecar. DriftOS restores these settings only when the stock fingerprint matches.
  After an edit in the stock software, each step whose notes stayed the same still gets back its notes' own
  velocity, length and start, notes 5–8, STRUM, BANK and PROGRAM.
  When you reopen a matching package, settings you switched off in DriftOS stay off even if the imported
  project still contains the other app's original values.
  Stock firmware saves an opened package as a `.prj` without these settings. Keep the package beside the `.prj` or in
  `PIONEER DJ SAMPLER/Projects/` on the connected stick: DriftOS takes the settings from it when you open the `.prj`.
  It also puts back the LFO settings, pattern lengths under 4 steps and other values
  that stock replaces when it saves. Packages from earlier releases work too.
  If another app owns the sidecar, the package keeps that file byte-for-byte. DriftOS then stores its extras only
  inside the package's project.
  After edits, the other app may reject its original sidecar if its fingerprint no longer matches. The shared
  multi-app sidecar format is still open for agreement.
  **Keep a native `.sixteen` copy when moving between DriftOS versions.** Older builds read only the first four
  bars of a package. Saving a package again in `v0.0.5-alpha` also drops per-pattern MIDI programs.
  Builds without TWO BAND open that mode in a package as MASTER TEMPO and skip its stretch locks.
  Re-saving a package in a build that predates GENERATE drops its generator settings.
- **Projects edited in stock** keep the edits, and the DriftOS settings of everything the edits left alone. Copied
  patterns and scenes bring their DriftOS settings along, recorded motion included. Where an edit contradicts them,
  stock's version counts: changing notes 2–4 of a chord drops notes 5–8, clearing a track's steps drops its bars 5–8,
  and another effect, track type or slice grid starts without the old one's DriftOS settings. After a save under a new
  name, DriftOS looks for the package with the same contents among the 32 newest in those folders. If less than half
  of a project is left (a quarter may differ after a new name), or there is next to nothing in it to compare, it opens
  as stock saved it. The import report names the package. **Keep a native copy before editing in stock.**
- **Opening a native project from a newer build.** If the file format is supported, you can keep editing.
  DriftOS uses defaults for unfamiliar settings and skips locks it cannot identify. SAVE tells you how many
  values it replaced in the parts it rewrote. Use SAVE AS with a new name to keep the original intact.
- **FLAC and MP3** can be browsed, previewed, and loaded alongside WAV and AIFF. Stock package export converts
  these compressed samples to WAV.

### Sync and external instruments

- **Ableton Link** is in UTILITY → SYNC. Select it for network tempo and phase, then enable start/stop sync if wanted.
  See [Ableton Link over Ethernet and USB](#ableton-link-over-ethernet-and-usb) for cabling and the status line.
- **Follow an audio input**. In UTILITY › SYNC, set SYNC SOURCE SELECT to AUDIO IN and choose the input
  under AUDIO IN SOURCE. Play a steady beat. Once BPM/QUANTIZE shows the tempo, tap **BEAT 1** on a downbeat
  to align the bar. AUDIO IN OFFSET shifts DriftOS up to 50 ms earlier (−) or later (+).
- **EXTERNAL MIDI tracks** play any synth or drum machine over MIDI. Set TRACK TYPE to EXTERNAL MIDI. A new one starts
  on Generic MIDI: standard CC names, chords, bank and program messages. Pick your instrument under SYNTH PRESET if you
  want its control names. This one type replaces the MIDI and EXTERNAL SYNTH types of 0.0.7 and earlier. Projects
  saved with those, and stock projects with MIDI or TORAIZ AS-1 tracks, open and play as they did, with one difference:
  a DUCKER whose SOURCE is a MIDI track now ducks. It follows the track's hits, from steps, pads and MIDI IN, not its
  audio.
- **[MIDI XY and CC numbers](docs/performance-midi.md#midi-xy)**. Open MIDI XY below the mixer in an EXTERNAL MIDI
  track's TRACK MENU. Drag to send two controllers on the track's channel. Set TOUCH CC for a switch, or leave
  it OFF. Swipe the controller lists on MIDI XY, CC1 and CC2, or hold SHIFT and turn the selector to move ten
  rows. The shared XY FX pad has separate MIDI OUT settings in UTILITY and starts with MIDI output off.
- **EXTERNAL MIDI audio**. To hear the synth through the SP-16, plug its output into INPUT 1-2 and set AUDIO in
  the track's TRACK MENU (under MUTE MODE): IN 1-2 for stereo, IN 1 or IN 2 for a mono synth (played on
  both sides), OFF by default. The input then plays through the track like a THRU track: its MUTE, SOLO, level, pan,
  send and OUT ASSIGN, which the AUDIO knobs set. With AUDIO on, TRACK MENU shows DEVICE CHAIN beside the four CC
  tiles and the MIXER controls the return level. Set AUDIO to OFF to hide the chain and spread CC1–CC4 across the row.
  The mixer then controls MIDI. The effects stop processing and their tails end. Choose an input again to resume
  the same chain with its device order, settings and bypass switches intact.
- **EXTERNAL MIDI on stock and EMBER16**. Both read the same project file, which has two types: MIDI and TORAIZ AS-1.
  SAVE AS PACKAGE writes a track as TORAIZ AS-1 only when its SYNTH PRESET is TORAIZ AS-1 and its AUDIO is on. That
  type plays one note at a time there and shows the AS-1's control names. Generic MIDI and every other preset are
  written as MIDI, with AUDIO on too, so chords of up to four notes play there. A track that stock made as AS-1 stays
  AS-1 until you change its synth preset or type, also as a copy and in EXPORT SCENE. DriftOS gets its own preset and
  AUDIO setting back from the package.
- **EXTERNAL MIDI synth presets**. Choose SYNTH PRESET in TRACK MENU. The list opens with TORAIZ AS-1 and Generic MIDI,
  and the AS-1 also comes first in searches such as `as` or `toraiz`. The offline catalog includes 473 device profiles
  from MIDI Guide and Access Virus controller tables. Search for `Access Virus` to find the A, B, Classic,
  C, Rack, Rack XL, Indigo, TI, TI2 and Snow families and their keyboard and limited editions. The Virus presets
  use standard MIDI CC. Set MIDI CONTROL LoPage to CONTR on older models or Page A to Controller Data on the TI series.
  Type any part of the manufacturer or device name on the on-screen keyboard. Separate terms with spaces to
  narrow the results. The app uses a bundled search index and highlights the best match while you type. Press ENTER
  to select it. Turn the selector to highlight another result, or hold SHIFT while turning it to jump between
  manufacturers with the search field empty.
  A preset fills CC1–CC4 and names the assigned controls. Tap a CC page in TRACK MENU to put its controls on the
  bottom strip. Tap it again for controller settings and ACTIVE switches. To change an assignment, use SHIFT plus
  the selector (or tap a focused parameter card) and choose SYNTH PARAMETERS. CC3 and CC4 also take 14-bit CC and
  NRPN. Stock AS-1 tracks open with their existing mappings, monophonic notes, and bank/program behavior. Other synth
  presets support chords and standard bank/program messages. The selected preset and addresses save with the track.

  **Your own profile table.** DriftOS reads `apps/driftos/MIDI/presets.tsv`, which every update replaces. To edit it,
  put a copy at `data/driftos/MIDI/presets.tsv` and edit that. DriftOS then uses yours, and an update leaves it
  alone. If a new profile is missing after an update, compare your copy with the one in `apps/driftos`.
- **MIDI CC3 and CC4** each have six assignable controls for 7-bit CC, 14-bit CC, or NRPN. Press the selector with
  SHIFT or tap a focused card to configure it. INSTRUMENT GUIDE searches the bundled device profiles and assigns one
  control at a time. For custom [midi.guide](https://midi.guide) CSVs, choose LIBRARY / USB GUIDES and place the files in
  `MIDI/Guides/<Maker>/` in the app library or under `PIONEER DJ SAMPLER` on a stick.
- **Drum Maps** are available in SET SCALE on EXTERNAL MIDI and PLUGIN tracks. MAP lists GM and device trigger
  CSVs in the MIDI guide folders.
  The project keeps each pad's note and sound name. Choose a pad with encoder 1 or touch, then set its MIDI note
  with encoder 3. In SCALE pad mode it plays the assigned note. A step key pressed before any pad enters the track's
  NOTE when that is one of the map's drums, otherwise pad 1's drum.
- **Foundry's drums on the pads.** Choosing Foundry on a track whose SET SCALE is untouched gives it a drum map: pad 1
  Bass Drum to pad 16 Conga, with the names on the pads. Another plug-in takes the map away again unless you changed
  it. Projects from earlier versions get the map when they open, also only where SET SCALE is untouched. Their steps play
  as before. **FOUNDRY PADS** in the MAP list loads it again. To play a Keys Voice sound such as 808 Bass Keys from the
  SCALE pads, choose another scale in SET SCALE.

### Library and import

- **Files** in UTILITY → SYSTEM browses the library and removable storage. Mark files to copy or move them
  together. Rename and move show the affected native projects before relinking samples. Trash entries can
  be put back at their original paths. FIND UNUSED SAMPLES checks the open project, saved projects, and
  stock projects on mounted storage. IMPORT TO TRACK inserts a MIDI file into the selected track.
- **MISSING SAMPLES** after OPEN lists a sample only when a SAMPLE track in one of the project's scenes plays it and
  its file is gone. Samples the project loaded once and has since replaced, and samples a THRU, EXTERNAL MIDI
  or PLUGIN track only names, are left out.
- **Stock projects, packages and scenes** recognise mixed-case names on copied disks, including sample tempo
  files. If the original sample path is missing and two files share the name, OPEN leaves the sample missing
  instead of guessing. All nine stock retrigger speeds carry through track settings and step locks and play as
  stock plays them, from a quarter step to four steps apart. Earlier versions played them four times too fast. A
  project they imported is corrected when it opens, also one that was changed since. A speed you set yourself stays,
  and so does one that DriftOS cannot trace to the stock file, such as on a step you shifted, on a MIDI track you
  moved or copied, or in a scene from IMPORT SCENE. The next SAVE keeps the correction.
- **Early stock projects.** OPEN reads uncompressed and compressed SP-16 project files from internal storage
  and USB. Both `TORAIZ/SP-16 Projects` and `PIONEER DJ SAMPLER/Projects` are searched. SAVE writes a
  separate DriftOS project. Keep the original samples available. A project file alone
  can refer to audio on another disk. FILES allows copies of stock projects, packages, scenes and sidecars
  and protects the originals against moves, renames and Trash. Use a new name when exporting a package.
- **A stock project opens on a full or read-only stick too.** PROJECT NOT SAVED says why DriftOS could not save its
  copy, and the first SAVE writes it with the original stock file.
- **EMBER16 version 1 sidecars** are read beside stock projects and inside stock packages. Supported FX,
  modulation, key and MIDI extensions are restored from matching units after a stock edit.

### Playback and panel controls

- **Delays**: in DIGITAL, turning TIME crossfades to the new time instead of fading the echo out and back in; a new
  MODE option offers TAPE, where the read head glides to the new time, so the echo bends in pitch, and each repeat
  gets darker. **KILL INPUT** cuts the sound going into DELAY so the repeats already in it ring out (raise
  FEEDBACK to sustain them): tap it to latch the cut and tap again to let new sound in, or press and hold it to cut the
  input only while held. The latch is saved with the slot; loading a preset starts with it off.
- **Track swap**: TRACK SETTING swaps two tracks of a scene, with their patterns' columns, as one undo step and
  without a break in what plays; PLUGIN instruments and inserts move with their tracks.
- **Pads and keys**: every track's pad lights, empty or not, and a muted one is off (MUTE LED BRIGHTNESS in
  UTILITY › PADS & STRIP keeps it lit at a level you choose); the STOP key is lit while the transport is stopped,
  and REC and STOP keep a dim light while they are off; TRACKS goes back to HOME from any other screen.
- **STOP BUTTON** (UTILITY › PLAYBACK) controls the first STOP. By default it stops the sequence, all samples
  including one-shots, and touch strip REPEAT. Live synths and plug-ins receive note-off so their releases
  and effect tails ring out. The second press cuts everything.
  A LOOP AFTER REC take starts again with PLAY. A new pad hit restarts REPEAT.
  **SAMPLES ON FIRST PRESS** offers **STOP ALL** (default), **STOP LOOPS** (one-shots ring) and **PLAY ON**.
  Turn **FIRST PRESS CUTS REPEAT** off to keep REPEAT going. Turn **FIRST PRESS CUTS ALL** on to cut releases and effects too.
  DriftOS remembers these choices on the machine. The sample and REPEAT choices also
  apply when a FOLLOW ACTION's STOP, the song's end, an Ableton Link stop or MIDI CLOCK LOSS set to STOP stops the
  transport. A MIDI Stop only pauses, so loops and REPEAT keep playing.
- **PLAY pauses as on the stock unit**: PLAY during playback fades looping samples, regardless of the STOP settings.
  After the next PLAY they stay silent until their next step or pad hit, while a LOOP AFTER REC take resumes
  its position in the phrase. One-shots, effect tails and the touch strip's REPEAT go on as before.
- **GATE PLAY**, the DJS-1000's STOP/GATE played like a CDJ's CUE: from stop, hold STOP and press PLAY to play from
  step 1 at once, without the count-in, for as long as PLAY stays down. Let go of STOP first and the song plays on
  (from mtslp's [opensp](https://github.com/mtslp/opensp)). PLAY and STOP must come from the same device. Releasing
  PLAY first cuts voices, ordinary effect tails, REPEAT and plug-in notes and returns to step 1. XY FX stays active
  while HOLD is latched or a finger is on the XY pad or touch strip in XY mode. A second STOP still clears held XY FX.
  To keep a held effect between cues, keep STOP held and tap PLAY again.
- **Pad colors** on the LEDs are the stock unit's, for the selected pad and for the dimmer ones (measured on the stock
  firmware for tristantinus's EMBER16). 0.0.7 used paler colors made from the screen's.
- **PAD PALETTE** (UTILITY › PADS & STRIP) changes how the pads and step keys light: STOCK, the default, SOFT for the
  paler colors of 0.0.7, or AMBER for every pad in one color, where the selected pad is the bright one. It is kept on
  the machine and changes neither the project's PAD COLORs nor the screen, which shows them in the theme's own colors:
  the same hue in CLASSIC, DRIFTOS, DARK, LIGHT and CLOUD POP, and in NOIR only on the selected swatch in TRACK SETTING.
- **MOTION STEP LEDS** in UTILITY › PADS & STRIP defaults to OFF. Turn it ON to light steps dim white for
  recorded points on enabled lanes, PARAM steps and parameter locks. FULL and HALF triggers keep their track
  colour, and the playhead stays bright white. This setting only changes the step lights.
- **Pads keep the selected track** outside TRACK mode, as on the stock unit: in PLAY, MUTE, SLICE and SCALE a pad
  never changes which track is selected. Select a track with TRACK mode's pads, the rotary selector or a tap on
  HOME, or TRACK + pad with TRACK MODE at SILENT. SCENE MANAGER's SEQ. and TRACK tabs still pick their track with a
  pad.
- **The pads on SAMPLING/EDIT** work as on the stock unit. They play, mute, or play the track's slices or scale as the
  pad mode says, and never record or select: a take starts with REC. Opening the screen turns TRACK mode off, and the
  TRACK key does nothing there.
- **TIMING CORRECT** on BPM/QUANTIZE plays pads immediately. Pick a grid such as **1/16** and arm REC.
  Only the recorded note snaps to the nearest line. Play just before a beat and you hear one hit now,
  then the corrected hit on the next loop. In 0.0.7, choose the grid and leave **LIVE QNT** off.
- **LIVE QNT** also puts pad playback on the grid while the transport runs. A hit between lines waits for
  the next one. A hit just after a line plays immediately, within 25 ms or a quarter of the grid interval,
  whichever is shorter. A brief tap keeps its length. The project saves your choice. **QUANTIZE OFF**
  keeps your timing in either mode.
- **SHIFT LATCH** in UTILITY › PADS & STRIP defaults to OFF. Turn it ON to press SHIFT once for shifted controls
  and again to return to normal. DriftOS remembers the setting and starts each session with Shift inactive.
  Computer keyboard Shift remains momentary.
- **TRACK MODE** (UTILITY › PADS & STRIP): STANDARD, the default, keeps TRACK as it always was. At **SHIFT+PAD**,
  SHIFT + pad in TRACK mode selects that pad's track without a sound and the screen stays as it is; in other pad modes
  SHIFT + pad still pauses the track. At **SILENT**:
  - in TRACK mode a pad selects its track without a sound, and the screen stays. SHIFT + pad still pauses a track.
  - hold TRACK and press a pad to select that track without a sound from any mode. The screen and the pad mode stay
    as they are: a track device's XY PAD keeps its track, and a plug-in page moves only to another PLUGIN track. TRACK
    on its own still switches TRACK mode, when you let go of it or after the hold time with PAD MODE SELECT RESPONSE
    at OVER 1sec;
  - turning MUTE, SLICE or SCALE off takes you back to TRACK or PLAY, whichever you came from, instead of always to
    PLAY. Moving from one of them to another keeps that.
- **UTILITY › SYSTEM › DATE & TIME** has a CLOCK DISPLAY setting. It starts OFF. Choose a 12- or
  24-hour display and check CLOCK STATUS. On the SP-16, set the UTC offset and time manually or enable
  NETWORK TIME. SYNC NOW requests the time once, even when automatic sync is off.
- **IN** and **OUT** in the status row light when a MIDI message arrives or leaves on any port. MIDI clock, MTC and
  active sensing do not light them, so a running clock leaves them free to show notes, controls, Start and Stop.
- **CPU TEMP** (UTILITY › DISPLAY) shows the CPU temperature in the status row, where the platform has a sensor.
- **RAM USAGE** (UTILITY › DISPLAY, OFF by default) shows how much of the memory is in use in the status row, between
  DSP USAGE and CPU TEMP. It turns to the warning color at 90 %, when little is left. Where the readouts would push
  something over the page's name, RAM is left out first, then CPU, then DSP.
- **TRACK MENU**: the envelope thumbnail keeps each knob on its own scale, so it no longer jumps while you turn.
- **Live takes**: an edit, undo, swap or IMPORT SCENE that would replace the track of an unsaved take or one still
  recording is refused, with a message, and UNLOAD puts back the track's sample from before the take. OPEN, CREATE NEW
  and the exit to the boot menu are refused only while a take is armed, recording or finishing.
- **MIDI**: the clock follower (technopop47's, from freesp16 PR 13) keeps the clock's tempo through late, lost and
  catch-up ticks and pauses in the clock; a MIDI port that stops taking data no longer plays its queued notes all at
  once when it comes back, and its Stop and Note-Offs still go out.
- **LiveSP16 v2 core**: labestiaroot's audio and display fixes, touch-strip REPEAT targeting, MIDI queue
  handoff, and return to the boot menu, adapted for DriftOS.
  [LiveSP16](https://github.com/labestiaroot/livesp16) · [Core tracking](UPSTREAM.md)
- **EMBER16's boot launcher**: starts DriftOS, EMBER16 and the stock software from one stick, installs the ZIPs that you
  drop into `updates/`, and gives each program its own start screen. [The launcher](https://github.com/PimpMySP16/sp16-bootloader)
- **Shutdown through the launcher**: rear POWER saves the open project for the next start and lets the launcher
  unmount the stick before cutting power. It always switches off ([below](#run-on-the-sp-16)).
- **VHS launch transition**: DriftOS's own start animation. The launcher plays rolling VHS tracking and static, then
  fades into the sampler's first picture when that is ready. [Set up a stick](#run-on-the-sp-16).
- **For developers**: `tools/quick-tests.py` builds and runs only the tests a change touches, and CI also makes the
  unit build and its stick package.

## Themes

Switch themes in **UTILITY › DISPLAY › THEME**. The header keys, touch targets, wide Mixer, encoder scales
and tempo controls stay in the same places. The slideshow above shows Home in each theme.

- **SP-16 CLASSIC** is the default on a fresh start. It keeps the coloured track strips and horizontal pad meters.
- **DRIFTOS** pairs rounded aubergine keys and recessed readouts with lilac highlights over hdslave's flare backdrop.
- **DARK** uses flat charcoal keys with a fine edge on a black panel, blue highlights, and one small-caps size for
  key legends and card titles.
- **LIGHT** uses white keys with defined edges and high-contrast labels.
- **NOIR** pairs JetBrains Mono labels and numbers with Inter track names. An ivory status band sits above
  a black 4 × 4 grid. Large numbers mark loaded pads and a small cross marks each empty pad. The ten bars beside
  the number form a level meter. A loop arrow or stretch mode appears when active.
  Selection turns the pad ivory, and a line through a track number marks a mute. Mixer levels rise from silver to white, with red for high levels.
  Changing digits glide into place in the header, encoder strip and BPM and swing controls. The position counter
  uses a shorter movement to keep pace with playback.
- **CLOUD POP** uses rounded Nunito lettering on frosted glass pads over a city in the clouds. The glass bends
  the sky and bubbles at the edges. Pads over darker sky get more frost to keep names legible. Selection turns a pad lime green
  with a blue outline. An underline marks a muted track number. The selected track appears above the six encoder labels.
  A numbered bubble shows the beat above the position digits. Below them, a bead lights up for the playing bar
  and a blue underline marks the bar in view.

On Home in DRIFTOS, DARK, LIGHT and CLOUD POP, filled track numbers mark loaded pads and outlines mark empty pads.

DriftOS keeps saved theme selections and displays the former HDSLAVE theme as DRIFTOS.

In any theme, the numbers along the bottom of the Mixer are live mute buttons. A track mutes as soon as you touch its
number, and the selected track stays selected. Play one track in **SCALE** or **SLICE** on the pads while you mute the
others here. Tap a number with **SHIFT** to solo its track. With **TOUCH BUTTON RESPONSE** set to **ON RELEASE**, the
numbers wait for the lift. A small slip still counts, and a longer slide cancels. Soloed channels are highlighted; other
unmuted channels dim and their number chips are outlined.

Touch an unselected Mixer fader once to select its track. Once selected,
touch and drag its fader to change the volume. The fader moves by how far you drag, from where it was, so a tap
never changes the level. On MIXER the selected track's fader has an accent line and pointer. OUTPUT SETTING's faders
take touches the same way, and its selected strip keeps its usual outline. The VOLUME encoder is unchanged.

The DRIFTOS backdrop and app icon are licensed under AGPL-3.0-only. See [LICENSING.md](LICENSING.md).

## Run on the SP-16

DriftOS runs from a USB flash drive, called the stick here. Nothing is installed on the SP-16 itself. Take the stick
out, switch the unit on, and the stock software starts as before.

You need a computer (Windows, Mac or Linux) and a USB flash drive formatted as **FAT32**. DriftOS and its plug-ins take
about 75 MB, and the rest is for your samples and projects. A drive of 32 GB or less is the easiest choice, because some
versions of Windows don't offer FAT32 for bigger ones.

There is one download for everything, `driftos-<version>.zip`. What to do with it depends on what is on your stick:

![A new stick: unpack the ZIP and drag everything onto it. DriftOS 0.0.7 or earlier, EMBER16 or another start menu: the ZIP into updates and autoexec.bin to the top. The new launcher: the ZIP into updates.](.github/screenshots/launcher/setup-choose.png)

| Your stick | What to do with the ZIP |
| --- | --- |
| New or empty | [Unpack it and drag everything onto the stick](#set-up-a-new-stick) |
| Has DriftOS 0.0.7 or earlier, EMBER16 or another start menu | [Put it in `updates`, unopened, and replace `autoexec.bin`](#move-a-stick-to-the-new-launcher). Don't format the stick, your projects are on it |
| Already has the new launcher, from DriftOS 0.0.8 or DriftMix | [Put it in `updates`, unopened](#update-a-stick). Don't format the stick |

The **launcher** is the file `autoexec.bin`, which DriftMix's guide calls the bootloader. It shows the menu in which you
choose a program. **Which one do I have?** The new one says **Choose a program** at the top, and its menu has a row
**Settings**. If you are not sure, replace `autoexec.bin` too. That works on every stick.

### Set up a new stick

**1. Download the ZIP.** Open the [latest release](https://github.com/hdslave/DriftOS/releases/latest) and get
`driftos-<version>.zip`. In 0.0.7 its name ends in `-stick.zip`. The one that ends in `-docs.zip` has the manuals, for
reading on the computer. **Source code** and **source.tar.gz** are for developers and don't run on the SP-16.

**2. Format the stick as FAT32, with one partition.** Formatting **erases everything on the drive**. Copy off anything you
need first, and check that you selected the right drive. You can skip this step if the stick is already FAT32
[with one partition](#check-that-the-stick-has-one-partition) and has no `autoexec.bin` and no `Plugins` folder.

- **Windows:** In File Explorer open **This PC**, right-click the stick and choose **Format**. Set **File system** to
  **FAT32** (not exFAT or NTFS), leave **Quick Format** on and press **Start**.
- **Mac:** Open **Disk Utility** and choose **View › Show All Devices**. Select the stick's top line in the sidebar and
  click **Erase**. Set **Scheme** to **Master Boot Record**, not GUID Partition Map, and **Format** to **MS-DOS (FAT)**.
  Then click **Erase**.
- **Linux:** Right-click the stick in the file manager or open **Disks**, choose to format it and pick the type **FAT**
  (for use with all systems). In a terminal, `sudo mkfs.vfat -F 32 /dev/sdX1` does the same. Check the device name with
  `lsblk` first.

**3. Unpack the ZIP on the computer.**

- **Windows:** Right-click the ZIP, choose **Extract All…** and press **Extract**.
- **Mac:** Double-click the ZIP. Safari may already have unpacked it into a folder in Downloads.
- **Linux:** Right-click the ZIP and choose **Extract**.

**4. Drag everything inside the unpacked folder onto the stick.** Open the folder until you see `autoexec.bin`. Select
everything there (**Ctrl + A**, or **Command + A** on a Mac) and drag it onto the stick. Copy the contents, not the folder
around them. Open the stick and check that these four are at the top:

![autoexec.bin, package.txt, app and plugins go from the unpacked ZIP to the top of the stick.](.github/screenshots/launcher/setup-new.png)

Windows may show `autoexec.bin` as `autoexec`. Don't rename anything. A ZIP of 0.0.7 or earlier has other names and starts
without a word about them.

**5. Eject the stick.** Wait for the copy to finish. On Windows use **Eject** in the drive's right-click menu. On a Mac
click the eject symbol beside the stick in Finder. On Linux choose **Eject** or **Unmount**. Then pull it out and
[boot into DriftOS](#boot-into-driftos).

### Move a stick to the new launcher

For a stick with DriftOS 0.0.7 or earlier, EMBER16 or another start menu. Its menu doesn't know the folder `updates`, so
the new launcher has to go on the stick by hand. **This is needed once.** Your projects, samples and settings are on the
stick, so **don't format it**.

1. **Copy the whole stick to a folder on your computer.** This is your backup, and with it you can go back.
2. Download `driftos-<version>.zip` from the [latest release](https://github.com/hdslave/DriftOS/releases/latest).
3. Make a folder named `updates` at the top of the stick and copy the ZIP into it. **Do not unpack this one.** If Safari
   has unpacked it, copy the folder that it made into `updates`.
4. Unpack the ZIP on the computer too. Copy **one file** from there, `autoexec.bin`, to the top of the stick, and choose
   **Replace**. Windows may show it as `autoexec`. Copy nothing else from the unpacked folder.
5. Eject the stick and [boot into DriftOS](#boot-into-driftos). The launcher installs it and then shows the new version in
   the menu.

![The unopened ZIP goes in the folder updates, and autoexec.bin over the old one. Everything else on the stick stays.](.github/screenshots/launcher/setup-older.png)

**What changes on the stick.** DriftOS and EMBER16 used to come with a start menu each, and you copied an update over the
old files. Now one menu lists every program on the stick, and an update is a ZIP in `updates`.

![Before: loose files and the old data folder. Now: apps, data and updates. Plugins, Projects and Samples stay.](.github/screenshots/launcher/setup-changes.png)

- **Your work stays where it is,** in `Projects`, `Samples` and `Presets`, and DriftOS still opens it. What you make from now
  on goes to `PIONEER DJ SAMPLER`.
- **Your settings move along** from the old data folder to `data/driftos`, and your own plug-ins stay in `Plugins`.
- **EMBER16 stays** and appears in the new menu.
- **To go back,** use your backup. With the old `autoexec.bin` alone, the old menu may not find DriftOS in `apps`.

### Boot into DriftOS

1. Turn your speakers down. Switch the SP-16 on **without the stick** and wait for the stock home screen.
2. Insert the stick into the SP-16's USB-A port. The first start after an install or update takes a little longer, because
   the launcher checks every file and puts it in its place. Leave the stick in.
3. The launcher's menu opens. Turn the **SELECT** knob to **DriftOS** and press it, or touch its row. Without that it
   starts by itself after 8 seconds. With several programs on the stick, the menu waits for your first choice.

   | It installs DriftOS | Then the menu shows the new version |
   | --- | --- |
   | ![The launcher's screen "Installing DriftOS 0.0.8" with a bar](.github/screenshots/launcher/setup-installing.png) | ![The menu "Choose a program" with DriftOS 0.0.8, the Pioneer DJ software and Settings](.github/screenshots/launcher/setup-first-menu.png) |

4. The launcher's VHS static fades directly into **HOME** when DriftOS is ready.
5. Open **UTILITY › INFORMATION** and check that **Version No.** matches your download.

**From then on the stick can stay in when you switch the SP-16 on**, and the menu comes up by itself. The launcher prepares
the stick for that the first time its menu opens. A stick that you erase as a whole, as Disk Utility or Rufus do, needs one
start as above again.

The menu remembers the last program you started and starts it after 8 seconds. Turn or press any control to stop the
countdown. **Settings** in the menu changes what starts and when. **Keep the stick in for as long as DriftOS runs.**

### Shut down, or go back to the stock software

- **Switch off:** Save your project. Switch the rear **POWER** off, wait until the unit is off, and only then take the
  stick out.
- **Next time in the stock software:** Switch the unit on without the stick.
- **Straight to the stock software:** Hold **SHIFT + BACK** for 2 seconds to return to the menu. Then press **BACK**
  twice, or choose **Pioneer DJ software**.

### Update a stick

This is for a stick that has the new launcher. One with 0.0.7 or earlier, or with another start menu, is
[moved to it](#move-a-stick-to-the-new-launcher) first. Your projects, samples and settings are on the stick, so **don't
format it**.

1. **Copy the whole stick to a folder on your computer.** This is your backup, because any stick can fail.
2. Download the new ZIP and put it in the folder `updates` on the stick. **Do not unpack it.** If Safari has unpacked it,
   put the folder that it made in `updates`.
3. Eject the stick, boot into DriftOS and check **Version No.**

The launcher checks the whole ZIP first and unpacks the new version beside the old one. Only then does it change over, and
it deletes the ZIP at the end. If the ZIP is damaged or the stick is pulled out halfway, the old version still starts, or
the next start finishes the job. What an update replaced is kept in `data/bootmenu/replaced/` until the next one.

An update never touches your projects, samples, settings and presets, and it leaves the plug-ins that you added as they
are. The [plug-ins that come with DriftOS](#install-clap-plug-ins) get their new versions. One that you deleted stays
deleted. The first start with this launcher also takes the old manuals of 0.0.7 and earlier off the stick: only the files
that came with a DriftOS release, never one of yours.

> **Don't unpack a ZIP onto a stick in use.** On a Mac, Finder's **Replace** deletes the old folder with everything in it.
> With `plugins` from the ZIP it would delete your whole `Plugins` folder, and with a ZIP of 0.0.7 or earlier your settings
> too. Dropping the ZIP into `updates` replaces nothing, on any computer.

### Programs, plug-ins and samples

Everything new goes the same way: put it in `updates` and start the SP-16.

- **EMBER16 and other programs:** put the unopened ZIP in `updates/`. The program gets its own folder in `apps/`.
  The launcher keeps your menu and settings. It skips EMBER16's optional MIDI guides to leave your library alone.
  Keep a copy of the ZIP on your computer if you want those guides.
- **A plug-in:** its ZIP, unopened. You can also copy a `.clap` file into `Plugins` yourself.
- **Your samples:** a folder or a ZIP of sounds. The launcher asks on the screen, then adds them to the SP-16's samples. It
  never replaces a sound.

What can't be installed stays in `updates`, and the menu says why.

| The menu, with both on one stick | The start of a program that brings no animation of its own |
| --- | --- |
| ![The launcher's menu with DriftOS, EMBER16 and the Pioneer DJ software](.github/screenshots/launcher/menu.png) | ![EMBER16's icon and name over a loading bar](.github/screenshots/launcher/default-ember16.gif) |

| After a plug-in's ZIP in `updates` | With a folder of sounds in `updates` |
| --- | --- |
| ![The menu with the line "Kerf 0.7.0 is installed"](.github/screenshots/launcher/installed.png) | ![The question whether to add "Dusty Drums" to the samples](.github/screenshots/launcher/samples.png) |

*Pictures of the launcher running on a PC.*

### Check that the stick has one partition

A stick can have two partitions although your computer shows only one drive. The SP-16 can then open the wrong one, and
DriftOS starts at some times and not at others. A Mac makes such a stick with **GUID Partition Map**: it adds a small,
hidden partition. **Format** in Windows leaves that one where it is.

| | One partition looks like this | If there are more |
| --- | --- | --- |
| **Windows** | Right-click the Start button and open **Disk Management**. The stick's row has one block. | Use a program that formats the whole stick, such as the free [Rufus](https://rufus.ie): **Non bootable**, **MBR** and **FAT32**. |
| **Mac** | In **Disk Utility** choose **View › Show All Devices** and select the stick's top line. **Partition Map** says **Master Boot Record**. | Format it as in step 2 of [Set up a new stick](#set-up-a-new-stick). |
| **Linux** | `lsblk` shows one line under the stick. | In **Disks** choose **Format Disk** with **MBR / DOS**, then add one partition of the type **FAT**. |

This erases the whole stick too. Copy everything off it first, and back onto it afterwards.

### If DriftOS doesn't start

| What you see | What to check |
| --- | --- |
| The stock software stays on the screen | `autoexec.bin` must be at the top level of the stick with exactly that name, and the stick must be FAT32. Windows shows the format under **Properties**, a Mac under **Get Info**. Take the stick out, wait for the stock home screen and insert it again. |
| The stock software comes up with the stick in at power-on | Pull the stick, wait three seconds and insert it again. Once the menu has opened, the stick can stay in from the next start on. |
| The menu says that at some starts no menu comes up | The launcher could not prepare this stick for power-on, for example because it has two partitions or none. DriftOS works all the same. [Format the stick](#check-that-the-stick-has-one-partition) to fix it, or always insert it at the stock home screen. |
| It starts at some times, and at others the stock software stays | [Check that the stick has one partition](#check-that-the-stick-has-one-partition). |
| The menu opens without a DriftOS row | The bottom line says why. Put the ZIP in `updates` and start again. |
| The ZIP is still in `updates` | The menu says why. Download it again, or make room on the stick. If the menu says nothing about it, the stick still has an older `autoexec.bin`: copy the one from the ZIP. |
| **Version No.** shows the old version | The same: look at the line in the menu. |
| DriftOS returns to the menu | The bottom line says why. |
| The stick became read-only | Copy your files off it, then check or reformat it on the computer. |

The launcher writes a log, `data/bootmenu/log.txt`. If there is no such file after a try, the SP-16 never ran
`autoexec.bin`: check the format and the file, or try another stick. If there is one, attach it to an
[issue](https://github.com/hdslave/DriftOS/issues).

**To go back to an earlier version,** put its ZIP in `updates`. This works from 0.0.8 on. For 0.0.7, use your backup of the
stick.

### Development builds

Sign in to GitHub, open a successful `main` run of
[the CI workflow](https://github.com/hdslave/DriftOS/actions/workflows/ci.yml?query=branch%3Amain) and download
**stick-package**. Unpack it once to find the DriftOS ZIP inside. Development builds keep the number of the last release.

- `driftos-<version>.zip` is complete: follow the steps above with it.
- `driftos-<version>-without-launcher.zip` has no `autoexec.bin`, because that file is made by hand and was missing or
  older than the launcher's source. It [updates a stick](#update-a-stick) that already starts with this launcher, from its
  `updates` folder. It can't set up a new stick or one from 0.0.7 or earlier. Start with a release there.

### What is on the stick

```text
USB stick/
├── autoexec.bin               the launcher
├── apps/                      every program, one folder each
│   ├── driftos/               DriftOS
│   └── sp16app/               EMBER16, if you add it
├── data/                      settings. Updates never touch them
│   ├── driftos/               DriftOS's settings, recovery copies, chord sets and MIDI guides
│   ├── sp16app/               EMBER16's
│   └── presets/               your plug-in and effect presets
├── Plugins/                   all plug-ins, yours and those that came with DriftOS
├── updates/                   drop new files here
└── PIONEER DJ SAMPLER/        what you make: projects, samples, scenes, renders and MIDI files
```

You only ever need `updates/`. A folder that isn't needed yet isn't there. `kernel/` is for programs that bring
[Linux 6.12](https://github.com/PimpMySP16/sp16-bootloader#linux-612), as EMBER16 can. DriftOS runs on the SP-16's own Linux and doesn't need it. Two files
can be added at the top: `bootmenu.conf` with settings for the [launcher](https://github.com/PimpMySP16/sp16-bootloader#what-starts) and `driftos.conf` with
launch settings for DriftOS.

**`PIONEER DJ SAMPLER` is the stock software's folder.** DriftOS and EMBER16 save there too, so all three find the same
projects folder and samples. Leave it to the SP-16. No download contains it and no step here needs it. If you copy a folder
with this name onto the stick and choose **Replace** on a Mac, everything in it is gone, and no program can prevent that.

**On a stick from an earlier version** your work stays where it is. DriftOS still opens the projects in `Projects/`, the
samples in `Samples/` and the presets in `Presets/` at the top of the stick. New ones go to the folders above. Your
settings move from the old data folder to `data/driftos/` at the first start. EMBER16's stay in `sp16app-data/`, because
that is where its own launcher looks for them. If another start menu starts DriftOS, nothing is moved: DriftOS copies its
settings and your own chord sets and MIDI guides to `data/driftos/` once, and opens the projects, scenes and samples in
the old data folder where they are.

The [SP-16 stick layout](https://github.com/PimpMySP16/sp16plugins/blob/main/STICK.md) says where every kind of file goes and
which program opens what. [The release ZIP](docs/release-zip.md) says how to make a ZIP for `updates/`.

### Save on the stick or inside the SP-16

What you make goes to the USB stick. That is so too when a start menu installed DriftOS on the SP-16's internal storage.
**UTILITY › SYSTEM › SAVE TO** changes it to **INTERNAL**: new projects, recordings, samples, slices, renders, scenes and
presets then go to `sp16boot/` on the internal storage, in the same folders as on a stick. **STOCK SP-16** packages
go in the stock folder beside `sp16boot/`. Export an older misplaced package again to put it there.
When a computer has the internal disk, SAVE TO stays visible. Choose USB STICK until INTERNAL is writable again.

- Projects, samples and presets from both places are always listed. A project stays where it is, and SAVE writes it there.
- SAVE copies samples from either place into the project. With COPY SAMPLES INTO PROJECT OFF, those on the stick are
  missing until you put it in again.
- The first SAVE and SAVE AS have a button for each place, **SAVE TO USB** and **SAVE TO INTERNAL**. SAVE TO chooses the one
  that pressing the selector uses. With SAVE TO on **USB STICK** and no stick in, they say so and offer INTERNAL.
  Recording, slices, renders and presets ask for the stick. If you pull it while you record, or it cannot be written, the
  take is kept on INTERNAL.
- If you pull the stick that the open project is on, SAVE AS on INTERNAL keeps a copy. Samples in the project's own folder
  on that stick are not in the copy, and DriftOS says so.
- DriftOS's settings and recovery copies stay where DriftOS was started from. POWER never asks for the stick.

### More about the launcher and shutdown

The launcher is EMBER16's, extended with DriftOS's loading screens and safe power-off. Each program chooses its start
animation. A program that says nothing gets its icon with a loading bar. DriftOS chose the VHS tape. To make it the plain
one, delete the line `animation=vhs` in `apps/driftos/app.ini` on the computer. The next update brings the VHS tape back.

The menu can have your own pictures, colors and words, from a folder on the stick, `data/bootmenu/theme/`
([how to make one](https://github.com/PimpMySP16/sp16-bootloader#how-the-menu-looks)). No update touches it.

A program's folder name is its ID, so programs can sit side by side with their own projects and settings. The launcher reads
`driftos.conf` as `key=value` lines and passes those settings as `DRIFTOS_<KEY>` environment variables. The
[launcher's guide](https://github.com/PimpMySP16/sp16-bootloader) has its settings, how to add a program, and how the image is built.

Use rear **POWER** to shut down. DriftOS first writes unsaved changes to its recovery copy and notes the open project,
so with RESUME on (the default) the next start reopens it as you left it. SAVE still updates the project file.
SAVE AS PACKAGE and EXPORT SCENE write the recovery copy too, before they finish. You can then take the stick to a
computer, and the project is open again at the next start, even if you have never saved it.
Leave the stick connected while DriftOS writes and the launcher unmounts it.
The [launcher](https://github.com/PimpMySP16/sp16-bootloader#power-off)
keeps the panel link running and checks POWER again before requesting standby. POWER always switches the unit off, without
a message: a write that fails is logged, and a stick that cannot be unmounted is written out first. Only switching POWER
back on keeps the unit on. The boot stick counts as a connected USB device, so **AUTO STANDBY** is inhibited while the
stick is inserted.

To return to the menu, hold **SHIFT + BACK** together for **2 seconds**. You can also choose
**UTILITY › SYSTEM › EXIT TO BOOTMENU** or hold **SHIFT + USB STOP** for 1.5 seconds.
If the project has unsaved changes, choose **OK** to return with a recovery copy or **CANCEL** to stay.
Use **SAVE** first to update the project file. A take that is armed or recording has to stop before you can leave.

The **USB CONNECT** light stays on while a stick is mounted. It blinks during sample and preview reads, project
saves and the **USB STOP** hold. A blinking light can also mean DriftOS cannot verify the USB mounts.
The separate red **WAKE UP** light on the **USB STOP** key stays off while DriftOS runs.

Hold **USB STOP** for 2 seconds to eject other removable media. If a save or read is busy, wait for it to finish
and try again. Wait for on-screen confirmation before removing media. **Keep the boot stick inserted until the
SP-16 has powered off**, even after returning to the menu.

### Upgrade an hdslaveOS-SP16 stick

1. Back up the stick, then follow [Move a stick to the new launcher](#move-a-stick-to-the-new-launcher). Copying
   `autoexec.bin` replaces the old boot menu with the launcher.
2. Start **DriftOS**. The launcher moves `hdslaveos-sp16-data/hdslaveos-sp16/` to `data/hdslaveos-sp16/` and uses
   it as long as the stick has no DriftOS library. It uses `hdslaveos-sp16.conf` when `driftos.conf` is absent. If you already have
   a DriftOS library on the stick, that library opens.
3. Verify your projects and settings. Move the old `hdslaveos-sp16` executable off the stick when you no longer
   need its separate menu entry. Shared plug-ins stay in `Plugins/`, and presets in `Presets/Plugins/` still load.

**Upgraded with the 0.0.7 ZIP and your old projects seem to be missing?** They are still on the stick, in
`hdslaveos-sp16-data/`. A file in that ZIP made the old boot menu open a new, empty library. With the unit off, open
each folder in `hdslaveos-sp16-data/hdslaveos-sp16/` and copy what is *inside* it into the folder of the same name in
`data/driftos/`. Don't drag the folders themselves, because a Mac would replace the ones that are there. Later
ZIPs don't have this problem.

Native **SAVE TO USB** copies go to
`PIONEER DJ SAMPLER/Projects/` on the destination drive. **OPEN** also lists earlier exports in `driftos-projects/` and `hdslaveos-sp16-projects/`.

If you still use a pre-rename build, follow the upgrade steps above with a
[current sampler release](https://github.com/hdslave/DriftOS/releases).

### Move projects from hdslaveOS-16

With the instrument off, back up the stick. Copy v2 projects and samples from `freesp16-data/freesp16/` into
the same folders of `data/driftos/`. If a folder is already there, copy what is *inside* the old one, not the
folder: a Mac would replace it. Copy any boot-menu settings you want to reuse from `freesp16.conf` into
`driftos.conf`. Export v1 projects as SP-16 `.prj` files from the old app and import them here. If a project
uses externally linked samples, keep those files in place or relink them after copying.

Plug-ins and their presets can stay in `Plugins/` and `Presets/Plugins/` at the stick root. For an older stick layout,
copy what is inside `freesp16-data/freesp16/Plugins/` into `Plugins/`, and what is inside
`freesp16-data/freesp16/Presets/Plugins/` into `data/presets/Plugins/`.

### SP-16 audio optimization defaults

MAIN and LINE IN default to 64 frames × 2 periods at 44.1 kHz. FILTER RETURN requests at least four capture
periods and is read every period. PHONES and FILTER SEND also request at least four periods. Playback on
those two routes starts with two silent periods and one rendered period queued. At 64 × 3 MAIN gains 1.45 ms of buffer capacity at the
same callback interval. The optional 128 × 3 profile gives MAIN about 8.7 ms of capacity. MAIN starts after the first rendered period is
queued. If the stream underruns or stalls, the app reopens the codecs and retries the rendered period
after priming the new streams.

Internal audio defaults to adaptive Core 3 track scheduling and undithered SIMD playback packing. The
adaptive split activates only when the audio and helper threads get their separate cores and real-time
priorities. The helper uses the alternating split if either thread cannot qualify. Hosted plug-ins, the
analog filter track, SEND, and MASTER run on the audio thread. SP-16 Release builds enable link-time
optimization (LTO).

For a comparison, change one option at a time and repeat the same project and workload.

| Setting | What to compare |
| --- | --- |
| `audio_period=64` and `audio_periods=3` | Check MAIN queue margin at the same callback interval. LINE IN also requests three periods. FILTER RETURN still requests four. |
| `audio_filter_return_headroom=0` | Compare FILTER RETURN capture at the configured period count. Headroom is ON by default and requests at least four periods. |
| `audio_period=128` and `audio_periods=3` | Try a 128-frame period and three periods on MAIN and LINE IN. FILTER RETURN, PHONES and FILTER SEND still request at least four periods with headroom enabled. |
| `audio_aux_headroom=0` | Use the configured period count on PHONES and FILTER SEND (64 × 2 with the defaults) for comparison. |
| `audio_filter_loop_rest=1` | Stop serving FILTER SEND and FILTER RETURN while the analog filter is off. Both streams keep running on silence. OFF by default: compare the period timing and listen for clicks when ACTIVE turns on. |
| `dsp_adaptive=0` | Restore the alternating track split to check for dropouts or scheduling problems. `dsp_threads=0` also allows a one-core comparison. |
| `dither=1` | Restore dithered playback packing to check changes in playback noise or output conversion. |
| `-DAPP_LTO=OFF` | Rebuild without LTO to isolate a SP-16 Release build or runtime issue. Pass the option to `cmake --preset unit-armel` in the cross-toolchain container before building. |

On the unit, open **UTILITY → AUDIO → SP-16 AUDIO (AFTER RELAUNCH)**. FILTER RETURN HEADROOM, PHONES / SEND
HEADROOM, DSP HELPER and ADAPTIVE DSP SPLIT default to ON. PLAYBACK DITHER and AUDIO DIAGNOSTICS default to OFF.
Press the selector on a row, turn it to ON or OFF, and press to save. Relaunch DriftOS to apply the selection.
A row marked **CONFIG** shows an explicit launch setting. Remove that key from the stick configuration, command
line or environment and relaunch to edit the row in UTILITY. BUFFER SIZE offers 64 x 2 (the default), 64 x 3, 128 x 2 and
128 x 3 frames x periods. `audio_period` or `audio_periods` in `driftos.conf` replaces it and takes other sizes. If the stick
still uses `hdslaveos-sp16.conf`, copy it to `driftos.conf` before changing its settings.
When reusing a CMake build directory with LTO disabled in its cache, pass `-DAPP_LTO=ON` to enable it.

**UTILITY → SYSTEM → DEBUG** holds experimental features. Each one is OFF until you choose it and works at once.

- EFFECTS REST BELOW: insert and SEND effects stop working once their input and their tail stay below the chosen level,
  so the hiss of an input does not keep them awake. OFF rests them in digital silence only. MASTER effects never rest.
  A resting insert passes its quiet input on without the effect, and a resting SEND effect leaves it out. A sound that
  fades in through an effect with a lot of gain can step in level where the effect starts, and gain after an effect
  raises the end of its tail. Choose the lowest level that works.

The log has one `start:` line with the milliseconds each step of the start took.

Set `audio_diagnostics=1` for both runs in a comparison. On exit the log reports period timing,
MAIN queue depth before writes, MAIN errors and recovery counts, and the number of tracks rendered
by the helper. It also reports the codec thread's page faults, the engine's message drain and the
most messages applied in one block once the start-up project is applied, and when, and each hosted
plug-in's process time. The `gui` lines cover the screen: frames drawn, late frames and the
display refreshes they missed, the frame interval, build, raster, present and total times, and the
texture and vertex bytes each frame handed the GPU.
PHONES and FILTER SEND each report the negotiated ring, frames queued at the last
successful start, fallback starts, incomplete writes and underruns. A fallback uses the original
full-ring start when the requested headroom is unavailable. LINE IN and FILTER RETURN each report
gaps, overruns and skipped frames. Use the same project and codec buffer when
comparing DSP modes. Run `python3 tests/bench/bench_sp16_codec.py BASELINE.log CANDIDATE.log`
to compare the MAIN period budget, worst render-to-write times, queue depth and recovery counts.
Use logs from the physical SP-16 for timing. The [comparison guide](docs/core3-ab.md), profiles and log reader ship in
`apps/driftos/docs/audio-check/`. Use `--all-runs` for an appended log.

A persistent I/O failure on a previously opened PHONES, LINE IN, FILTER SEND or FILTER RETURN
stream schedules that route for reopen. Other routes keep playing. The device worker spaces
repeated attempts up to five seconds apart. If the analog filter loses send or return I/O for
two engine blocks, the insert fades to its driven dry signal over 128 samples and keeps sending
audio to the board. A continuous run of good I/O fills the loop before the return fades back in.
Quiet audio on a working return stays filtered.

On the SP-16 and DJS-1000, an insert or send effect sleeps when its input has stayed below −140 dBFS and its output
below −120 dBFS for half a second. It then stops processing until sound returns. A delay, reverb or plug-in first
waits out its repeats or tail: up to 4 s for SEND DELAY, the reported tail for a plug-in, and 4 s for a plug-in
that reports none. A plug-in with an endless tail never sleeps. A bypassed insert sleeps too, once the output its
bypass hides is quiet, so un-bypassing it sounds the same. PLAY leaves sleeping effects asleep. CHORUS, FLANGER,
PHASER, TREMOLO, AUTO PAN and RING MOD wake at the point in their cycle they would have reached had they kept
running. MASTER effects never sleep, and the Linux desktop build has no FX sleep.

Each track silences individual non-finite channel samples from its source or inserts before they
reach the mix or the analog filter send. The exit log identifies affected tracks and sample counts.
Active SEND and MASTER effects also report and silence invalid samples before their output joins the next bus.
Changing SEND RETURN between AFTER MASTER FX and INTO MASTER FX fades the return over 10 ms.

For an arranger performance with AS-1 tracks, `as1_scene_program=changed` is the default.
Scenes that select the same bank and program on the same output port and channel keep the synth playing.
A different bank or program is scheduled at the scene boundary. To keep the current external patch
even across scenes that request different sounds, set `as1_scene_program=hold` in the stick config.
Opening a project and the first transport start still recall its programs. Use `always` for a recall
on every scene change. In PATTERN mode, the same AS-1 policy applies to pattern switches.
A THRU track that changes inputs crossfades the two routes over 2 ms.

With `audio_diagnostics=1`, the exit log keeps the first and three most recent fault windows on
each route. Each window covers up to 16 periods ending at the fault. Faults fewer than 16 periods
after the last saved fault on that route are counted as suppressed. The log counts overwritten
windows and reports stage times, total elapsed time (`wall_us`), codec-thread CPU time (`cpu_us`,
−1 when unavailable), MAIN queue depth in frames (−1 when unavailable), a fault mask
(MAIN 1, PHONES 2, FILTER SEND 4, LINE IN 8, FILTER RETURN 16), and the codec thread's minor and
major page faults in that period (`page_minor`, `page_major`, −1 when unavailable). Elapsed time
includes device waits. CPU time covers the codec thread alone.

For a short digital recording, set `audio_pcm_trace=<existing USB directory>`. The recorder keeps
a rolling window in RAM, freezes it eight periods after the first fault, and exports it at normal
audio stop to a new `codec-trace-*` directory. A fault-free run exports the last window.
Each used route gets a stereo WAV of the samples ALSA accepted. MAIN stores 32-bit integer PCM
from the configured TDM slots. An even slot and the following slot form one DAC word. An explicitly
mapped odd slot is a single 16-bit channel, left-aligned. `periods.tsv` maps each accepted
fragment to its period and WAV offset and marks silence primes and MAIN retries. Sample offsets
are local to each route. A missing write contributes no samples. The manifest distinguishes evicted pre-trigger history and recorder overflow from codec
faults. Leaving the setting unset disables PCM capture.

On the native SP-16 display, the UI checks for updates at 12 Hz after a quiet half-second.
The panel, touch screen and touch strip wake it immediately. Held controls, playback, animated panel lamps and
visible text scrolling keep the normal cadence. Set `ui_idle=0` to keep the UI at its normal cadence during an idle
comparison.

### Live Web Display over Ethernet

1. Connect the sampler and computer to the same trusted IPv4 network. On the sampler,
   open **UTILITY › DISPLAY**, select **WEB DISPLAY** and press the selector to turn it on.
2. Open the **BROWSER ADDRESS** shown below it, including `http://` and port `8080`.
   The page connects to the sampler straight away. DriftOS 0.0.7 and earlier ask
   for the 8-digit code shown on the sampler first. The page comes from DriftOS and
   needs no internet connection or desktop software.
3. Use the live screen in the browser window or choose **Full screen**.

**Source code for this build** is available below the display.
It opens the matching release source archive or the exact commit for a development build.

![Dragging the XY FX pad in the browser with the SP-16 Classic theme](.github/screenshots/classic-web-display.png)

| Mouse action over the screen | Sampler action |
| --- | --- |
| Left-click | Tap |
| Hold the left button and move | Touch and drag |
| Wheel up / down | Turn the selector forward / backward |
| Right-click | Press and release the selector |

When a text field opens, type or paste directly from your computer. For example,
choose **BROWSE › BROWSE BY › SEARCH**, type a sample name and press **Enter** to search.
**Escape** cancels. You can still click the on-screen keyboard.

One browser tab controls the screen at a time. The physical touch panel takes priority.
**Disconnect** closes the viewer. To stop serving the page, turn **WEB DISPLAY** off
on the sampler. It starts off each launch. A second tab says that another one is
connected and waits for it. Older DriftNet builds open the page too.
The display and input travel over plain HTTP.
Use a trusted LAN and keep the port off the internet. Anyone on that network can open
the address while WEB DISPLAY is on. Open the page by the address shown, or
through a port forward as `localhost`. DriftOS refuses any other host name, so another website
cannot read or control the screen through your browser.

The browser shows the same 800 × 480 screen, including the screen saver. The first
action on a sleeping display wakes it. While a browser shows the screen, the sampler's
screen and the browser both draw up to 30 frames per second. Switching to another
tab pauses updates. After a short delay the sampler returns to its normal refresh
rate and another viewer can connect. Returning to the tab refreshes the screen
if the display is still available.

When audio processing reaches 80% of its time budget, the audio device reports
an underrun, or DriftNet drops audio blocks, the browser temporarily receives
about 10 updates per second. If audio drops again within a second, the browser
slows to about two updates per second. Normal capture resumes after one second
without another warning. Local controls continue to respond at their usual rate.

You can use Web Display while DriftNet receives all 16 tracks. Use wired
Ethernet at 100 Mb/s or faster on both ends. DriftOS sends only the parts of the
screen that changed since the browser's last frame, and sends large updates in small,
paced writes to leave room for audio. A slow viewer can skip screen
updates without making the audio engine wait. Local audio routing stays unchanged.

If the display says **WAITING FOR ETHERNET**,
check the cable and IPv4 configuration. DriftOS uses the address of `eth0` or an existing
temporary DriftNet lease. Reopen the shown address if it changes. On Linux desktop,
the page is local to the computer unless you select an interface with `network_interface`.

### DriftNet network audio to a Mac

Connect the SP-16 and Mac by one Ethernet cable or on the same wired network.
Leave **UTILITY › AUDIO › NETWORK AUDIO › CONNECTION** on **AUTO**
(**SEND 16 TRACKS** in DriftOS 0.0.7).
In DriftNet on the Mac, leave **DriftNet** selected under **SP-16 Input**
(choose **VBAN / Emberline** to use VBAN). DriftNet selects the only
compatible SP-16 and starts the stream automatically. The sampler shows
**PROTOCOL › FROM MAC** and follows the Mac's channel layout for that
connection. To switch, stop routing on the Mac and choose the protocol;
DriftNet connects the sampler again.

**VBAN / EMBERLINE** sends 40 channels as six named streams on UDP 6980.
It follows the [Emberline TRACKS layout](https://github.com/spember16/ember16/blob/efce729ab3488308ddd0e9a2957e758a3898fb2a/juce/app/Vban.h)
at 44.1 kHz, 24-bit PCM, 48 frames per packet. **SP16-T01-04**,
**SP16-T05-08**, **SP16-T09-12** and **SP16-T13-16** each carry four
stereo tracks. **SP16-MASTER** carries the master. **SP16-BUSES** carries
the FX return, headphones and dry input in that order. **NETWORK MASTER**
still selects the side of the analog filter. This layout always sends all
six streams, so the individual stereo options are hidden.

For another VBAN receiver, set **CONNECTION** to **OFF**, set **PROTOCOL** to **VBAN /
EMBERLINE**, enter its IPv4 address in **MAC IP 1–4** and set **CONNECTION** to **MAC IP**.
**MULTICAST** uses 239.16.0.16. Selecting a VBAN Auto connection requires a
VBAN-capable DriftNet app. VBAN has no repair packets. The following
setup and repair options describe the default DriftNet protocol.

The [DriftNet protocol](https://github.com/hdslave/DriftNet-protocol) sends 16 post-fader tracks
in mono or stereo. The full stereo layout adds four pairs for master, send return, headphones and dry input.
Use a trusted network. Any local Mac can request a connection and audio is unencrypted.
**Global mute leaves the dry input live.** Select **OFF** to stop streaming.

![The DriftNet app on a Mac, previewing an SP-16 over Ethernet, with level meters for all 16 network tracks.](.github/screenshots/driftnet-mac.webp)

1. Install [DriftNet for Mac 0.6.4 or newer](https://github.com/hdslave/DriftNet/releases/latest)
   to use either protocol. It includes the **DriftNet SP-16** CoreAudio device.
2. Connect the SP-16 and Mac with one Ethernet cable, or to the same wired
   IPv4 network. Open DriftNet and allow local network access. Under **Auto**,
   DriftNet finds the SP-16 and starts the stream itself; no addresses or
   router setup are needed. If several SP-16s appear, choose yours. On a
   direct cable with no router, leave the Mac's Ethernet port on **Using
   DHCP**: macOS assigns a 169.254.x.x address and DriftNet newer than 0.6.5
   answers the SP-16's DHCP request with a temporary address.
3. Choose **DriftNet SP-16** as the DAW input at 48 kHz. Add a stereo DAW track
   for each pair: SP-16 track 1 on channels 1–2, track 2 on 3–4, up to track 16
   on 31–32. Keep the DAW output on the monitoring interface.

Older receivers still get the original 16 tracks.

In **AUTO**, a compatible DriftNet app requests the extra channels when
needed. For native **MAC IP** or **MULTICAST**, use **STEREO BUSES** and
**STEREO TRACKS** to choose which additional streams to send. These two
settings are independent. Stereo tracks need DriftNet 0.5.0 or newer.

With **STEREO TRACKS** off, each track is the average of its left and
right channels. DriftNet 0.4.0 plays it on both sides of the track's pair, with
the buses on 33–38. DriftNet 0.3.8 uses this layout:

| DAW channels (DriftNet 0.3.8) | Signal |
| --- | --- |
| 1–16 | Individual post-fader mono tracks |
| 17–18 | Stereo master |
| 19–20 | Stereo send FX return after processing and return level |
| 21–22 | Stereo headphone feed, including cue and preview |

With **STEREO TRACKS** on, each track keeps its own left and right
channels after its insert, pan, fader and mute, as the SP-16 mixes them:

| DAW channels | Signal |
| --- | --- |
| 1–32 | Tracks 1–16 in stereo pairs: track 1 L/R on 1–2, track 16 L/R on 31–32 |
| 33–34 | Stereo master |
| 35–36 | Stereo send FX return after processing and return level |
| 37–38 | Stereo headphone feed, including cue and preview |
| 39–40 | The SP-16's INPUT 1–2 (L/R), dry |

The dry INPUT pair arrives only with the buses. It is the LINE IN
exactly as the unit receives it, before the sampler's input limiter and
monitor level, and global mute does not silence it. Like every engine
input it is one 64-frame engine block late.

**NETWORK MASTER** defaults to **POST DSI**. With the analog filter on
the master, the network master carries its return. Select **PRE DSI** for the mix
entering the filter. This setting changes only the network master and
leaves XY routing, the physical outputs and the filter assignment alone.
When the master insert is bypassed, or in 8CH, where the filter sits on OUT 1–2, the two taps carry the same mix.
The headphone feed is tapped before the hardware output trim.

**UTILITY › AUDIO › NETWORK AUDIO › CONNECTION** defaults to **AUTO**. While available,
the SP-16 sends a short discovery broadcast once a second to UDP 52167.
The sender starts only after the selected Mac returns the unicast challenge.
Stopping the app releases the stream. Four seconds without renewals also
release it. Select **OFF** to disable both discovery and audio. The menu
saves changes in the machine preferences. **DESTINATION** shows the route
status. Only the Mac can confirm reception. See the [recording guide](https://github.com/hdslave/DriftNet/blob/main/mac/README.md) for channel mapping and latency checks.

Auto uses the system address on `eth0`. With no usable address after five
seconds, a unit with BusyBox `udhcpc` can request a temporary DHCP address
on `eth0:driftnet`. This leaves the link-local address, default route and DNS
alone. Exiting Auto removes that lease address. On a direct cable with no
router, DriftNet for Mac newer than 0.6.5 answers this request automatically
while the Mac port has a link-local address (0.6.1 to 0.6.5 do not answer it). Without a DHCP client or
server the two devices need addresses on the same subnet.

If your network blocks broadcast discovery, choose **OFF** and enter the
Mac's Ethernet address in **MAC IP 1–4**. Select **MAC IP** for a
single receiver or **MULTICAST** on both ends for 239.16.0.16. A choice takes
effect when you press the selector. **OFF** stops immediately. Changing **MAC IP 1–4**
while **MAC IP** is on also turns it **OFF**, so audio never goes to a half-entered
address. Choose **MAC IP** again to start. An explicit
`driftnet=auto`, `driftnet=off` or `driftnet=<receiver IPv4>` in `driftos.conf` or
the launch options locks the menu, and **CONNECTION** shows **CONFIG**. Remove it to return control to UTILITY.
Set `driftnet_interface=<name>` to select a preconfigured interface. Launch
keys and menu settings saved by earlier builds carry over.

In mono, tracks 1–8 use UDP 5004 and tracks 9–16 use UDP 5006. The six
optional bus channels share UDP 5008. All flows use RTP payload type 96
and L24 at 48 kHz with 48 frames per packet. The mono track tap averages
left and right, follows global mute, and excludes send returns and master
processing. In stereo every flow uses payload type 97 or 98 and carries eight
channels, with each track's left and right side by side: tracks 1–4 on
UDP 5004, 5–8 on 5006, 9–12 on 5010 and 13–16 on 5012. The optional
UDP 5008 flow then carries the six bus channels and INPUT L/R.

DriftNet 0.5.0 asks for the stereo layout at the SP-16's own 44.1 kHz,
payload type 98. The sender then passes the engine's samples on unchanged as
soon as each block is ready, and the Mac does the conversion to 48 kHz. This
takes about 1.6% of one core instead of 10%, by an instruction count that
leaves out the kernel's part, and about
1.8 ms less delay than converting here. All channels take about 45 Mbit/s on the
wire, within the LINK port's 100 Mbit/s. DriftNet 0.4.0, and any session with an
external clock offset, get payload type 97 at 48 kHz (49 Mbit/s).
DriftNet 0.5.1 also asks for a repair packet with each group of five, on UDP
5014 (54 Mbit/s in all). It holds their XOR, so the Mac rebuilds any one lost
packet of a group bit for bit.
The layout is fixed for a session: when the Mac first asks for stereo
during a mono session, the sender starts a new session.
For payload types 96 and 97 the 44.1 to 48 kHz converter uses a 32-tap filter. It is flat to 18 kHz
(about −0.02 dB) and keeps images and distortion below −90 dB up to 16 kHz.
The engine queues audio without waiting for the network. On the unit the sender
requests FIFO priority 60 on core 2, off the DSP helper's core 3 and away
from the display and codec callback. The Ethernet interrupt runs on core 2
too, so each packet is finished on the core that sent it. Direct unicast sends both halves of
each millisecond together so the Mac can play all 16 tracks without waiting
for a second scheduled wake. At 48 kHz, multicast and external clock modes
keep the half-millisecond spacing for UDP 5006. The bus packet and the stereo
UDP 5010 and 5012 packets go out with the first group, before UDP 5004.
All packets for that millisecond share one timestamp and sequence number.
On Linux each group leaves in one `sendmmsg` call. The packets carry
DSCP EF and the socket uses the kernel's highest unprivileged priority,
so they queue ahead of other traffic on the unit. Check the exit
log for the actual scheduling grant, deadline error, socket errors, dropped
blocks, resets, startup trimming and pacing changes.

At 44.1 kHz the engine itself paces the packets, and the sender encodes them
from the engine's blocks without a copy. Tracks that do not sound cost
nothing but their place in the packet. Lost audio starts a new session. The rest of this section is about 48 kHz sessions.

In direct mode the sender paces packets with the raw monotonic clock so
system time adjustments do not change the send rate. It falls back to the
regular monotonic clock if raw time is unavailable. The exit report shows
the clock and how many pairs were ready without an extra preparation wake.
If the engine stops supplying blocks for 20 ms past the original send
deadline, the sender discards its stale converter history and primes a
fresh stream when audio returns. This leaves local playback independent
of network recovery.
Only set `driftnet_tai_offset` when an external PTPv2 service already
disciplines system UTC. Enter the TAI minus UTC offset
in seconds. DriftOS does not configure PTP or verify clock lock.

### Ableton Link over Ethernet and USB

Ableton Link scans running network interfaces with an IPv4 address. In
**UTILITY › SYNC**, set **SYNC SOURCE SELECT** to **ABLETON LINK**.

- **Ethernet.** Connect the SP-16's LAN port to the same switch or router as the computer, or straight to the
  computer. On a direct cable both ends can use link-local addresses (169.254.x.x). Allow Live or the Link app
  through the computer's firewall.
- **USB.** Link can only use USB if the unit's kernel turns the cable into a network interface. That needs a USB
  Ethernet adapter driver for the USB-A port, or a network gadget for the USB-B port. The stock firmware is only
  known to ship the USB-B MIDI and mass storage gadgets. DriftOS loads no kernel modules and changes no interface for
  Link. When Link starts, the log lists known USB network drivers it finds, for example
  `ABLETON LINK: USB network drivers (3.0.35): host none; gadget none`. An empty list means no matching driver was
  found in the module indexes or sysfs. A running USB interface with an address shows as `(USB)`.
  Plans for Link over the USB-B cable are in [docs/link-usb-b.md](docs/link-usb-b.md).

With `log_file=1` in `driftos.conf`, the log (`data/driftos/logs/driftos.log`) adds a
status line whenever the peers or the interfaces change: `ABLETON LINK: 1 peer, 120.0 BPM; eth0 169.254.3.7
(Ethernet)`. Two interfaces on the same subnet, such as two link-local cables, add a warning. The OS may route replies over
the wrong cable. Try one cable at a time or use separate subnets.

## Install CLAP plug-ins

All plug-ins are in `Plugins/` at the root of the stick. The launcher installs 23 plug-ins.
Palette 0.1.1 joins them in 0.0.8-fix1. Play its six built-in Studies or load a SoundFont or SFZ instrument.
Cirrus works as a granular effect and as an instrument you can play from the pads.
re:encode cuts the last bars into eight steps and repeats, swaps or reverses them, with clear or rough echoes.
Projects saved with re:encode 0.2.0 do not open in 0.1.0.
Smooth Drive adds Tube or Tape saturation to a stereo track. Drag across the curve to adjust Drive.
Spirals shifts the frequency of each echo. Smear sounds different in 0.2.1. Keep a copy of projects made with
Spirals 0.1.x before saving them.
Kerf 0.7.0 has a new panel with every setting over its knob, two filters, a modulation matrix and 31 more presets.
An update replaces a plug-in only if it matches an unchanged copy from an earlier DriftOS ZIP or release.
The launcher keeps that copy in `data/bootmenu/replaced/` until the next update. Other plug-ins stay as they are.
A bundled plug-in that you delete stays deleted. To get it back, put its own ZIP in `updates/`.

The [bundle manifest](tools/bundled-plugins.tsv) pins each release ZIP and its ARM binary.
The 0.0.6-alpha stick includes Anvil, Cortex Filter, Kerf, Machine, Reverie and Slink.
Use the individual release links below to add or update a plug-in on an existing stick.

**Opening projects from earlier versions**

Fonic, Mist, PRO1, Slink and Zilla now use plug-in IDs that match their names.
This build opens earlier projects and finds presets saved under the previous IDs.
Back up your projects, plug-ins and presets before updating. Keep the earlier plug-ins
with DriftOS 0.0.7 if you still use that release.

When installing by hand, move any old `minitonic.clap`, `Riptide.clap`, `PRO8.clap`,
`TB-MPC-3-P-0.clap` and `Syllable.clap` files off the stick. Leave preset folders in place.
Open a copy of the project and check it before saving. Saving changes to an earlier
user preset creates a copy under the current ID and leaves the original intact.

New PRO1 instances start in mono. Turn **Voice → Voices** up to four for chords.
PRO1 1.3.0 retunes the oscillators and filter. Keep 1.2.1 if you need the previous sound.
Keep a separate project copy for PRO8, which cannot read PRO1 saves.

| Plug-in | SP-16 release | Type |
|---|---|---|
| Anvil | [0.11.12](https://github.com/hdslave/hdslave-Anvil-Synth/releases/tag/sp16-v0.11.12) | Percussion synth |
| Cirrus | [0.1.0](https://github.com/hdslave/Cirrus/releases/tag/v0.1.0) | Granular effect and playable instrument |
| Cortex Filter | [0.5.1](https://github.com/hdslave/hdslave-Cortex-Filter/releases/tag/sp16-v0.5.1) | Stereo filter effect |
| Echelon | [0.4.14](https://github.com/hdslave/hdslave-Echelon-Synth/releases/tag/sp16-v0.4.14) | Synth and sequencer |
| Fonic | [0.2.2](https://github.com/hdslave/Fonic/releases/tag/v0.2.2) | Monophonic drum synth with Morph and 462 presets |
| Foundry | [0.8.0-sp16.5](https://github.com/hdslave/hdslave-Foundry-Drum-Machine/releases/tag/sp16-v0.8.0-sp16.5) | 16-voice drum machine with WAV playback and per-drum step editing |
| Kerf | [0.7.0](https://github.com/hdslave/kerf/releases/tag/v0.7.0) | Monophonic subtractive synth with stereo unison and 50 presets |
| Late Night FM | [0.2.4](https://github.com/hdslave/LateNightFM/releases/tag/v0.2.4) | Eight-voice, four-operator FM synth with 1991 Bass |
| Machine | [0.2.18-sp16.1](https://github.com/hdslave/hdslave-Machine/releases/tag/sp16-v0.2.18-sp16.1) | 18-engine synthesizer and drum kit |
| Mist | [0.7.0](https://github.com/hdslave/hdslave-Mist-Synth/releases/tag/sp16-v0.7.0) | Eight-voice Super Saw with an XY oscillator pad |
| MoonBass | [0.2.4-sp16.2](https://github.com/hdslave/hdslave-MoonBass-Synth/releases/tag/sp16-v0.2.4-sp16.2) | Analog-style kick synth |
| Mystik | [0.4.3-sp16.1](https://github.com/hdslave/hdslave-Mystik-Synth/releases/tag/sp16-v0.4.3-sp16.1) | Hand percussion synth |
| Necronomicon | [0.3.3-sp16.8](https://github.com/hdslave/hdslave-Necronomicon-Synth/releases/tag/sp16-v0.3.3-sp16.8) | Subharmonic synth with two four-step sequencers |
| Nexus | [0.1.12-sp16.2](https://github.com/hdslave/hdslave-Nexus-Synth/releases/tag/sp16-v0.1.12-sp16.2) | Macro oscillator synth |
| Palette | [0.1.1](https://github.com/hdslave/Palette/releases/tag/v0.1.1) | SoundFont and SFZ instrument with six built-in Studies |
| PRO1 | [1.3.0](https://github.com/hdslave/PRO8-SP16/releases/tag/v1.3.0) | Mono synth with up to four voices |
| Psychic | [0.3.5-sp16.2](https://github.com/hdslave/hdslave-Psychic-Synth/releases/tag/sp16-v0.3.5-sp16.2) | Generative synth with two eight-step sequencers |
| re-encode | [0.2.0](https://github.com/hdslave/hdslave-re-encode/releases/tag/v0.2.0) | Rhythmic echo and beat cutter |
| Reverie | [0.4.4-sp16.36](https://github.com/hdslave/hdslave-Reverie-Synth/releases/tag/sp16-v0.4.4-sp16.36) | Pad and chord synth |
| Slink | [0.9.34](https://github.com/hdslave/hdslave-Slink-Synth/releases/tag/sp16-v0.9.34) | Acid bass synth and step sequencer |
| Smooth Drive | [0.1.2](https://github.com/hdslave/SmoothDrive/releases/tag/v0.1.2) | Stereo Tube and Tape saturation |
| Spirals | [0.2.1](https://github.com/hdslave/hdslave-Spirals/releases/tag/v0.2.1) | Echo with a frequency shifter in the feedback loop |
| Zilla | [0.4.7](https://github.com/hdslave/Zilla/releases/tag/v0.4.7) | Vocal harmony instrument and vocoder effect |

The manuals of the plug-ins are in the release's `-docs.zip`, with `PLUGINS.txt`, which lists the versions. Nothing of
that goes onto the stick. The licenses of DriftOS and of all plug-ins are in one file, `apps/driftos/LICENSES.txt`.
[Kerf](https://github.com/hdslave/kerf/blob/v0.7.0/release-docs/LICENSES.txt) uses the MIT license for its code.
Cirrus, Fonic and Zilla include their own notices.
[PRO1](https://github.com/hdslave/PRO8-SP16/blob/v1.3.0/sp16/README.md#license) uses GPL-3.0-or-later. The remaining seventeen use the [hdslave Plug-in License](LICENSE-hdslave-plugins.txt).

To add a plug-in made for the SP-16, put its ZIP, unopened, in `updates/`. The launcher puts it in `Plugins/` at the next
start and leaves its manual out. Or copy its `.clap` file into `Plugins/` yourself, with the folder beside it if there is
one. If the ZIP holds a `Plugins` folder, copy what is *inside* it. Never drag a `Plugins` folder itself onto the stick: a
Mac would replace your whole `Plugins/` with it. On Linux, install the CLAP build for your desktop architecture.

On the SP-16 and DJS-1000, DriftOS scans for CLAP and LV2 plug-ins before audio starts. Both pickers use
the list in memory. Restart DriftOS to pick up changes to `Plugins/`. The first start after installing or
updating plug-ins can take longer. Loading a selected plug-in or preset can still read the stick.

A start menu can also install DriftOS on the SP-16's internal storage. DriftOS then finds the plug-ins on the stick too,
so have it in when DriftOS starts. The plug-ins you use then run from it: leave the stick in until you quit. USB STOP
doesn't eject it while one is loaded.

Plug-ins can be installed there as well, in `sp16boot/Plugins/`. DriftOS finds those whether it was started from the
internal storage or from the stick. With a plug-in in both places, the one beside the DriftOS that is running is used.

To scan in the background on first use, set `plugin_scan=lazy` in `driftos.conf`. This is the desktop
default. Set `plugin_scan=boot` to scan at startup or `plugins=0` to disable plug-ins entirely.

Set `plugin_load_pacing=1` to spread out the work of loading a CLAP plug-in during playback. A background thread
reads the file at a set pace, opens it, and locks it in memory in pieces. Its track or FX slot comes up when that is done.
The loader gives the current and queued scenes priority. Reads are paced by file size at `plugin_load_rate`
(8192 KiB/s by default), with a pacing window capped at `plugin_load_max_ms` (2000 ms by default). That gives
a 1 MiB plug-in about 125 ms, a 3.6 MiB plug-in about 450 ms and a 35 MiB plug-in about 2 seconds. A slow stick
can take longer.

With pacing enabled, at most two new plug-ins in the current scene come up per screen frame.
The queued scene's ready plug-ins come up together so they can play at the switch. A binary still loading at the
switch becomes available when its load completes. Set `plugin_warmup_blocks=4` to run four silent blocks
on the UI thread before the audio thread first uses a CLAP instance. Warm-up can advance the plug-in's
internal state before the first note. Paced loading and warm-up both default to 0. LV2 skips the paced reads and warm-up.

Choose **PLUGIN** as the track type, use **TRACK MENU › SELECT PLUGIN**, then open the **PLUGIN** card
to edit the instrument. SELECT PLUGIN opens on categories, each card showing how many plug-ins it holds: MONO SYNTH,
POLY SYNTH, DRUM SYNTH, SYNTH + FX (an instrument that is an effect too), OTHER and ALL. BACK in a category's list
returns to them. A plug-in's own tags place it; one they say too little about is under OTHER.
**SET SCALE** adjusts the scale pads' root note and range. Focus **NOTE** and turn
**Chord Lock** on to play the selected chord set while editing the instrument.
For an effect, choose **PLUGIN** in an insert, send, or master slot and select the effect.
A second STOP silences it as it does DriftOS's own effects, its tail and a frozen sound included, and so does letting go
of PLAY in GATE PLAY. LV2 has no command to end a tail, so an LV2 effect can still ring out.

Both pickers show each plug-in's version on the right, exactly as the plug-in reports it. An LV2 bundle's is its
`lv2:minorVersion` and `lv2:microVersion`. No number there means the plug-in reports none. Include the version when you
report a problem with a plug-in.

### Install LV2 plug-ins

Place an entire `.lv2` bundle, including its `manifest.ttl`, in `Plugins/`. The scanner also looks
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

Open **PRESETS** on a PLUGIN track or a PLUGIN FX slot. Turning the selector through the list loads each preset as
it lands on it, so no push is needed to audition; push or a tap loads the selected one. **SAVE PRESET…** saves the
plug-in's sound under a name; it is listed under **USER** for the same plug-in in every project on the stick, and
insert, send and master slots share one library. User presets are kept in `data/presets/Plugins/` on the stick. It is not
named after an app, so any app on the stick that hosts CLAP plug-ins the same way can find the same presets. Copy what is in
it to another stick, with the matching plug-ins, to take the library along. Presets in `Presets/Plugins/`, where they were up
to 0.0.7, still load. A project keeps its own copy of its plug-ins' settings when it is saved, so changing a
preset later leaves saved projects as they were.

## Slink's line in the piano roll

Slink's sequencer can write its line into the pattern as notes you can edit. On Slink's page hold SHIFT, push the
rotary and choose EXPORT TO PIANO ROLL (from mtslp's [fork](https://github.com/mtslp/DriftOS)). Set STEPS to REPLACE
the loop's triggers or KEEP USED steps, REPEAT to FILL PATTERN or ONCE, and ACCENTS, SLIDES and SLINK SWING on or off.
REVIEW counts the notes and says what else will change, and EXPORT writes them as one undo step.

- Notes keep Slink's own timing, whatever the project's SWING. A note Slink slides to starts while the one before is
  held. With Slide on TB-3PO, a step reached by an upward slide keeps the pitch before it, as Slink plays it.
- Accented notes get velocity 127, so the track's VELOCITY goes on. The track's MIDI FX and GENERATE go off for the
  pattern when the export replaces its triggers.
- SWITCH TO NOTES sets Slink's Mode to Notes, which holds in every pattern. Undo takes the steps back but leaves the
  Mode.
- Keys round to semitones. Slink's first scale, Gunakri, has keys up to 14 cents off them.
- Notes faster than the track's steps share a step, up to eight of different pitches. If two of the same pitch would
  have to, choose a faster track RATE first. A Slink that takes a new seed at each reset exports the line it holds now.

## MOTION RECORD with plug-ins

With MOTION RECORD on, REC armed and the pattern playing, a PLUGIN track records what you move on its instrument and on
the plug-ins in its rack, however you move it: on the plug-in's own screen (an XY pad writes one lane per axis), with the
encoders of its page, with HOME knobs 5 and 6 or with a mapped MIDI control. The next passes play the movement back to the
plug-in. While your finger or hand is on a control the lane stays silent and the control is yours; a finger that rests
on a pad keeps recording the place it rests on. Record over a lane by moving the control again. SHIFT + REC undoes
the take. With REC off a control you touch keeps your value until the pattern starts again.

A button that springs back, such as Slink's Regen, plays at the step you pressed it on. That counts for a press from HOME
or a mapped MIDI control. Slink, Anvil and MoonBass do not tell DriftOS about a button pressed on their own screen, so
those presses are not recorded. A control with steps holds its last value until its first point, as the pass before left it.

The knobs and the plug-in's saved sound keep the value you set yourself. It comes back when the lane is OFF or cleared,
the pattern changes or playback stops. A step lock on the same control gives way to its lane; matrix modulation adds to it.

**MOTION** lists each lane under the parameter's name, those of a rack device behind its slot (FX2 CUTOFF), with ON / OFF,
CLEAR and CLEAR ALL. Lanes are copied, moved and undone with their pattern and track, and FREEZE and RENDER AUDIO play
them. A lane belongs to the plug-in it was recorded on: choose another one and the lane rests, named with its plug-in, until
that plug-in is back in the same place. A track plays up to 32 plug-in lanes in a pattern; NO MORE PLUG-IN MOTION LANES ON
THIS TRACK shows when a movement finds no room. Plug-ins in SEND and MASTER belong to no track and do not record.

Earlier releases open a project with these lanes, keep them when they save and do not play them.

## Freeze a plug-in track

**FREEZE**, beside MUTE MODE at the top of TRACK MENU, records a PLUGIN track to audio. Each pattern is played a few
times offline and its last pass is kept as one loop, so notes that ring past the pattern's end are in it; patterns that
play the same share a loop. The loops play in time with the transport, and the plug-in is unloaded, so it no longer
counts against the plug-in DSP and active limits. **UNFREEZE** brings the plug-in back with the sound and preset it had,
playing the track's notes live again. While the transport plays, the loop plays on until the pattern starts again (or a
switch starts the next pattern), and the plug-in takes over on that beat, so a plug-in with its own sequencer starts in
step with the pattern. A switch that lands mid-pass (CONTINUE) ends the loop there, and the plug-in comes in where the
next pass starts. A tempo change meanwhile stretches the loop as it does a frozen track's. STOP ends the loop at once.
If the instrument fails to start or reports a processing error during recording, Freeze cancels the take and leaves the
live instrument in place.

**If FREEZE refuses a track**, check all patterns in the scene, including the tracks in its choke group.
Save a copy before changing the sequence.

- Use **WRITE STEPS** first if you want to keep a generated rhythm, then turn off **GENERATE**.
- Turn off track **FOLLOW ACTIONS** and clear custom **POLYMETER** loops and rates and set DIRECTION to FORWARD for the parts that play.
- Set **CONDITION** to **ALWAYS** and **PROBABILITY** to **100%** on the instrument’s active steps
  and notes that choke it. Check step locks as well as track defaults.
- Enable the instrument and bypass its MIDI FX where they process notes. **FREEZE TO PATTERN** on
  EXTERNAL MIDI tracks is a separate command that writes notes.

Freeze follows the current BAR MODE. In 4 BARS it records up to 64 steps and keeps the remaining steps in the
project. To include those steps in the recording, unfreeze the track, select 8 BARS and freeze it again.

A frozen track stays as it is until UNFREEZE. Edits to its notes or to SWING do not change what it plays, and the
controls the recording replaces are greyed out: the PLUGIN card, PRESETS, SELECT PLUGIN, SET SCALE, NOTE, SEQUENCE and
the MIDI FX tiles. DEVICE CHAIN, MIXER, LFO, AUTOMATION and MUTE MODE still work on the recording. MIDI IN and the
touch strip's SCRATCH leave it alone until UNFREEZE. The strip's PITCH does not bend the recording either: it plays at
the pitch it was recorded at, and FROZEN TRACK: PITCH NOT APPLIED shows when the strip acts on it. Copying or swapping patterns in a scene, or copying the track,
moves their loops with them, and deleting a pattern silences its loop. A copied track, or a pattern copied from
another frozen track, plays for each pattern the loop this recording made from the notes it lands on, where there is
one, so the copy of a track whose notes were edited after FREEZE can play a different loop from its source.

Compared with the live plug-in, a frozen track that starts from the top, or switches pattern mid-pass, carries the tails
of the last pass. STOP fades it out over 2 ms without release tails. A STOP STEPS mute or a choke silences the loop
until the track's next note. A tempo change time-stretches the loop and keeps its pitch, as MASTER TEMPO does. While the
CPU governor holds new MASTER TEMPO notes, or with STRETCH ENGINE set to NONE, it follows the tempo resampled instead,
so its pitch moves, until a downbeat where a stretcher is free.

The recordings are kept in the project's `frozen/` folder. If one is missing, the PLUGIN card reads **MISSING WAV**.
**DETACH** looks for it again and, if it is still missing, unfreezes the track to its live plug-in; FREEZE records it
again.

Builds without FREEZE load a frozen track unfrozen, its plug-in playing live. In DriftOS 0.0.4-alpha, and in
hdslaveOS-SP16 0.0.3 while no pattern has steps past bar 4, a SAVE keeps the recording and a SAVE AS leaves it behind,
so the copy opens here as MISSING WAV. Of the edits made there to a frozen track, its notes and its plug-in's sound
are not heard here until UNFREEZE, while its MIXER, DEVICE CHAIN, LFO and MUTE MODE apply to the recording. SELECT
PLUGIN there drops the freeze, and the track opens here live with the plug-in chosen there, if any; DELETE TRACK drops
it with the rest of the track. 0.0.3 opens a project saved here read-only once a pattern has steps past bar 4, and
so do older builds (hdslaveOS-SP16 0.0.1 and 0.0.2, freesp16 0.2.0 and 0.2.1). These also open it read-only once 0.0.3
or later has rewritten its project-wide part, which every save does except a SAVE of scene edits alone to a project
made in one of them; until then they treat it as 0.0.4-alpha does.

## Run on the Linux desktop

The same app runs natively on Linux x86-64 in an 800 × 480 or 1280 × 768 window (the larger one when it fits), with
ALSA audio (PipeWire and PulseAudio work through `default`), the computer keyboard laid out like the panel and the
mouse as the touch screen. See [desktop settings](#desktop-settings) and the [default key map](src/platform/linux/input/KeyMap.cpp).

| Panel control | Default keys |
| --- | --- |
| PLAY, STOP, REC | Space, B, G |
| Pads 1–16, bottom row first | `Z X C V`, `A S D F`, `Q W E R`, `1 2 3 4` |
| Steps 1–8 and 9–16 | `5 6 7 8 9 0 - =` and `T Y U I O P [ ]` |
| BAR 1–4 | F1–F4 |
| TRACK, MUTE, SLICE, SCALE | F5–F8 |
| SCENE, PATTERN, strip MODE, strip HOLD | F9–F12 |
| HOME, BACK, selector push | Home, Esc, Enter |
| Turn the selector | Comma or period |
| Select an encoder | Left or Right, or Ctrl + 1–6 |
| Turn the selected encoder | Up or Down. Hold Alt for fine adjustments. |

## Analog filter switching

On the SP-16, open the low-pass cutoff, turn down resonance and high-pass cutoff, and leave **ACTIVE** on.
Run **MEASURE** under **MIXER › ANALOG FILTER SETTING › PROCESSOR › EXTERNAL**. The measurement briefly
interrupts the filter's audio. A successful measurement enables primed ACTIVE crossfades at the same route
for the current audio session. Route changes use the short fade and let the new route fill the loop before
its return is heard. Other mixer paths stay at their usual latency.
Very short ACTIVE pulses can end before the loop finishes priming.

The loop makes the master late by its round trip while ACTIVE is on. So that the MIDI clock out, notes out and a
followed MIDI clock stay with what you hear, DriftOS moves them by the loop's lag while ACTIVE is on at MASTER. With no
`afs_loop_latency_frames` set and no MEASURE yet, it finds the lag itself about a second after start while ACTIVE is
off, by sending a short click on the filter send only; MAIN OUT does not carry it and the MEASURE readout is left as
it was. ACTIVE on a track or on OUT 1-2 in 8CH mode is not compensated.

For a fixed external loop or to override the session measurement, set `afs_loop_latency_frames` to the device's
round-trip lag in 44.1 kHz frames. If using the mixer's MEASURE readout for this setting, subtract 64 frames for
the input block the engine adds itself.

## Build

Requirements: CMake 3.25 or newer, Ninja, Python 3, a C++20 compiler, and Docker for the hardware build. For the
desktop build on Debian / Ubuntu: `libasound2-dev libx11-dev libxext-dev libxi-dev libegl-dev libgles-dev` (Wayland:
also `libwayland-dev libxkbcommon-dev wayland-protocols`).

```bash
git clone https://github.com/hdslave/DriftOS.git
cd DriftOS
cmake --preset linux-gcc
cmake --build --preset linux-gcc -j8
ctest --preset linux-gcc -j8
deliverables/linux-gcc/driftos
```

`ctest -j` runs the test cases side by side. A case that needs the machine to itself, because it watches the clock or
uses a fixed network port, has the tag `[serial]` and runs alone. Each test program gets a temporary folder of its own.
Give every other case that writes files in the build folder a name that no other case uses.

For an existing checkout, run `git remote set-url origin https://github.com/hdslave/DriftOS.git` to update
its GitHub remote.

Build and package for the SP-16 with the cross-toolchain image described in [toolchain/Dockerfile](toolchain/Dockerfile).
If the image is absent, build it once with `docker build -t sp16-toolchain:v2-gcc13 toolchain`.
The [packager](tools/README.md) fetches the pinned plug-ins and writes the DriftOS ZIP, the manuals' ZIP and
checksums to `deliverables/package/`. It takes the launcher from `boot/autoexec.bin`. `boot/` is the
[SP-16 bootloader](https://github.com/PimpMySP16/sp16-bootloader), a submodule, so fetch it once first. If that file is older than its source, add
`--without-launcher` for a ZIP to test with ([how to make it](https://github.com/PimpMySP16/sp16-bootloader#build-autoexecbin)).

```bash
git submodule update --init
scripts/unit-build.sh
scripts/stick-package.sh
```

Every build copies its programs (the app and `sixteen-dump`) to `deliverables/<build>/` (`deliverables/linux-gcc`,
`deliverables/unit-armel`, …); Release builds copy them stripped, and `build/<build>/` keeps the originals with their
debug info.

The hardware build runs in a Docker cross toolchain (`toolchain/Dockerfile`: GCC 13, Debian wheezy armel sysroot) and
checks that the binary needs nothing newer than glibc 2.13. CI runs lint, Linux and headless tests, a Linux Release
build, an SDK build, and the unit package. On a version tag or a manual run it runs every test, and all of them again as
ARM programs under QEMU (`scripts/armel-check.sh`). A matching version tag creates a draft release with four files: the
DriftOS ZIP, the manuals' ZIP, the exact tagged source archive and their SHA-256 checksums. Keep both versions of the
[Quest manual](docs/quest/README.md) current.
Tags ending in `-alpha`, `-experimental`, `-fix1` or `-fix2` create draft prereleases. The app and package filenames carry
the tag's version. To reproduce an alpha package locally, check out its tag and export
`SP16_RELEASE_SUFFIX=-alpha` before running the unit build and stick packager. The base version comes from
`CMakeLists.txt`. The stick uses the `driftos` executable and paths.

### Desktop settings

Use `--key=value`, environment variables such as `DRIFTOS_WINDOW_SCALE=1.6`, or a settings file
passed as `--config=/path/to/driftos.conf`. Run `driftos --help` for the full list. Desktop
projects and settings use the `driftos` subdirectory of the corresponding XDG data and config paths.
If the new subdirectory does not exist, DriftOS uses an existing `hdslaveos-sp16` data or config subdirectory.
Existing `HDSLAVEOS_SP16_*` variables also work. A `DRIFTOS_*` setting takes precedence over its old name.
The default JACK and ALSA sequencer client name is `driftos`. Set `jack_client=hdslaveos-sp16` to keep JACK
connections that use the old client name.

| Setting | Values |
|---|---|
| `display` | `x11`, `wayland` (the default when `WAYLAND_DISPLAY` is set), `none` |
| `window_scale` | `1` (800 × 480) or `1.6` (1280 × 768); by default the largest that fits the screen |
| `render` | `soft` (default) or `gles2` (OpenGL ES 2 through EGL) |
| `audio_device` | a device id from `--list_audio`, `jack`, or `file:<path.wav>` to record the output in real time |
| `boot_film` | `1` previews the [boot film](resources/film/README.md) in an 800 × 480 desktop window. The SP-16 ignores `1` and goes straight to HOME by default. Its test setting `preview` requires the separate film file. |
| `screenshot` | write the last frame (PPM) when the app quits |

On the desktop, **Ctrl + mouse wheel** plays the touch strip (releasing Ctrl lifts the finger), **F11** is the strip's
MODE and **F12** its HOLD. **Hold F11** for half a second to open the strip editor. **Shift + F12** opens GENERATE.

## Source layout

| Folder | What's in it |
|---|---|
| `src/base` | threads, real-time helpers, OS wrappers, logging |
| `src/model`, `src/params`, `src/edit` | the data model, the parameter catalogue, commands and undo |
| `src/dsp`, `src/fx`, `src/engine` | DSP kernels, the effects and the real-time audio engine (voices, mixer, sequencer) |
| `src/midi`, `src/sync`, `src/audio` | MIDI ports, PRO DJ LINK, USB audio interfaces |
| `src/domain`, `src/services` | the instrument's operations; sample library, projects, stock import / export, rendering |
| `src/surface`, `src/gui` | the panel's controls; screens, popups, widgets and the renderers |
| `src/plugin` | the CLAP and LV2 hosts and the plug-in scanner |
| `src/presets` | the user preset files |
| `src/hal`, `src/platform` | the hardware interfaces and their implementations: `imx6` (the instrument), `linux` (the desktop), `headless`, `shared` |
| `src/app` | the composition root |
| `tests/` | unit, snapshot, golden audio and benchmark tests |
| `sdk/sp16-clap` | the plug-in SDK (MIT) |
| `toolchain/`, `cmake/`, `scripts/`, `tools/`, `packaging/` | build, packaging and checks |

`src/` is the include root. Modules register themselves, so new screens, effects and controllers don't require
editing shared files; `tools/lint/check-deps.py` and `tools/lint/rt-lint.py` enforce the dependency rules between modules and the
real-time rules of the audio thread.

## Contributing

Report bugs and propose changes in [this project's issues](https://github.com/hdslave/DriftOS/issues).
Read [CONTRIBUTING.md](CONTRIBUTING.md) before opening a pull request.

## Contributors

- [hdslave](https://github.com/hdslave) is the maintainer. hdslave built DriftOS, porting and combining the features
  from freesp16, LiveSP16 and EMBER16 into one app, and created [DriftNet](https://github.com/hdslave/DriftNet) and
  its [network audio protocol](https://github.com/hdslave/DriftNet-protocol), the bundled hdslave CLAP plug-ins, the DRIFTOS
  theme and the original app artwork. hdslave also started freesp16's
  [`feat/plugin-tracks`](https://github.com/freesp16/freesp16/tree/feat/plugin-tracks) branch, which the
  [sp16plugins](https://github.com/PimpMySP16/sp16plugins) plug-in standard was based on. It brought CLAP instrument
  tracks, CLAP effects in FX slots, plug-in presets, the shared plug-in folder and the first `org.sixteen.screen`
  plug-in screen extension to freesp16, which merged it into main on November 30, 2026. hdslave's other freesp16
  work on main includes the delays' TAPE mode, live-take protection during track swaps, checked storage before
  standby, lit pads with MUTE LED BRIGHTNESS and the Ducker source fix.
- [technopop47](https://github.com/technopop47) wrote the [freesp16](https://github.com/freesp16/freesp16) v2 rewrite that this project builds on and the MIDI clock follower.
- [labestiaroot](https://github.com/labestiaroot) developed the LiveSP16 audio and display fixes, LV2 hosting, and plug-in DSP budget checks adapted for DriftOS. See [LiveSP16 core tracking](UPSTREAM.md) for the individual changes.
- [Tristantinus](https://github.com/Tristantinus) designed EMBER16, whose features were ported to DriftOS: its ten effects, including CHANNEL EQ, TRANSIENT, TAPE ECHO and PLATE REVERB; POLYMETER, FOLLOW ACTIONS, STEP PROBABILITY, lock end modes and MUTE / SOLO MEMORY; MIDI FX and MIDI IN on MIDI tracks; GRAIN, WAVE and TWO BAND time stretch; recorded motion; the aftertouch feel; and its waveform, icon and Trash ideas.

## License

The application is [AGPL-3.0-only](LICENSE) and the [plug-in SDK](sdk/sp16-clap) is MIT. 2000 MODE's amp envelope
is a GPL-3.0-only port of VMPC2000XL's, combined with the application under section 13 of both licenses. See [LICENSING.md](LICENSING.md) and [THIRD_PARTY.md](THIRD_PARTY.md) for source and dependency licenses.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. This project is
independently maintained.
