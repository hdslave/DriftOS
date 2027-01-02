<p align="center"><img src="img/driftos-poster.webp" alt="The DriftOS poster. A chrome DriftOS wordmark and the line SP-16 SAMPLER SYSTEM sit above a curved sheet of clear glass and a lime brush stroke. Below, a TORAIZ SP-16 with its pads lit violet, blue and lime." width="420"></p>

# DriftOS Quest

**How DriftOS differs from the stock SP-16 software**

The **TORAIZ SP-16** ships with Pioneer DJ's stock software. **DriftOS** is an open-source sampler and groovebox app for the same instrument, and it runs from a USB stick. Ten short chapters show what changes when you launch it. A list of smaller changes and a summary table follow.

**Before you start**

- **Stock starts first.** You launch DriftOS from the launcher on the stick, after the stock software has started.
- **Your projects come along.** DriftOS opens projects and samples made with the stock software.
- **It is independent, and unfinished.** DriftOS is a work in progress, maintained independently of Pioneer DJ and AlphaTheta.

> On this page, *stock* means Pioneer DJ firmware 1.60 (October 2019). Pictures marked *illustration* are drawings of an idea. Pictures marked *screenshot* show DriftOS itself, most of them in its SP-16 CLASSIC theme.

Quest covers the [DriftOS 0.0.8-fix2 release](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8-fix2). Check UTILITY › INFORMATION › Version No. on the sampler. Where a control is new or changed, the text names 0.0.8 and says how 0.0.7 did it. For the manual that shipped with 0.0.7, see [Quest at v0.0.7](https://github.com/hdslave/DriftOS/blob/v0.0.7/docs/quest/README.md). If you installed **0.0.6-alpha** from Releases, use the [manual for that release](https://github.com/hdslave/DriftOS/blob/v0.0.6-alpha/docs/quest/README.md).

For the animated web manual, extract the [repository ZIP](https://github.com/hdslave/DriftOS/archive/refs/heads/main.zip) and open [`docs/quest/index.html`](index.html) from the extracted folder. Use its switch to compare the stock and DriftOS numbers.

## Contents

| Part | Chapters |
| --- | --- |
| **Part 1 · Boot up** | [01 Start from a stick](#chapter-01-start-from-a-stick) · [02 Pick a theme](#chapter-02-pick-a-theme) |
| **Part 2 · Build the beat** | [03 Longer patterns](#chapter-03-longer-patterns) · [04 Build the rack](#chapter-04-build-the-rack) · [05 Add instruments](#chapter-05-add-instruments) · [06 Bend the sample](#chapter-06-bend-the-sample) |
| **Part 3 · Move and connect** | [07 Speak MIDI](#chapter-07-speak-midi) · [08 Move everything](#chapter-08-move-everything) · [09 Leave the box](#chapter-09-leave-the-box) · [10 The way back](#chapter-10-the-way-back) |
| **Smaller changes** | [Small things that add up](#smaller-changes) |
| **Summary** | [Stock vs DriftOS](#summary) |

Start with the [piano roll](#edit-notes-in-the-piano-roll), [meters](#check-pitch-and-frequency), [FREEZE](#freeze-an-instrument), [CLAP loading](#paced-clap-loading), [sample editing](#save-a-take-or-a-selection), [Chord Mode](#chord-mode), [Touch Arp](#play-the-touch-strip) or [network audio](#send-audio-to-a-mac).

Each chapter compares stock and DriftOS on one topic, then shows you the buttons to press. Read them in order or jump to the one you came for.

- **Stock vs DriftOS:** the difference in two short answers
- **Try it:** where it is on the instrument
- **Also new:** smaller extras from the same area

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 1 · BOOT UP</b><br><sub>Chapters 01 and 02</sub></p>

## Chapter 01: Start from a stick

> Launch DriftOS from a USB stick.

<img src="img/boot-stick.svg" alt="A USB stick slides into the SP-16. The screen goes from the stock software to a menu with DriftOS selected, through a burst of VHS tracking, to the DriftOS home screen." width="100%">

*Illustration.* The launcher on the stick is what starts DriftOS.

| Stock | DriftOS |
| --- | --- |
| Built into the instrument. It starts when you switch on. | Lives on a FAT32 USB stick, next to its launcher, your projects, your samples and your plug-ins. |

**Try it · Prepare the stick**

1. Download [driftos-0.0.8-fix2.zip](https://github.com/hdslave/DriftOS/releases/download/v0.0.8-fix2/driftos-0.0.8-fix2.zip) from the [0.0.8-fix2 release](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8-fix2).
2. Format a USB flash drive as **FAT32** with one partition. This **erases the drive**, so copy off anything you need first. A drive of 32 GB or less is the easiest choice. Skip this step if the stick is already FAT32 [with one partition](../../README.md#check-that-the-stick-has-one-partition): DriftOS goes beside what is on it.

   | Computer | How to format |
   | --- | --- |
   | Windows | In **This PC**, right-click the stick, choose **Format**, set **File system** to **FAT32** and press **Start**. |
   | Mac | In **Disk Utility** choose **View › Show All Devices**, select the stick's top line and click **Erase**. Choose **Master Boot Record**, not GUID, and **MS-DOS (FAT)**. |
   | Linux | In **Disks** or the file manager, format the stick and pick the type **FAT**. |

3. Extract the ZIP on your computer. On Windows, right-click it and choose **Extract All…**. On a Mac, double-click it. On Linux, right-click it and choose **Extract**.
4. Open the extracted folder, select everything *inside* it and drag that onto the stick. When you open the stick you must see `autoexec.bin`, `package.txt`, `app` and `plugins` straight away, not one folder that holds them. (A 0.0.7 ZIP has `autoexec.bin`, `driftos`, `driftos-data`, `Plugins` and `PluginDocs`.) Don't rename anything. This is for a new stick. One that has DriftOS or another program already gets the ZIP in `updates/`: see **Updates** below.
5. Eject the stick on the computer, then pull it out.

**Try it · Boot into DriftOS**

1. Switch the SP-16 on *without* the stick and wait for the stock home screen.
2. Insert the stick. A menu opens: turn <kbd>SELECT</kbd> to DriftOS and press it, or wait 8 seconds. From then on the stick can stay in when you switch the SP-16 on. At the first start the launcher puts everything in its place, so `app` becomes `apps/driftos`. Check the version in UTILITY › INFORMATION.
3. To finish, hold the rear <kbd>POWER</kbd> button until the unit switches off. Leave the stick in while DriftOS writes and the launcher unmounts it.

**Back to the stock software.** Nothing is installed on the SP-16. Switch it on without the stick and the stock software starts. From DriftOS, hold <kbd>SHIFT</kbd> + <kbd>BACK</kbd> for 2 seconds for the menu, then press <kbd>BACK</kbd> twice.

**It doesn't start?** If the stock software stays on the screen, check that the stick is FAT32 with one partition and that `autoexec.bin` is at its top level. If the menu shows no DriftOS row, put the ZIP in `updates/` and start again. The README has [every step and more checks](../../README.md#run-on-the-sp-16).

**The stick, folder by folder**

```text
USB stick/
├── autoexec.bin            the launcher
├── apps/                   every program, one folder each
│   ├── driftos/            DriftOS
│   └── sp16app/            EMBER16, if you add it
├── data/                   what the programs keep, safe from updates
│   ├── driftos/            settings, recovery copies, your Chords/User.tsv and MIDI/Guides/
│   ├── sp16app/            EMBER16's settings
│   └── presets/            your plug-in and effect presets
├── Plugins/                all plug-ins, yours and those that came with DriftOS
├── updates/                drop a new version or a plug-in here, still zipped
└── PIONEER DJ SAMPLER/     what you make, in the stock software's own folder
    ├── Projects/
    ├── Samples/            with Recordings/
    ├── Scenes/
    └── RenderedAudio/
```

Add samples from a computer: put a folder or a ZIP of WAV, AIFF, FLAC or MP3 files in `updates/`. The launcher asks at the next start, then adds it to the samples in <kbd>BROWSE</kbd> and never replaces a sound. Leave `PIONEER DJ SAMPLER` alone on the computer: a Mac replaces a folder of the same name with everything in it. DriftOS makes the folders in there when you first save into them. A second stick works too. If it has a `PIONEER DJ SAMPLER/Samples` folder, DriftOS shows that folder. If not, it looks for `TORAIZ/Samples`, and if neither is there it shows the whole stick. <kbd>SAVE TO USB</kbd> in SAVE AS writes native projects to `PIONEER DJ SAMPLER/Projects/` on the stick you choose. An optional `driftos.conf` at the top of the stick holds launch settings, one key=value per line.

**A stick from 0.0.7 or earlier.** Your files stay where they are: `Projects/`, `Samples/` and `Presets/` at the top level still open, and new work goes to the folders above.

**Also new**

- **VHS launch.** The launcher is EMBER16's, and each program chooses its own start animation. For DriftOS, the launcher shows rolling VHS tracking and static, then fades straight into HOME. A program that says nothing gets its icon with a loading bar.
- **POWER keeps your session.** Switch rear POWER off. DriftOS first writes unsaved changes to its recovery copy and notes the open project, so with RESUME on, the default, the next start reopens it as you left it. Since 0.0.8, RESUME OFF makes each start a new project, so SAVE first. In 0.0.7, RESUME OFF does nothing. SAVE still updates the project file. Since 0.0.8, POWER always switches the unit off, without a question, even if that write fails. Only switching it back on in time keeps the unit on. In 0.0.7, DriftOS asks when the write fails.
- **A way back to the menu.** Hold <kbd>SHIFT</kbd> + <kbd>BACK</kbd> for 2 seconds, choose UTILITY › SYSTEM › EXIT TO BOOTMENU, or hold <kbd>SHIFT</kbd> + <kbd>USB STOP</kbd> for 1.5 seconds. With unsaved changes, choose OK to return with a recovery copy or CANCEL to stay.
- **Apps side by side.** Every program has its own folder in `apps/` and its own projects and settings, so DriftOS and EMBER16 share one stick and one menu. To add EMBER16, drop its ZIP, unopened, into `updates/` on the stick. You keep the menu you have. See [programs, plug-ins and samples](../../README.md#programs-plug-ins-and-samples).
- **Coming from hdslaveOS-SP16.** Back up the stick before updating. The launcher can reuse your old library and settings. See the [upgrade guide](../../README.md#upgrade-an-hdslaveos-sp16-stick).
- **Updates.** Back up the whole stick, then drop the new ZIP, unopened, into `updates/` on it. The launcher installs it at the next start and keeps the version before until the new one is complete. Nothing of yours is in the way: settings, projects, samples and your own plug-ins stay. A stick from 0.0.7 or earlier has no `updates` folder: make it, put the ZIP in it, and copy only the `autoexec.bin` from inside the ZIP to the top of the stick. Never unpack a ZIP onto a stick that is in use. Follow the [update steps](../../README.md#update-a-stick).
- **Plug-ins on the stick.** Palette joins the 22 plug-ins from 0.0.8, bringing the total to 23 in 0.0.8-fix1. The updated 0.0.7 stick includes fourteen. Chapter 05 shows which six also ship with 0.0.6-alpha. They are in `Plugins/` with the ones you add. An update brings its own copies up to date and leaves yours alone. To add one made for the SP-16, drop its ZIP, unopened, into `updates/`: the launcher puts it in `Plugins/` at the next start. If the ZIP has no `package.txt` in it, extract it and copy its `.clap` file or whole `.lv2` bundle into `Plugins/` by hand. If a plug-in's ZIP holds a `Plugins` folder, copy what is *inside* it: a Mac would replace your whole `Plugins/` with it. DriftOS builds the list before audio starts. Restart DriftOS to refresh it.
- **Stock work comes along.** FILES opens the SP-16's internal sampler folder, so projects and samples made with the stock software open in DriftOS.
- **No auto standby with the stick in.** The boot stick counts as a connected USB device, so AUTO STANDBY waits while it is inserted.
- **Keep a spare.** Your projects, samples and settings live on the stick. Copy the whole stick to a computer from time to time.
- **If something goes wrong.** The launcher writes `data/bootmenu/log.txt` on the stick (`bootmenu.log` up to 0.0.7), with the app's output in it. Attach it to a bug report.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 02: Pick a theme

> Pick how your screen looks.

<img src="img/home-themes.gif" alt="DriftOS Home in DRIFTOS, SP-16 CLASSIC, DARK, LIGHT, NOIR and CLOUD POP." width="100%">

*Screenshots.* In NOIR, the selected pad turns ivory and a line through a track number marks a mute. In CLOUD POP, the selected pad turns lime green and empty pads show the sky.

| Stock | DriftOS |
| --- | --- |
| One look. | Six themes. DriftOS starts in SP-16 CLASSIC unless you've saved another theme. |

**Try it.** <kbd>UTILITY</kbd> › <kbd>DISPLAY</kbd> › <kbd>THEME</kbd>

**Also new**

- **Touch that answers at once.** TOUCH BUTTON RESPONSE is ON TOUCH by default for header, side and dialog buttons. ON RELEASE waits until you lift your finger on the same button. Lists, tiles and drags still respond on touch.
- **Realign the touch panel.** On the SP-16, use the selector to open UTILITY › DISPLAY › TOUCH PANEL CALIBRATION. Tap and release the three outer crosses, then tap the centre cross to check the result. A failed check leaves the previous calibration in place. Press BACK to cancel before the final tap.
- **Mute and solo from the Mixer.** Tap a track number to mute it, or tap it with SHIFT to solo it. Since 0.0.8, it mutes the moment you touch it and the selected track stays selected, so you can play one track in SCALE while you mute the others. In 0.0.7, it mutes as you lift and selects that track, and a hold also solos. To change a level, touch the fader once to select the track, then drag the selected fader. The faders in OUTPUT SETTING work the same way.
- **Cue pads and inputs in headphones.** Tap HEADPHONES in MIXER. Tap pads to hear their playing audio before inserts, mute and faders. Tap IN 1 or IN 2 for mono in both ears, or IN 1-2 for stereo. The input plays alone or with the pads and replaces the sampler monitor in headphones. MAIN stays unchanged. Knob 4 sets the headphone level and the stereo meter shows the result. BACK keeps the selection. Tap a selection again to remove it, or CLEAR CUE to restore the HP CUE source in OUTPUT SETTING.
- **Icons that move.** ANIMATED FX ICONS makes a track's effect icons on TRACK MENU move with the effect while it plays.
- **Names that scroll.** SCROLL NAMES scrolls a sample or plug-in name that is too long for its place. In LIVE SAMPLING, only the selected track's name scrolls.
- **Clock display.** In UTILITY › SYSTEM › DATE & TIME, set CLOCK DISPLAY to 12-HOUR or 24-HOUR. It starts OFF. Check CLOCK STATUS. On the SP-16, choose a UTC OFFSET and set the time manually or enable NETWORK TIME. SYNC NOW works even when NETWORK TIME is off.
- **Pad colours.** NOIR keeps the pad LEDs in colour and shows the selected pad’s colour in TRACK SETTING. The other themes also show the pad colours on Home.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 2 · BUILD THE BEAT</b><br><sub>Chapters 03 to 06</sub></p>

## Chapter 03: Longer patterns

> Make a pattern that does not repeat every four bars.

<img src="img/sequencer-bars.svg" alt="Two step grids. The stock grid fills four bars, 64 steps. The DriftOS grid fills eight bars, 128 steps. A playhead sweeps each one." width="100%">

*Illustration.* Twice the pattern length on the same sixteen step keys.

| Stock | DriftOS |
| --- | --- |
| A pattern holds up to 64 steps: four bars. | A pattern runs for up to 128 steps: eight bars. Each track can also loop its own steps, and each step can have a chance of playing. |

**Try it · From five bars back to four**

Use <kbd>BAR 1–4</kbd> to select bars 1 to 4 for editing, or <kbd>SHIFT</kbd> + <kbd>BAR 1–4</kbd> for bars 5 to 8. In LENGTH mode, the same buttons set the pattern length. If you cannot reach bar 5, check UTILITY › PLAYBACK › SEQUENCE › BAR MODE. Choose 8 BARS to see and play all eight. Switching to 4 BARS keeps the later steps in the project.

1. If you're still in LENGTH mode after setting five bars with <kbd>SHIFT</kbd> + <kbd>BAR 1</kbd>, go straight to step 2. Otherwise, press <kbd>SHIFT</kbd> + <kbd>PATTERN</kbd> once to enter LENGTH mode.
2. **Release <kbd>SHIFT</kbd>**, then press the <kbd>BAR 4</kbd> button on the panel. The pattern now loops after four bars (64 steps).
3. Press <kbd>BACK</kbd> to exit LENGTH mode.

### Copy and paste a step

A fresh step uses the track settings. Tapping a trigger off clears its timing, velocity, retriggers and step locks. UNDO restores them together.

Hold <kbd>SHIFT</kbd> and tap the step key you want to copy. The top bar shows the source step and the last destination. Keep holding <kbd>SHIFT</kbd> and tap one or more destination keys. Each paste replaces the trigger, velocity, timing, retriggers and parameter locks, including their end modes. Copy a step with no trigger or locks to clear the destination. Release <kbd>SHIFT</kbd> to finish.

For example, copy a snare on step 5 to steps 9 and 13. You can change the bar or selected track between taps. The shortcut works on HOME and SEQUENCE. Exit PATTERN, SCENE or either length mode first. To edit a lock instead of copying, hold the step first and then press SHIFT.

### Edit notes in the piano roll

On a MIDI, External Synth or PLUGIN track, open TRACK MENU › SEQUENCE and tap <kbd>ROLL</kbd>. Tap an empty cell to add a note. Tap a note to see its pitch, bar, step, velocity and length. A step holds up to eight pitches. The AS-1 preset allows one. Since 0.0.8, tap it again to select its whole chord. A step key selects the chord first, then each of its notes. In 0.0.7, press the step key repeatedly to cycle through the notes.

On longer patterns, tap <kbd>1 BAR</kbd> to expand the selected note’s bar. Use the BAR buttons to move through the pattern and <kbd>ALL</kbd> to see it all again. Drag the grid up or down to scroll through pitches. <kbd>ZOOM +</kbd> and <kbd>ZOOM -</kbd> centre on the selected pitch. Tap <kbd>FIT</kbd> to bring the full pitch range back into view.

Since 0.0.8, turn the rotary to walk the notes in time. Turn knob 4 to move the selected note or chord by a step, or hold SHIFT to move it by a tick, 1/480 of a quarter note. Knob 2 changes its velocity, knob 5 its gate length and knob 6 its pitch. Each note of a chord has its own start, length and velocity. You can also drag up or down in the VEL lane to change the selected note’s velocity. A drag on another chord’s stem deselects the note and changes that whole chord. With a whole chord selected the knobs change all of its notes and keep their differences. Tap <kbd>DONE</kbd> to deselect. Double-tap a note to remove it. Push the rotary to remove the selected note or chord. For every bar of the pattern, hold <kbd>SHIFT</kbd> and tap CLEAR. In 0.0.7, knob 4 moves the whole step to an empty position, knob 6 moves the selected pitch by an octave, and length and velocity belong to the whole step. A tap on VEL opens AUTOMATION there, and <kbd>CLEAR TRIGGERS</kbd> on the selected step removes a whole chord.

Since 0.0.8, while <kbd>REC</kbd> records a pad or MIDI key on a note track, its note’s bar grows in the roll until you let go. Each note keeps the time you played it and the length you held it. <kbd>QUANTIZE</kbd> opens a dialog: tap the grid (1/1 to 1/32, or 1/8T to 1/32T), set SWING from −50 % early to +50 % late, then tap <kbd>APPLY</kbd>. It snaps the selected step, the targets or every bar. <kbd>ORIGINAL</kbd> puts the notes back where you played them; <kbd>CANCEL</kbd> or BACK leaves them alone. In 0.0.7, <kbd>QUANTIZE</kbd> sets the steps' OFFSET to zero at once.

### Polymeter, conditions and probability

POLYMETER gives each track its own loop and rate. CONDITION picks which passes can play a step. PROBABILITY sets the chance it plays on those passes.

<img src="img/polymeter.svg" alt="Three rings with 16, 12 and 7 dots turn on one clock, beside three lanes of 16, 12 and 7 steps whose playheads wrap at different times." width="100%">

*Illustration.* POLYMETER: three tracks, three loop lengths.

<img src="img/probability.svg" alt="Eight steps labelled with chances from 25 to 100 percent. Sure steps always flash. The others sometimes flash and sometimes miss." width="100%">

*Illustration.* STEP PROBABILITY: some steps only play sometimes.

**Try it.** In TRACK MENU › SEQUENCE, hold a step first, then press <kbd>SHIFT</kbd>. Turn knob 2 to 4:4 and knob 3 to 50%. The step now has a 50% chance of playing on every fourth pass. You can also select several steps first. With no held or selected steps, the knobs set the track defaults. Knobs 4–6 set POLYMETER's RESET, RATE and LENGTH.

**Track direction.** On SEQUENCE › STEP, leave all steps unselected and hold <kbd>SHIFT</kbd> while turning knob 1. DIRECTION saves with the track in this pattern. Try four steps with RESET FREE. FORWARD plays 1 2 3 4, REVERSE plays 4 3 2 1, PENDULUM plays 1 2 3 4 3 2 and PING-PONG plays 1 2 3 4 4 3 2 1. Holding or selecting a step keeps knob 1 on OFFSET.

<img src="img/shot-sequence.webp" alt="The DriftOS SEQUENCE screen with SHIFT held, on an eight-bar pattern. Eight of the sixteen steps hold triggers, each showing a slice number. The bar buttons read BAR5, BAR6, BAR7 and BAR8. The six knobs read OFFSET 0, CONDITION ALWAYS, PROBABILITY 100, RESET FREE, RATE 1/16 and LENGTH 128." width="100%">

*Screenshot.* SEQUENCE with SHIFT held. Knob 2 is CONDITION and knob 3 is PROBABILITY.

**Swing your retriggers.** Open BPM/QUANTIZE and tap RETRIGGER SWING directly below SWING. The project’s SWING amount delays every other repeat at the selected RETRIGGER SPD. Triplet rates stay even, and FUNKY ROLL keeps its own stroke timing. New projects start with the switch on. Older projects open with it off.

### GENERATE, in depth

**New in 0.0.8.** GENERATE has been rebuilt since 0.0.7: its tabs, the kit styles and beats, MORPH, MY PARTS and all but fourteen of the rhythms are new. The text below describes 0.0.8. [Quest at v0.0.7](https://github.com/hdslave/DriftOS/blob/v0.0.7/docs/quest/README.md#generate-in-depth) describes the screen in that release.

[Open the eight-track listening lab](generator.html) in your extracted Quest folder. Press PLAY and try the conga against the rim. In KIT, five tracks use generators and three play programmed steps. The browser synthesizes the drums. The sampler has its own engine. The single-track lab in the [web manual](index.html#generate) is still available for detailed cell and clock edits.

- **Find every Zularic rhythm.** Open the **RHYTHM** tab. Tap **LIBRARY** for eight pages of named rhythms, 84 in all, from BASICS and AFRICA to EUROPE and EAST ASIA. Each shows its pulses, and the wheel stays beside them. The browser labs play fourteen of them. Linking a named rhythm keeps your choice. Try a conga on BEMBE and switch from BODY to HALF. Seven hits become four. BEMBE and FUME-FUME use twelve pulses. On a 16-step loop the first four pulses play again before the loop resets. **ROLE BEAT** on the KIT tab returns to the kit suggestion.
- **Play the knobs.** On most tabs knob 5 is WOGGLE and knob 6 its RATE, with SEED and CLOCK on SHIFT, and knobs 1 to 4 follow the tab. On **FEEL** and **JAM** they are GROOVE, FUNKY ROLL, ACTIVITY and POCKET, knob 6 is KIT STYLE and knob 5 is MORPH once a style is on. On **BEAT** all six belong to the kit, and on **NOTES** to the bass, lead or chords. PLAY, GATE and ADD stay above the wheel.
- **Keep the pocket.** On FEEL, start at 50% activity and 0 ms. Drag left to push or right to lay back. Move up to add quieter hits and down to thin the pattern. On BEAT, pick a **KIT STYLE** for the whole kit: HATS (an open hat in the closed hat's gaps over a tight kick and snare), DRIVE, SHUFFLE, LAZY, HALF TIME, CLAVE (built around the named rhythm one of its tracks plays), NEW JACK, TRAIN, BOOGALOO, FUNK or ELECTRO. ORIGINAL is the plain generator, and a new kit starts there. Raise **GROOVE** to hear more of it: accents, late notes between the beats and soft ghost strokes, with a steady step 1. It works at WOGGLE 0. Picking a style brings GROOVE to 50%, and a track you have not used GENERATE on joins the kit already playing. On FEEL and JAM, tap a bottom step to pin a hit, tap again for a rest, then tap to let the generator decide. These overrides repeat every 16 track steps. A written count still wins.
- **Change the beat.** Every style but ORIGINAL has six beats, each with its own kick, backbeat, hats and percussion. On **BEAT**, tap a tile for BEAT A, set TILES SET to BEAT B and tap another. Drag **MORPH** to walk the kit across a step at a time. **AUTO MORPH** does it for you, there and back over 4 to 32 bars. Set CHANGES to THIS PART to swap the hats and keep the drums.
- **New beat, whole kit.** On **BEAT**, tap **KIT SEED**. Every part changes at once, and the style stays. Tap again for the next of 32, or hold SHIFT and tap to go back. Put one seed on BEAT A and another on BEAT B, and MORPH walks between them.
- **Bring your own parts.** With **MY PARTS** on, steps you programmed or recorded play as you wrote them and the generated parts fit around them. Program a snare on step 9 and the clap joins it while the kick stays out of the way. Turn MY PARTS off and PLAY uses the generated part instead. Your steps stay in the pattern.
- **Add a bass and chords.** Select a track with a bass sound, open **NOTES** and tap **BASS**. Tap **CHORDS** and **LEAD** on two more tracks. They play the KIT STYLE and its beat with the drums, in one KEY, over the same four bars of chords. Tap a bar and a degree from I to VII to change a chord. Try another LINE, and turn MOVEMENT up for a line that jumps around more. MORPH, FILL and the JAM keys move the notes with the kit. On a SAMPLE track, set SAMPLE NOTE to the note the sample holds. **TECHNO** on one more track adds a short percussive riff in the gaps the others leave. Give it a strange synth sound. MOVEMENT at 0 keeps it on one note.
- **Know what moves.** On MOTION, **FIXED** repeats one bar and stops it reacting. **REACT** keeps the cell, plays the four-bar phrase and lets linked parts listen. **EVOLVE** also lets the Woggle patch move the hits. Track chance, step locks and conditions still apply. Check the green loop or the color-shifting die in the top row, and tap it to see what can change the hits. Timing, velocity and roll counts can vary in all three modes.
- **Play call and response.** Leave GENERATE off on a programmed rim track. On the conga, open **KIT**, pick that track under LISTEN TO. It starts on ANSWER. Mute the rim or lower its chance. WITH reinforces a hit, ANSWER uses the next clear subdivision, AVOID leaves its place empty and AUTO returns to the kit. Drag RESPONSE down to reduce the influence.
- **Read the kit.** **TRACKS** has two banks of eight. SOURCE STEPS shows the first 16 steps before chance. LAST BAR PLAYED marks positions the sequencer played, folded to 16 columns. Tap M to mute, a name to select, or the right edge to change track chance. A grid tap edits a programmed step or cycles a generator pin.
- **Shape a phrase.** On **JAM**, tap BODY, ANSWER, BREAK or FILL under each of the four bars. Try BODY, BODY, ANSWER, FILL. The phrase plays on REACT and EVOLVE. Editing a shape on FIXED switches to REACT. An older project keeps its phrase silent on REACT until you tap a shape. BALANCE changes density and roll intensity on the selected generator.
- **Perform and return.** Start playback. On **JAM**, hold a key or use LATCH. Strip Back leaves the kick, the backbeat and an offbeat hat. Lay Back keeps the kick in place and drops the other generated parts behind it. In Trade Hits the closed hat keeps time while the other parts answer the kick and snare. Turnaround runs into the next bar at the end of every bar. The strip adds temporary rolls. **FILL** queues one bar that builds through its second half, with generated kick and snare joining in. **CATCH BAR** loops the last completed bar of sequencer onsets, including chance results, timing and roll counts. Sounds, locks and mutes remain live. **RELEASE BAR** returns to the running pattern. Stop or change pattern to clear the hold. This is temporary and does not sample the audio.

**Editor reference**

Stock has no rhythm generator. GENERATE builds a rhythm for one track from three layers: a cell that says where the hits fall, a part that picks a version of it, and a clock that keeps moving it. A route then decides how that rhythm meets the steps you programmed. It all plays live, so your pattern only changes when you tap WRITE STEPS. Try the single-track editor in the web manual to see how the controls interact.

- **The cell.** EUCLID spreads HITS over LENGTH as evenly as the pair allows, and the first hit always lands on step 1: five in 16 gives steps 1, 5, 8, 11 and 14. LENGTH 0 reads LOOP and follows the track's own loop. ROTATE turns the cell; tap or drag the ring to turn it by hand. A cell shorter than the loop simply repeats.
- **RHYTHM.** 84 named rhythms. Tap LIBRARY for eight pages: BASICS, AFRICA, CARIBBEAN, SOUTH AMERICA, MIDDLE EAST, EUROPE, SOUTH ASIA and EAST ASIA. Knob 1 runs through all of them. A rhythm has a fixed hit count and length, and many do not count in sixteen: BEMBE has 12 steps, RUCHENITSA 7, AKSAK 9 and JHAPTAL 10. Set the pattern or the track's loop to a multiple to hear it go round whole. RANDOM gives every step a chance of HITS in LENGTH, drawn again on every pass.
- **Four parts.** BODY is the cell. ECHO is the same cell half a cycle later. GHOST plays BODY's rests, and stays silent when BODY is empty or full. HALF keeps the downbeat with half the hits: for EUCLID a cell of half the hits, for a rhythm or RANDOM every other BODY hit, starting with the first.
- **Route.** PLAY makes the cell the rhythm, and a programmed step that lands on a hit lends that hit its sound and locks. GATE plays your steps only where the cell hits, so an empty pattern stays quiet. ADD keeps every step you programmed and lets the cell fill the gaps. Tap the route on screen.
- **Will it repeat?** A green loop icon in the top bar means the same steps play each pass. A color-shifting die means the steps themselves can change. Timing, accents and rolls can vary in either case. RANDOM can still redraw its hits on FIXED and REACT. A fixed seed repeats a whole take from PLAY, including its changes between loops.
- **FIXED and REACT.** On MOTION, both keep the rhythm. REACT also answers the kit. Knob 5 fades in accents and timing together. The first step of each cell stays on time. The pulse moves slightly, and the notes between beats move by up to 1/8 of a track step. Twelve-step cells group the accents in threes. Other cells group them in fours. Programmed notes keep their velocity, and ADD keeps their timing. VEL shows the preview velocity range. EARLY and LATE show the largest moves the generator adds as percentages of one step.
- **Clock.** Knob 6 sets RATE from 1/16 to 4 BARS. SMOOTH softens changes between samples. DISTURB mixes in a second random value. Tap the CLOCK key on MOTION to switch to FREE, then turn knob 6 to set 0.05–20 Hz.
- **EVOLVE.** WOGGLE moves the hits. HITS, ROTATE and VEL start connected. At WOGGLE 100 and full depth they can change the hit count by a quarter of the cell, turn the rhythm by half its length and span 40–127 velocity. WOGGLE sets the overall amount and each depth scales its own. Fixed rhythms show PRESET COUNT.
- **Destinations.** Tap HITS, ROTATE and VEL beside the scope to choose any mix, and drag each one's bar for its depth. ROTATE turns the whole cell under the playhead. HITS changes the hit count. VEL shapes velocity accents on generated notes: at WOGGLE 100 and full depth the range is 40–127. WOGGLE sets the overall amount for every destination, and each depth scales its own. Tap the INPUT key to feed them the WOGGLED value (unstepped: SMOOTH and DISTURB shape it) or the STEPPED value, which holds for each RATE. All three start connected. Under ADD your programmed steps keep their own timing and velocity.
- **DRIFT.** On MOTION, knob 4 moves every playing step by up to half a step at 100%, even a programmed note or the first step. This adds to the WOGGLE timing and works at WOGGLE 0. DRIFT follows a separate wave that overshoots each new value and settles at a speed set by SMOOTH. Changing INPUT leaves it alone. Repeats follow the note.
- **KIT.** Enable GENERATE on the tracks you want. Open the KIT tab and tap LINK ACTIVE GEN. AUTO reads the sample name and chooses a part. Try BD, SD, CH and OH for kick, snare, closed hat and open hat. Try BODY with REACT. Program a snare on another track and leave GENERATE off there. Lower its probability or mute it while playing. A linked clap can catch a missing backbeat. Closed hats cover missing open hats. When a programmed hit takes their place, percussion, shakers and toms can rest or play a quieter note nearby. The die shows when another part can vary the rhythm. The preview shows one pass before live step modulation. On the KIT tab, knob 1 selects KIT ROLE. Choose a role for an unfamiliar name. OFF removes the role from this track. UNLINK ALL removes all roles in the scene in one undoable edit.
- **DRUM MACHINE.** One PLUGIN or EXTERNAL MIDI track plays the whole kit, each drum on a note of its own. On a Foundry track, or an EXTERNAL MIDI track that drives a drum machine, open KIT and tap DRUM MACHINE. AUTO finds the notes by the names of the plug-in's pads. An EXTERNAL MIDI track gets the General MIDI drum notes. The eight tiles show every drum's note and steps. Tap one to select it, and to hear it while the pattern is stopped. The wheel, the steps and knob 1 are then that drum's. Change its NOTE, or tap KICK ON to rest it. PERC can play a rhythm you pick on RHYTHM. A tap on a step adds or removes the drum's note. ADD and MY PARTS play your notes with the kit, PLAY replaces them, and GATE plays only the drums that fall on your steps. TRANSPOSE moves your own notes and never the kit. KIT STYLE, KIT SEED, MORPH, FILL and the JAM keys work on it as they do on eight tracks. WRITE STEPS writes every drum into the pattern as notes. FIXED STEPS and LISTEN TO are for tracks with one drum. SAMPLE, THRU and AS-1 tracks have no DRUM MACHINE key.
- **KIT STYLE.** On BEAT, or knob 6 on FEEL and JAM. One choice for the whole kit. HATS keeps the kick and the backbeat tight while an open hat answers in the closed hat's gaps. ORIGINAL is the plain generator, with GROOVE out of it. DRIVE is straight, four on the floor. SHUFFLE swings. LAZY sits behind the beat. HALF TIME puts the backbeat on three. CLAVE builds the kit around the named rhythm one of its tracks plays: on BEAT 1 the kick picks up its strokes and the claps, open hats, percussion and toms stay out of its way. It has to be a rhythm of sixteen steps. Without one the snare plays SON. The other beats bring a rhythm of their own and leave room for yours. NEW JACK swings hard in triplets, with a clap on the snare. TRAIN rolls in two on soft snare strokes with accents. BOOGALOO has a Latin kick and bell. FUNK plays one drum at a time, with ghost strokes all around the backbeat. ELECTRO is a drum machine for breakers, dead on the grid, with a broken kick, a clap on the snare and a cowbell. Any style but ORIGINAL brings GROOVE to 50% and FUNKY ROLL to 25%.
- **GROOVE.** Sets how much of the style you hear: accents, late notes between the beats and, from 30%, soft ghost strokes. ACTIVITY thins the ghosts. Step 1 stays on time. From GROOVE 40% the kit thinks in four bars: it holds its bar and leans into the turn at the end of the fourth. BEAT 1 of DRIVE and CLAVE, and a few other beats, also answer in the second. FIXED repeats one bar. A named rhythm keeps all its strokes, with accents that follow its long and short gaps. From 70% hats, percussion and toms add a soft stroke at the end of its longer gaps. A track you have not used GENERATE on takes the style and amounts of the kit already playing. Older projects load it at 0.
- **MORPH.** The kit changes hands in one order, a step at a time, so the beat holds at every setting. 0 is exactly BEAT A and 100 exactly BEAT B. Moving it by hand takes over from AUTO MORPH.
- **MY PARTS.** Claps move onto your backbeat, the kick leaves it (DRIVE keeps its four), hats and shakers share the steps, and percussion and toms answer in the gaps. Tracks with GENERATE off are heard as well. A track with a loop that does not fit the bar plays on, but the kit does not lean on it. GROOVE can add soft strokes around them and a turn at the end of every fourth bar. Turn GEN off on that track to keep it bare. MORPH hands a written track over to BEAT B a step at a time, and back. The first style you give a kit turns MY PARTS on. Older projects load it off.
- **Funk backbeat.** Link a kick, snare and closed hat on their suggested beats. Choose REACT, set WOGGLE near 70 and try ACTIVITY 75 on the snare. Listen for a ghost just after beat two and another just before four. Turn ACTIVITY down to 50 for the two backbeats alone. With the same seed, the drums still choose different gaps.
- **Swing ride.** Assign a ride sample to CLOSED HAT. Set its track loop to 12 steps at 1/8T. While linked, choose EUCLID on RHYTHM, set LENGTH to 12 and HITS to 4, then choose BODY. Set ACTIVITY to 76 for a skip after beats two and four. WOGGLE on REACT brings out the accents. Leave FUNKY ROLL at zero to hear the six strokes on their own.
- **FUNKY ROLL.** With GROOVE up, rolls go where a drummer would put them: hats into the backbeat, percussion and toms in reply, and snares on their ghost strokes only. They build into the next beat or die away after a hit. Every roll keeps strict time, and one that builds lands on the next step. SHUFFLE, NEW JACK and TRAIN roll in triplets. HATS, LAZY and ELECTRO keep to even strokes, and the other styles may gallop or drag. The kick and the open hat stay single. Turn it up for more places over the four-bar phrase, then for longer rolls. With GROOVE at 0, start at 25% for quiet doubles. From 40% listen for a soft middle stroke and a stronger pickup. From 75% a four-stroke run can lead into the next phrase. The first pulse stays clear on multi-step cells. Rolls follow a four-bar phrase in 4/4. On a busy line, listen for a gap on beat three, then beat one of the next bar. Doubles play closer together around other drums and can stretch toward a triplet in the clear. FILL shares the last beat across the linked parts. A linked kit hears other tracks wherever their steps line up, even across different rates and loop lengths. Without a kit, rolls use tracks with the same rate and length. At each roll, the sequencer checks nearby generated and programmed hits against mutes, solos, step conditions and track or step probability. A skipped hit leaves space for the roll. Muting the rolling track cuts off pending roll taps. It leaves space around accents and shortens rolls on late swung steps. Tap 0 to 100 on FEEL for 25% steps. It works even at WOGGLE 0. Only notes the generator adds can roll, so GATE adds none. Programmed counts and speed locks take priority. LEGACY keeps an older project's BURST sound until the first edit. Undo restores it.
- **SEED.** At LINK (0), every linked track shares one random stream, drawn again on every PLAY and in every session, so two RANDOM tracks at LINK with the same settings hit together. SEED 1 to 16 gives a track its own stream, which plays the same from every PLAY, after a reload and in RENDER AUDIO. Tap minus and plus beside SEED on MOTION, or turn it with SHIFT on knob 5 (knob 6 on BEAT and, with a KIT STYLE, on FEEL and JAM).
- **WRITE STEPS.** Writes the current cycle into the played loop as one undo step, and shows the range and how many notes it adds (+) and clears (−) before you tap. New notes become FULL triggers, steps the route silences lose their locks, and generated rolls save the count, speed and individual stroke accents in RETRIGGER locks where no manual setting takes priority. Editing the printed speed by hand returns the step to even repeats. GROOVE and DRIFT are written into OFFSET to the nearest 1/48 of a sixteenth within its range, then DRIFT resets to zero. GROOVE stays on and leaves written steps as they are. On FIXED and REACT, WOGGLE also resets so the timing only applies once. Turn GENERATE off to hear the written steps alone. With GENERATE off, the strip reads PREVIEW and WRITE STEPS stays unavailable until you turn it on.

**Try it · Two parts that fit together**

1. On a drum track's TRACK MENU tap <kbd>GENERATE</kbd>, or press <kbd>SHIFT</kbd> + strip <kbd>HOLD</kbd> from any screen.
2. On RHYTHM choose SON. Leave PART on BODY, tap GEN OFF to enable the track and press <kbd>PLAY</kbd>.
3. On MOTION tap REACT. Set knob 5 to 45 and knob 6 to 1/4. Hold <kbd>SHIFT</kbd> and set knob 5 to SEED 01 to repeat the take.
4. On a second percussion track, choose SON and GHOST. Give it the same clock and seed. It answers in the gaps. Open FEEL and try FUNKY ROLL at 45% on knob 2 of the GHOST track.
5. Like a bar? Tap WRITE STEPS, then tap GEN ON to turn GENERATE off and hear what you wrote. CLEAR on MOTION takes WOGGLE, DRIFT and FUNKY ROLL off in one undo step.

**RHYTHM's knobs**

| Knob | Turn | With SHIFT |
| --- | --- | --- |
| 1 | CELL | PART |
| 2 | HITS | FUNKY ROLL |
| 3 | LENGTH | ACTIVITY |
| 4 | ROTATE | ROUTE |
| 5 | WOGGLE | SEED |
| 6 | RATE / FREE RATE | CLOCK |

Knobs 5 and 6 are the same on every tab but three. FEEL and JAM have MORPH, once a style is on, and KIT STYLE there. BEAT has KIT STYLE, BEAT, MORPH TO, MORPH, AUTO MORPH and MY PARTS, with GROOVE, FUNKY ROLL, MAX COUNT, ACTIVITY, POCKET and SEED on SHIFT. MOTION puts SMOOTH, DISTURB, INPUT and DRIFT on knobs 1 to 4, with the three depths and FUNKY ROLL on SHIFT. FEEL and JAM have GROOVE, FUNKY ROLL, ACTIVITY and POCKET, and TRACKS has CELL in place of GROOVE, with ROTATE, MAX COUNT, RESPONSE and DRIFT on SHIFT. KIT starts with KIT ROLE and moves CELL to SHIFT. A named rhythm has its own count and length, so HITS and LENGTH rest.

**Also new**

- **POLYMETER rates.** A track's own rate runs from 1/32 to 1/4, with triplets.
- **CONDITION.** Choose 1ST for the first pass after pressing PLAY or starting a new pattern, !1ST for later passes, or A:B for pass A of every B passes (2–8). ALWAYS lets a step ignore the track condition. A short track loop still counts passes of the whole pattern.
- **STEP PROBABILITY.** From 0 to 100% for each step, plus a default for the track. TRACK MENU shows the track's default as PROB on the SEQUENCE card. Focus the card and turn knob 6 to change it. Hold a step and knob 6 sets that step's chance on any card, with the CONDITIONs from 1ST to 8:8 after 100%. A step that loses its roll plays nothing. RENDER AUDIO rolls the same way on every render, so stems match the mix.
- **ARRANGER in 0.0.8-fix2.** Copy a song row and tap PASTE on another row. CANCEL is selected first. INSERT adds the copy before that row. OVERWRITE changes its scene, pattern, repeats and BPM. The patterns stay intact. Paste at END OF ARRANGEMENT to append. A full song still allows OVERWRITE. In SCENE MANAGER, PASTE also asks before replacing a scene or pattern. One undo restores its contents.
- **PATTERN CHAIN.** Press PATTERN, then hold down the pattern keys you want. Since 0.0.8, those patterns play from left to right and loop, and UTILITY › PLAYBACK › SEQUENCE › CHAIN ORDER at ORDER HELD plays them in the order you pressed them. In 0.0.7, hold one key and press another: those two and the patterns between them loop.
- **FOLLOW ACTIONS.** After COUNT plays, and with CHANCE, a scene, pattern or track moves on: NEXT, PREV, FIRST, LAST, RANDOM, OTHER or GOTO. Scenes and patterns can also STOP.
- **Lock end modes.** Hold a step and tap its locked mixer or insert knob column. STEP returns to the normal value at the next step without that lock. LATCH holds until another lock for the same control, a pattern or scene change, or a transport start or stop. Insert knobs cycle through STEP, LATCH and RING. RING returns the live input to its normal settings while the tail keeps the locked settings.
- **Longer on demand.** Raising LENGTH fills the new space by repeating the pattern's steps and their locks.
- **Four bars, if you prefer.** UTILITY › PLAYBACK › SEQUENCE › BAR MODE at 4 BARS plays and shows up to four bars. With SEQUENCE FOLLOW at AUTO, the edit bar stays where you select it in 4 BARS and follows playback in 8 BARS. Bars 5 to 8 stay saved.
- **GENERATE: a rhythm generator for every track.** Tap GENERATE on TRACK MENU (a THRU track has no card), or beside STEP or ROLL on SEQUENCE, tap the knob strip tab, or press SHIFT + strip HOLD. GENERATE starts off, with a preview of four hits in 16 steps. Tap GEN OFF or the centre of the wheel to hear it. STEP returns to SEQUENCE, and BACK to the screen you opened GENERATE from. *GENERATE, in depth* above covers the rest.
- **SEED.** SHIFT + knob 5 sets SEED, or SHIFT + knob 6 on BEAT and, with a KIT STYLE, on FEEL and JAM. At LINK (0) the tracks share one random stream, drawn again on every PLAY. SEED 1 to 16 gives the track its own stream, which plays the same from every PLAY, after a reload and in RENDER AUDIO.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 04: Build the rack

> Stack more than two effects on one track.

<img src="img/device-rack.svg" alt="Stock shows two effect slots, FX1 and FX2. DriftOS shows a rack of six device places: two devices swap places, one is bypassed, and the sixth place offers ADD." width="100%">

*Illustration.* The Device Rack takes the place of the insert cards on TRACK MENU.

| Stock | DriftOS |
| --- | --- |
| Two insert effects on SAMPLE and THRU tracks, FX1 and FX2. | Up to six devices on a SAMPLE, THRU or PLUGIN track, or on an External Synth’s audio input. Reorder them by dragging. Each device keeps its step locks, motion and modulation when it moves. |

**Try it.** On TRACK MENU, tap a device to edit it or drag its grip to move it. Or turn the selector onto the chain: each device it stops on puts its settings on the six knobs, and a push opens it. Tap <kbd>+ ADD</kbd> to choose an effect. To bypass a device, tap <kbd>BYPASS</kbd> at the top of the screen, then tap the device. Tap <kbd>BYPASS</kbd> again to return to editing.

In the rack editor, tap a <kbd>MOVE</kbd> key to move the selected device along its chain. The dot at a device's right end turns BYPASS on or off. Since 0.0.8, you can also drag a device along its row by the rest of its tile, or hold <kbd>SHIFT</kbd> and turn the selector. On DYNAMIC EQ, move the selector to the device row first. SEND and MASTER devices move the same way since 0.0.8.

<img src="img/shot-track-menu.webp" alt="TRACK MENU for a sample track holding a drum break. DEVICE CHAIN shows four of six slots in use. TAPE ECHO, LO-FI, PLATE REVERB and LIMITER each have a grip at the top left. LO-FI is dimmed with an amber outline." width="100%">

*Screenshot.* The DEVICE CHAIN on TRACK MENU. The dimmed name and amber outline show that LO-FI is bypassed.

### Nineteen more effects

Tap + ADD and open NEW. Start with the EQs at the top or browse the remaining effects in alphabetical order.

<img src="img/fx-wall.svg" alt="A wall of nineteen effect icons that light in a wave: Channel EQ, Dynamic EQ, Transient, Tape Echo, Limiter, Ring Mod, Tremolo, Auto Pan, Auto Wah, Param EQ, Plate Reverb, Stereo Imager, Freq Shifter, Resonator, Ping Pong Delay, Vintage Pitch, Reverse Reverb, Trance Gate and Analog Filter Ctrl." width="100%">

*Illustration.* The nineteen effects in NEW.

<img src="img/shot-select-fx-groups.webp" alt="The SELECT FX window for device 3 of track 1. Three cards read STOCK, 11 EFFECTS; NEW, 19 EFFECTS, ticked because the device holds one of them; and PLUGIN, NO PLUG-INS, because this test has none installed." width="100%">

*Screenshot.* SELECT FX opens on its three groups. Open NEW for the extra effects.

<img src="img/shot-select-fx.webp" alt="The NEW group of SELECT FX, page 1 of 2: NONE, CHANNEL EQ, DYNAMIC EQ, PARAM EQ, ANALOG FILTER CTRL, AUTO PAN, AUTO WAH, FREQ SHIFTER, LIMITER, PING PONG DELAY, PLATE REVERB, which is ticked, RESONATOR, REVERSE REVERB, RING MOD and STEREO IMAGER. BACK and the page arrows sit at the foot." width="100%">

*Screenshot.* The first page of NEW. The EQs come first and the rest follow in alphabetical order.

<img src="img/shot-device-chain.webp" alt="The DEVICE CHAIN editor for track 1. A row of buttons reads TRACK, SEND, MASTER, MOVE left, MOVE right, FX and DEL. The chain reads 1 TAPE ECHO, 2 LO-FI, 3 PLATE REVERB, 4 LIMITER, then + ADD. TAPE ECHO is selected. Below a SYNC button, a graph shows its echoes fading. Six drawn knobs sit under the graph, above six readouts: DIV 1/8D, FEEDBACK 44, TONE 60, DRIVE 30, FLUTTER 30 and MIX RATIO 30 %." width="100%">

*Screenshot.* The rack editor with TAPE ECHO selected. TRACK, SEND and MASTER switch between the racks, and + ADD follows the last device. In SP-16 CLASSIC the six knobs are drawn above their readouts.

**Also new**

- **DYNAMIC EQ.** Try PRESETS › De-ess on a vocal. Select band 4 and lower THRESH until the meter crosses the marker on loud syllables. Turn B4 RANGE toward zero for a gentler cut. Hold SHIFT for attack, release, mode and shape. See the [Dynamic EQ guide](../dynamic-eq.md) for the lock assignments.
- **TRANCE GATE.** Drag across the grid to set step levels. Tap the numbers to clear steps. Try Classic Sixteenths for a tight pulse, Stereo Switch for alternating channels or Sidechain Swell for a dip on every beat. For deeper accents, load Wide Pulse. Switch MODE to SOFT GATE to bring up the quieter steps.
- **REVERSE REVERB.** Its reflections swell up to the set TIME, 80 to 1200 ms after the sound, then stop, like a reverb played backwards. Knobs: TIME, SHAPE, TONE, WIDTH and MIX RATIO.
- **SELECT FX in three groups.** STOCK holds the eleven recreations of the SP-16's own effects, NEW holds the nineteen DriftOS adds (eighteen on SEND and MASTER, where ANALOG FILTER CTRL is not available), and PLUGIN opens the effect plug-in picker. Each card says how many it holds.
- **Two more for XY FX.** FREQ SHIFTER and RESONATOR are also in XY FX.
- **Echo the generators.** SYNTH SWEEP and NOISE SWEEP each have an ECHO switch. Only the generator repeats, every half beat at the tempo of the gesture. Short taps ring out after you lift. Both switches start off and save separately.
- **Throw the XY point.** Turn on MARBLE in XY FX and flick the pad. Touch again to catch it. Tap GRAVITY, or highlight it and press the selector, to cycle OFF → ON → ZERO → OFF. ON bends the throw downwards or drops the point from rest. ZERO keeps a flick bouncing at constant speed without HOLD. In OFF or ON the throw slows and fades over RELEASE unless you enabled HOLD before throwing. Switch HOLD off to start the fade. MARBLE temporarily uses 1.50 s at the 10 ms minimum. Turning MARBLE off resets GRAVITY. Since 0.0.8, a throw with HOLD on keeps rolling when you change the effect.
- **XY FX on chosen tracks.** In XY FX › TRACKS, tap pads to put a group of tracks through the effect, then press DONE. LIMIT, ON by default, keeps the effect's wet signal under −0.3 dBFS.
- **ANALOG FILTER CTRL.** Puts the SP-16's analog filter on a track's LFO and step locks: HP CUTOFF, DRIVE and ACTIVE.
- **Kill the delay's input.** Since 0.0.8, tap KILL INPUT on DELAY to stop feeding it while the repeats ring out. Tap again to let sound in, or hold it to cut only while you press. Raise FEEDBACK for a longer tail.
- **Drag the filter.** Since 0.0.8, drag the line on MULTI MODE FILTER's graph left or right for CUT OFF and up or down for RESONANCE. On a track, hold steps while you drag to lock both.
- **An XY pad for plug-ins.** On a plug-in device, XY PAD opens a touch pad. Assign one control to X and one to Y.
- **Reset or bypass.** Hold SHIFT and tap an editable knob or readout to restore the displayed parameter’s default. Dragging still edits the value. Since 0.0.8, a small slip of the finger still counts as a tap. In TRACK MENU, hold SHIFT and tap a device to toggle bypass.
- **Edit a bus from MIXER.** Tap the SEND or MASTER FX row to open its DEVICE CHAIN. SEND has four slots and a send fader. MASTER has six slots. A label like REVERB +1 means one more device is in use. BACK returns to MIXER.
- **Save a master level per scene.** Turn on UTILITY › AUDIO › MASTER LEVEL PER SCENE and adjust MASTER in MIXER for each scene. A scene uses the project level until you give it its own. Turning the setting off restores the shared project level and keeps your scene levels for later.
- **ADD EFFECT or ADD PLUG-IN.** In the rack editor an empty device offers ADD EFFECT and, where the track can take one, ADD PLUG-IN.
- **Touch controls for STOCK effects.** Drag the graph left or right for X and up or down for Y. The arrows above the encoder readouts show which two controls move. On DELAY, tap TONE. Drag the dot sideways for high cut, or swipe the DRY and WET bars vertically for mix. On COMPRESSOR, tap TIMING and drag A or R sideways to adjust attack or release on its own. On LO-FI, drag left on CRUSH for wider steps and down for fewer levels. The faint line shows the original test wave. Tap FILTER for cutoff and resonance. Turn a hardware knob or swipe one readout vertically for individual edits. On MULTI MODE FILTER and 2 BAND EQ you can grab the points directly. On 2 BAND EQ the Q slider follows the last band you tapped or grabbed. Slide it sideways to adjust Q without moving the band. The B1 and B2 menus select the filter types.

### Check pitch and frequency

- **Compare two signals.** Tap the MASTER meter on HOME or MIXER. Hold SHIFT and turn knob 5 (METER) to choose the signal. Tap PHASE for STEREO IMAGE. Since 0.0.8, the small OSCILLOSCOPE panel shows the wave of that signal. Tap it to open OSCILLOSCOPE. Tap STEREO FIELD to switch the large panel to GONIOMETER and tap again to go back. In 0.0.7, tap the vectorscope to open OSCILLOSCOPE. Choose INPUT 1 and INPUT 2 and turn VIEW to PHASE to compare them. For oscilloscope art, set INPUT 2 to OFF and turn VIEW one more click to XY. The left channel moves the beam horizontally and the right channel moves it vertically. Both axes share one gain. Tap FLIP X to mirror the picture left to right or FLIP Y to turn upside-down artwork upright. You can also hold SHIFT and turn knob 1 for X or knob 2 for Y. Both settings start off, work during HOLD and stay saved for XY. They leave the audio and PHASE readings unchanged. Turn knob 4 (TRAIL) from 80 ms to 40 or 20 ms for less afterglow. Since 0.0.8, it also has 1 FRAME (one screen refresh, about 17 ms). Tap the picture to freeze or resume it.
- **Tune a sample or instrument.** Open the MASTER meter on HOME or MIXER and tap TUNER. Turn knob 1 (METER) to choose MAIN OUT, DRIFTNET, a track or EXT IN 1-2. Play one note at a time. Set CHANNEL to isolate the left or right input if needed. A4 defaults to 440 Hz and adjusts from 400 to 480 Hz. Reduce SPAN for a closer look around zero. Knob 6 (LOCK) sets how close to the target the note must be to turn green. Choose 0.1 to 5 cents. The default is 1 cent. The trace below shows recent pitch drift.
- **Fine-tune with the strobe.** Tap STROBE or turn VIEW on knob 5. The stripes move left when flat and right when sharp. Adjust the pitch until they stand still. You can still see fine drift inside the green zone. Tap NEEDLE to return.
- **Inspect a mix.** Tap SPECTRUM for a logarithmic view from 20 Hz to 20 kHz. The top row shows the strongest peak. Drag across the plot to read a frequency band, its nearest note and its level in dBFS. Turn knob 6 (CURSOR) to step one band at a time. Tap PEAK to follow the loudest frequency again without erasing the peak trace. STEREO averages channel power, so opposite polarities stay visible. RANGE sets the depth of the plot. PEAK HOLD sets how long the upper trace stays.
- **Freeze a reading.** Tap HOLD on TUNER or SPECTRUM and switch between them to inspect the same audio. RESUME starts a fresh reading. CLEAR erases the pitch trace or clears the spectrum peaks and returns the cursor to the strongest peak.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 05: Add instruments

> Play a synth instead of a sample.

<img src="img/plugins.svg" alt="Anvil, Kerf, Machine, Reverie and Slink slide into a PLUGIN track. Cortex Filter slides into a PLUGIN FX slot." width="100%">

*Illustration.* The six plug-ins on the 0.0.6-alpha stick. Cortex Filter goes in an effect slot. The other five go on PLUGIN tracks.

| Stock | DriftOS |
| --- | --- |
| No plug-ins. | Hosts CLAP and LV2 plug-ins. Instruments go on PLUGIN tracks. Effects go in a track's rack and in Send and Master slots. |

**Try it**

1. Set a track's type to <kbd>PLUGIN</kbd>.
2. In TRACK MENU, use <kbd>SELECT PLUGIN</kbd>, then open the <kbd>PLUGIN</kbd> card. Use <kbd>SET SCALE</kbd> to adjust the pad range. Lower ROOT NOTE by 12 for one octave down.
3. For an effect, choose ADD PLUG-IN in the rack editor, or the <kbd>PLUGIN</kbd> group in SELECT FX.

<img src="img/shot-track-type.webp" alt="The TRACK TYPE list open over TRACK MENU. It offers SAMPLE, THRU, MIDI, EXTERNAL SYNTH and PLUGIN. SAMPLE is ticked." width="100%">

*Screenshot.* The TRACK TYPE list in 0.0.7, with EXTERNAL SYNTH and PLUGIN after the three types DriftOS shares with stock. Since 0.0.8, EXTERNAL MIDI replaces MIDI and EXTERNAL SYNTH.

**Plug-ins on the stick**

Since 0.0.8, put **Cirrus** in a track effect slot to capture a loop, or load it on a **PLUGIN** track to play its waves with the pads. Load **Late Night FM** on a **PLUGIN** track and play 1991 Bass. Turn Bite to change the attack. In **Necronomicon**, load Polyrhythm Bass and press PLAY. Tap the jewels under a wheel to send its rhythm to the upper or lower sequencer. PRO1 starts in mono. Use Voice → Voices to play chords with up to four notes. In **Psychic**, press PLAY and tap DRAW. Drag across lane A to change the melody, then tap FLOW to see what each lane controls. Put **re:encode** in the effect slot of a drum track, turn the selector to go through its programs, then tap DICE for another cut. In a track effect slot, open **Smooth Drive**, tap Tube or Tape and drag across the curve to set Drive. For echoes that rise or fall with each repeat, put **Spirals** in a track effect slot. Drag across the large pad to set Delay and up or down to set Shift. The updated **0.0.7 stick** includes the other fourteen plug-ins. Early 0.0.7 downloads have thirteen, without Mist. **0.0.6-alpha** includes Anvil, Cortex Filter, Kerf, Machine, Reverie and Slink. `PLUGINS.txt` has the exact versions. It comes with the manuals in the separate `-docs.zip` on the release page (up to 0.0.7 it is on the stick, in `driftos-data/driftos-docs/`). The [release table](https://github.com/hdslave/DriftOS#install-clap-plug-ins) links to individual downloads.

| Plug-in | What it is |
| --- | --- |
| **Anvil** | Percussion synth |
| **Cirrus** | Granular effect and playable instrument (new in 0.0.8) |
| **Cortex Filter** | Stereo filter effect |
| **Echelon** | Synth and sequencer |
| **Fonic** | Monophonic drum synth |
| **Foundry** | 16-voice 808/909/606 drum machine |
| **Kerf** | Monophonic subtractive synth |
| **Late Night FM** | Eight-voice, four-operator FM synth (new in 0.0.8) |
| **Machine** | 18-engine synthesizer and drum kit |
| **Mist** | Eight-voice Super Saw synth |
| **MoonBass** | Analog-style kick synth |
| **Mystik** | Hand percussion synth |
| **Necronomicon** | Subharmonic synth with two four-step sequencers (new in 0.0.8) |
| **Nexus** | Macro oscillator synth |
| **Palette** | SoundFont and SFZ instrument with six built-in Studies (new in 0.0.8-fix1) |
| **PRO1** | Mono synth with up to four voices (new in 0.0.8) |
| **Psychic** | Generative synth with two eight-step sequencers (new in 0.0.8) |
| **re-encode** | Rhythmic echo and beat cutter (new in 0.0.8) |
| **Reverie** | Pad and chord synth |
| **Slink** | Acid bass synth and step sequencer |
| **Smooth Drive** | Stereo Tube and Tape saturation (new in 0.0.8) |
| **Spirals** | Frequency-shifting echo (new in 0.0.8) |
| **Zilla** | Vocal harmony instrument and vocoder effect |

- **Knobs just work.** A plug-in's parameters land on the six encoders. Some plug-ins also draw their own touch panel.
- **Your last two knobs on HOME.** On a PLUGIN track, HOME knobs 5 and 6 follow the last two plug-in parameters you changed. Tap one to keep it there. Tap it again to let it follow your edits. The project saves your choice.
- **Presets travel.** SAVE PRESET stores the sound under USER for that plug-in, ready in every project on the stick.
- **Notes like a MIDI track.** Open the NOTE card to set the root, length and first three intervals. Open [Chord Mode](#chord-mode) for up to eight notes and a strum. How many sound at once depends on the instrument.
- **PLUGIN velocity.** VELOCITY starts ON. Open the NOTE card and turn knob 2, or turn knob 4 on HOME, to switch it OFF for full velocity before MIDI FX. REC keeps your dynamics either way.
- **Play it from a keyboard.** Enable the keyboard's input in MIDI PORTS and give it the INSTRUMENT role under CONTROLLERS. In UTILITY › MIDI › PROJECT SETTING (MIDI IN), keep NOTE/CC at ENABLE and set the track's CHANNEL MAPPING to the keyboard's channel.
- **Play an instrument with live audio.** Instruments that support it receive LINE IN on a PLUGIN track. Choose the input channel in the instrument. Other instruments ignore it.
- **Strip PITCH on plug-ins.** The touch strip's PITCH bends PLUGIN tracks too, over ±2 semitones. PITCH MODE in UTILITY › PADS & STRIP chooses BIPOLAR or UP.
- **Add your own.** Put an SP-16-compatible CLAP plug-in (32-bit ARM Linux, armel), or a whole `.lv2` bundle built for the unit, in `Plugins/` at the root of the stick.
- **What each one is, and its version.** Since 0.0.8, SELECT PLUGIN and SELECT EFFECT PLUGIN say in a few words what each plug-in is and show the version it reports. A long description scrolls while its row is selected. 0.0.7 lists only the name, the maker and, for effects, the format.
- **A DSP budget.** On the SP-16, new assignments are checked against the DSP budget and the active plug-in limit. The defaults are 80% audio load and eight active plug-ins.

### Freeze an instrument

Use **FREEZE** on a PLUGIN track to play its patterns as audio and free the instrument slot. Save a copy of the project first if you want to keep alternate settings.

1. Start with a pattern of plain notes. Enable the instrument and bypass its MIDI FX. To keep a generated part, use **WRITE STEPS** before switching GENERATE off.
2. Open **TRACK MENU** and tap **FREEZE** beside MUTE MODE. Wait for **Track frozen**. Play the pattern and try a change in DEVICE CHAIN or MIXER. Both still process the loop.
3. Tap **UNFREEZE** to edit the instrument or notes again. During ordinary playback the instrument takes over at the next pattern start.

**If DriftOS refuses to freeze**, check every pattern in the scene and the track’s choke group. Turn off GENERATE and track FOLLOW ACTIONS, clear custom POLYMETER loops and rates, and use CONDITION ALWAYS and PROBABILITY 100% on the affected steps. Keep the project’s `frozen/` folder with it. [More about FREEZE and missing files](../../README.md#freeze-a-plug-in-track)

### Paced CLAP loading

If loading an instrument or effect interrupts a playing pattern, try paced loading. DriftOS reads the CLAP file in the background and gives the playing scene and the queued scene priority. If the scene changes before a plug-in is ready, you may miss its first notes.

**Try it · Queue a scene**

1. On a computer, open or create `driftos.conf` at the root of the boot stick. Keep your other settings. Put **`plugin_load_pacing=1`** on its own line, save and safely eject the stick.
2. Relaunch DriftOS. Start a pattern, then queue a scene that uses a different plug-in. Listen at the change. If the first attack is missing, queue the scene earlier.
3. Warm-up works with or without pacing. To try it, set `plugin_warmup_blocks=4` and relaunch. DriftOS runs four silent blocks before the CLAP instrument or effect goes live. This can advance a plug-in’s internal sequencer or modulation.
4. To switch either option off, set its value to `0` and relaunch. Both start off. LV2 skips paced reads and warm-up.

- **Read rate.** `plugin_load_rate=8192` sets the default pace in KiB/s. A 1 MiB file gets about 125 ms. Set the rate to 0 to keep loading in the background without adding a delay.
- **Time limit.** `plugin_load_max_ms=2000` caps deliberate pacing at two seconds per file. Slow storage and plug-in initialization can take longer.
- **Scene changes.** With pacing on, DriftOS adds up to two new plug-ins per display frame in the current scene. Ready slots in the queued scene can all start together.
- **Scanning.** `plugin_scan` controls when DriftOS builds the plug-in list. Leave it alone to compare how quickly the same project loads its sounds.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 06: Bend the sample

> Turn one recording into a grain cloud, an oscillator or a drum kit. Then give a bar new slices with one press.

<img src="img/grain-wave.svg" alt="Left, coloured grains pop across a waveform. Right, a stack of single-cycle waves morphs from sine towards square while a highlight scans through the frames." width="100%">

*Illustration.* GRAIN and WAVE are two of the six TIME STRETCH modes.

| Stock | DriftOS |
| --- | --- |
| TIME STRETCH is OFF, RESAMPLE or MASTER TEMPO. Samples are WAV or AIFF. | Adds GRAIN for granular playback, WAVE for wavetable synthesis and TWO BAND for tempo-synced loops. Also loads FLAC and MP3. |

**Try TWO BAND.** On HOME, turn <kbd>TIME STRETCH</kbd> past WAVE to <kbd>TWO BAND</kbd>. Change the tempo on a loop with drums and bass. The two bands use different grain lengths and line up at each detected hit. Pitch can move up to an octave either way without changing the tempo. The project remembers this choice for the track.

In Drift or 2000 Sound Mode, you can also use TWO BAND for <kbd>MASTER TEMPO</kbd> tracks. Set <kbd>UTILITY</kbd> › <kbd>AUDIO</kbd> › <kbd>STRETCH ENGINE</kbd> to <kbd>TWO BAND</kbd>. The machine remembers that choice for playback and RENDER AUDIO. WSOLA is the default. In **SP16** Sound Mode, MASTER TEMPO uses its own algorithm. Select TWO BAND on the track itself to use it there.

**Try it.** Set a sample track's <kbd>TIME STRETCH</kbd> to <kbd>GRAIN</kbd> or <kbd>WAVE</kbd>. On PLAYBACK, hold <kbd>SHIFT</kbd> for that mode's six knobs.

<img src="img/shot-grain.webp" alt="The DriftOS PLAYBACK screen with SHIFT held on a track set to GRAIN. Under the waveform of a drum break, the six knobs read JITTER 0, SPEED 32, SIZE 40, DENSITY 80, SPRAY 0 and SPREAD 0." width="100%">
<img src="img/shot-wave-knobs.webp" alt="The knob row of the same screen on a track set to WAVE: POSITION 0, SCAN 0, FRAME SIZE AUTO, MORPH 127, DETUNE 0 and TONE 127." width="100%">

*Screenshots.* PLAYBACK with SHIFT held on a GRAIN track. The strip under it is the same knob row on a WAVE track, cut from a second screenshot.

### Record two mono takes at once

Use LIVE SAMPLING to record two instruments connected to the left and right sides of one stereo input. You can arm several tracks together when they share the same input pair.

1. Open **LIVE SAMPLING**. Use PLAY or TRACK pad mode and choose two empty SAMPLE tracks. Set **RETRO** to OFF and pick a **REC LENGTH**, for example 4 BEATS.
2. Use knob 1 to select track 12. Hold SHIFT and turn the same knob to set **SOURCE** to LINE IN L. Repeat for track 13 with LINE IN R. Check the meters before recording. Knob 6 turns INPUT MONITOR on if you want to hear the input. Each track remembers its input for this session.
3. Set UTILITY › PLAYBACK › SEQUENCE › PATTERN QUANTIZE to BAR. Return to LIVE SAMPLING and start playback. Hit both pads before the next bar line. Both tracks start recording there. Hit a pad again to finish just that take early: since 0.0.8 it ends on the next bar line, in 0.0.7 at once.
4. Tap a framed track or push the selector. Mono takes show one waveform and stereo takes show two. Use knob 4 (NUDGE) to move the loop within the recorded margin. Hold SHIFT for one frame per click. The pad and the saved project use the same window.
5. **SAVE**, **RENAME** and **UNLOAD** act on the selected track. Choose **SAVE ALL LIVE TAKES** in the waveform view to keep all pending live takes across scenes.

**Starting from stop.** Outside a count-in, a pad starts a forward recording immediately. Pressing REC instead arms the track until PLAY. Set COUNT IN to OFF, 1 BAR or 2 BARS on BPM/QUANTIZE beside LIVE QNT.

### Sample one track while the song plays

Since 0.0.8, record a single part to a pad, such as a vocoder you sing into, while every other track keeps playing. 0.0.7 has RESAMPLE, which records the whole mix.

1. Open **LIVE SAMPLING** and select an empty SAMPLE track with knob 1. Tap **SOURCE**, choose **ONE TRACK** and pick the track to record, for example TRACK 5 OUT. You can also hold SHIFT and turn knob 1 past RESAMPLE.
2. Set UTILITY › PLAYBACK › SEQUENCE › PATTERN QUANTIZE to BAR. Pick a **REC LENGTH**, or MANUAL to stop by hand.
3. Start playback and hit the empty pad. The take starts on the next bar line. Perform the part. Hit the pad again to finish. The tile blinks and the take ends on the next bar line.

You record the track after its FX and fader, without the other tracks or the SEND and MASTER FX. A muted track records silence, so keep it audible.

### Save a take or a selection

**SAMPLING/EDIT** draws the waveform as you record. With REC LENGTH in bars, it writes the tempo and actual duration beside the WAV. Keep the `.wav.dat` file with it.

**Leave it recording (new in 0.0.8).** Arm REC on track 4 and go anywhere: other tracks, pages or scenes. The take lands where you pressed REC. The top line shows **ARMED T04** or **REC T04**. Tap it to go back to the take, then press REC to stop. Once it is saved or discarded, BACK returns to the page and track you left. In 0.0.7, leaving SAMPLING/EDIT stops the take.

1. To keep a whole unsaved take, tap **SAVE CHANGES**. In **SAVE RECORDING**, keep the suggested name or name a new copy in `Recordings/`. If you leave the track first, choose **SAVE…**, **DISCARD** or **CANCEL**.
2. To keep just a loop, drag across the waveform and tap **LOOP** to audition it. For a known two-bar phrase, open **EDIT** and set **BAR** to 2. Or enter the original **BPM**. The project saves that tempo for this track. **AUTO BPM** clears the correction.
3. Use **PAD PLAYS SELECTION** to change what the pad plays without writing a file. To export the selection, choose **EDIT › SAVE SELECTION**. On an already saved sample, **SAVE CHANGES** opens this dialog too.
4. Choose **SAVE** to write the selection under `Saved/<project>/` in your samples and leave the pad alone. **SAVE & REPLACE** loads the new file on the pad.

**Changing projects (new in 0.0.8).** Every finished take is already a file in `Recordings/`. OPEN and CREATE NEW keep those files and drop only unsaved project changes, including which pad plays the take. A take that is armed or recording has to stop first, as it does before the exit to the menu. In 0.0.7, save or unload pending live takes first.

**Find a sample.** Hold SHIFT and push the selector on a file in BROWSE to mark a favorite. BROWSE BY lists favorites, recent loads, sound groups and matches for the project tempo and key. In SEARCH, tap 123 for the colon and try kind:loop bpm:117-123. Press BACK for the folder tree.

**Renaming later.** Connect the sticks containing projects that use the sound. In **BROWSE › SAMPLE ACTIONS › RENAME FILE**, review the links before tapping **APPLY**. DriftOS renames the tempo file too. Updating the open project clears its undo history. A stock project or recovery copy that uses the sample blocks the rename.

### Slice and chop

**Play a loop right away.** Load a new sample in BROWSE and press <kbd>SLICE</kbd>. Pads 1–16 play equal sections of the whole sample. Since 0.0.8, on HOME, hit a pad, then press a step key to put that slice on the step. A normal reload of the same sound keeps your edits. To reset the grid, turn knob 5 (**LOAD TO**) to **SLICES** and load it again.

BROWSE enables MASTER TEMPO for tempo-tagged loops and recognises full-file loop markers and the words LOOP, LOOPS or BPM in the file or folder name. For an untagged loop, loading with **LOAD TO** on **SLICES** also enables sync. DriftOS estimates the tempo from the length when no tempo data is available. Check BAR and BPM in SAMPLING if it guesses the wrong beat count. An existing stretch mode stays selected.

**From a file.** Open <kbd>CHOP</kbd> from FILES or BROWSE and choose how to cut. <kbd>CHOP IN PLACE ON TRACK</kbd> loads the original file and adds its slices to the chosen SAMPLE track. Since 0.0.8, the same row inside <kbd>EDIT SLICES</kbd> also takes the REVERSE, PITCH and GAIN (up to +12 dB) you set there. In 0.0.7 it refuses edited slices. All other edits need an export: use <kbd>EXPORT TO SAMPLES</kbd>, or <kbd>EXPORT ALL</kbd> in <kbd>EDIT SLICES</kbd>. Set <kbd>AFTER EXPORT</kbd> to <kbd>LOAD TO TRACK</kbd> to join the exports into one sliced sample on the chosen track, or <kbd>MAKE KIT</kbd> to assign the first sixteen exports to tracks 1 to 16, skipping tracks that are set to anything other than SAMPLE.

<img src="img/chop.svg" alt="A waveform is cut into sixteen coloured slices. Sixteen pads below carry the same colours and flash in order as each slice plays." width="100%">

*Illustration.* The colours here are for show. On the instrument you choose each slice's PAD COLOR, or let AUTO cycle them.

<img src="img/shot-chop.webp" alt="The CHOP menu in BROWSE, set to 16 equal slices with ZERO SNAP on. CHOP IN PLACE ON TRACK is below DESTINATION TRACK 1." width="100%">

*Screenshot.* BROWSE › SAMPLE ACTIONS › OPEN IN CHOP, with 16 equal slices ready to put on a track or export.

**On a track (new in 0.0.8).** Hold <kbd>SHIFT</kbd> and press the lit <kbd>SLICE</kbd> key to open <kbd>SLICE</kbd> on the loaded sample. The pads play the slices while it is open. On <kbd>SOUND</kbd>, tap a slice and give it its own <kbd>REVERSE</kbd>, <kbd>PITCH</kbd> and <kbd>LEVEL</kbd>. On <kbd>CUTS</kbd>, drag the <kbd>START</kbd> or <kbd>END</kbd> grip to move a cut. Tap to put the green line and use <kbd>CUT HERE</kbd>, or turn on <kbd>TAP TO CUT</kbd> to cut wherever you tap. <kbd>ZERO SNAP</kbd> places cuts at nearby zero crossings. Hold <kbd>SHIFT</kbd> to place a cut freely. On <kbd>COPY / SAVE</kbd>, tap a pad on the screen to put the selected slice on its track, or save the slices as WAV files. To play the slices after you leave the screen, use <kbd>SLICE</kbd> pad mode.

In 0.0.7, SHIFT + SLICE opens CHOP on the track instead: move the green POSITION bar with knob 2 and tap ADD SLICE, or turn on TAP CUTS. TO PAD puts the selected slice on another track, and MORE › SLICES ACROSS THE PADS does the same for it and the slices after it. Slices have no sound of their own there.

<img src="img/shot-track-slice.webp" alt="A drum break on the CUTS page of the SLICE screen, split into sixteen numbered slices. Slice 5 is selected, with START and END grips on its edges. CUT HERE, TAP TO CUT, JOIN, GRID SLICE and AUTO SLICE are under the waveform." width="100%">

*Screenshot.* The slices of a track on CUTS (new in 0.0.8). Slice numbers 1–16 match the numbers shown on sequenced steps.

### Randomize slices

Once slices are on the steps, one button deals them again.

<img src="img/shot-randomize-slices.webp" alt="The DriftOS SEQUENCE screen, shown five times in a loop. Eight triggers sit on steps 1, 3, 5, 7, 9, 11, 13 and 15 and show slices 09, 13, 07, 12, 09, 15, 11 and 16. After a press of RANDOMIZE SLICES they show 05, 15, 15, 05, 16, 14, 10 and 15. After a second press, 10, 08, 09, 15, 04, 05, 03 and 04. After a third, 15, 10, 15, 05, 03, 04, 02 and 01. The triggers never move, and a message at the top reads Randomized 8 slices." width="100%">

*Screenshots.* Three presses of RANDOMIZE SLICES on one bar, then the loop starts again. The eight triggers stay on their steps and every slice number changes. The line at the top reads “Randomized 8 slices”.

| Stock | DriftOS |
| --- | --- |
| No randomize for sequenced slices. You set the slice on each step yourself. | RANDOMIZE SLICES picks a different playable slice for each FULL trigger with a valid slice lock in the shown bar. The triggers and other locks stay as set. Great for techno: the groove holds while the hits change. |

**Try it**

1. Put triggers on the steps you want. FULL triggers are the ones that count here.
2. Give those steps a slice. Since 0.0.8, in SLICE pad mode, hold a step key and hit the pad. Or open <kbd>TRACK MENU</kbd> › <kbd>AUTOMATION</kbd> › <kbd>ADD PARAMETER</kbd> › <kbd>SLICE</kbd>. In the SLICE lane, pick a step and set its slice. The lane counts from 0, so its 15 is slice 16. Or record them: in SLICE pad mode, arm <kbd>REC</kbd> and play the pads. Each recorded step keeps the slice its pad played. Since 0.0.8, while REC runs, a pad hit under a held step goes to that step only.
3. Open SEQUENCE. Each of those steps shows its slice number, and <kbd>RANDOMIZE SLICES</kbd> joins the bottom row. Tap it, or turn <kbd>SELECT</kbd> to it and press.
4. To change only some steps, select them with the step keys first. Each press is one undo step.

<img src="img/shot-motion-slice.webp" alt="The DriftOS AUTOMATION screen for track 1 with one lane, SLICE. Dots mark a value on every second step of the first bar. The STEP knob reads 15 / 128 and the SLICE knob reads 15. Buttons along the bottom read ADD PARAMETER, CLEAR STEP, CLEAR PARAMETER, CLEAR ALL and MOTION." width="100%">

*Screenshot.* The SLICE lane on AUTOMATION. Step 15 holds 15 here, which SEQUENCE shows as slice 16.

<img src="img/slice-randomize.svg" alt="A bar of sixteen steps with eight triggers, each showing a slice number. A RANDOMIZE SLICES button is pressed once per bar. Every press changes the slice numbers and colours on the eight triggers while the triggers stay on the same steps. Above, the sliced sample lights the slice each step plays." width="100%">

*Illustration.* The same idea with the sample drawn above the bar: each step plays the slice whose number it shows.

**Also new**

- **Four ways to CHOP.** Equal parts, a BPM grid, transients, or slices you place by hand.
- **A sound for each slice.** Since 0.0.8, in SLICE › SOUND, one slice can play reversed, tuned or at its own level, on top of the track's settings.
- **Edit each slice of a file.** In CHOP's EDIT SLICES, apply reverse, pitch, gain, fades, mono or PAUL STRETCH to one slice, the marked ones, or all. PAUL STRETCH takes the place of reverse, pitch and tempo matching while enabled. Export lets you name the folder. Since 0.0.8, the list shows what you changed, the editor stays open after an export, and BACK asks before it drops edits you did not export. HOME keeps them until DriftOS is turned off.
- **AUTO SLICE.** Detects attacks in either channel and skips leading silence. Quiet gaps and the silent tail stay with the preceding hit. If the entire selection is below −60 dBFS, your grid stays in place. Since 0.0.8, in SLICE › CUTS, you see the cuts and set SENSITIVITY before APPLY replaces the grid. In 0.0.7, set SENSITIVITY first. CHOP then asks you to confirm the slice count.
- **RANDOMIZE SLICES.** Changes steps that have a FULL trigger and a slice. The sample needs at least two slices.
- **RETRO sampling.** With RETRO ON in LIVE SAMPLING, REC grabs the latest completed window shown on screen. Short windows advance each beat, and 1-, 2- and 4-bar windows advance each bar. An 8-bar window ends at the next PATTERN QUANTIZE boundary. Audio is recoverable once the live sampler is buffering that source.
- **OVERDUB.** At the take’s original tempo, arm OVERDUB on the looping take. The next pass starts at the loop boundary. UNDO LAYER steps back through up to eight versions.
- **SAMPLE velocity.** Turning LOOP on sets VELOCITY to OFF for a fixed level. Turning LOOP off restores velocity response. You can override either choice in TRACK SETTING.
- **SCRATCH on the touch strip.** <kbd>SHIFT</kbd> + touch-strip <kbd>MODE</kbd> turns the strip into a platter for the playing sample.
- **More samples in memory.** Mono and stereo WAV, AIFF and FLAC files at the engine's sample rate stay 16-bit or 24-bit in memory, so they take half or three quarters of the RAM with the same sound.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>PART 3 · MOVE AND CONNECT</b><br><sub>Chapters 07 to 10</sub></p>

## Chapter 07: Speak MIDI

> Make an outboard synth do more than you played.

<img src="img/midi-fx.svg" alt="One held key enters three MIDI FX slots, Arp, Note Echo and Velocity, and comes out as a climbing and falling run of notes with quieter echoes." width="100%">

*Illustration.* One key in, a phrase out.

| Stock | DriftOS |
| --- | --- |
| MIDI tracks, plus a track type made for one synth, the TORAIZ AS-1. Two CC pages: CC1 and CC2. | External Synth tracks with more than 470 device profiles, three MIDI FX slots and two more CC pages that also speak 14-bit CC and NRPN. |

**Try it.** Set <kbd>TRACK TYPE</kbd> to <kbd>EXTERNAL SYNTH</kbd>, then choose <kbd>SYNTH PRESET</kbd> in TRACK MENU and type part of your synth's name. Since 0.0.8, <kbd>MIDI</kbd> and <kbd>EXTERNAL SYNTH</kbd> are one type, <kbd>EXTERNAL MIDI</kbd>. It starts on Generic MIDI, and TORAIZ AS-1 is first in the SYNTH PRESET list. Projects made with the two old types open as they were.

<img src="img/shot-midi-fx.webp" alt="The DriftOS MIDI FX screen for an External Synth track. Three slots read FX1 ARP UP, FX2 NOTE ECHO x3 and FX3 VELOCITY 100%. FX1 is selected, with MODE UP, RATE 1/16, OCTAVES 1, GATE 50% and LATCH OFF. Buttons on the left read SLOT FX1, SELECT FX ARP, BYPASS, PATTERN OFF and FREEZE TO PATTERN." width="100%">

*Screenshot.* MIDI FX on an External Synth track: ARP, then NOTE ECHO, then VELOCITY. PATTERN OFF and FREEZE TO PATTERN sit on the left.

### MIDI Touch-n-Turn

**Try it · Put two tracks on two faders**

1. Enable the controller's input in **MIDI PORTS**. In **CONTROLLERS**, leave its **ROLE** on AUTO if you also play notes from it. Open **MIXER** and tap **SHIFT** three times quickly.
2. Tap track 1's meter. When the VOLUME box at the bottom says **MOVE CC**, move the first fader. Tap track 2's meter and move the second fader. The numbers on the meters are the assigned CCs.
3. Triple-tap **SHIFT** again or tap **DONE**. Try both faders with another pad selected. Each still controls its own track in the current scene. Save the project to keep the links.

Turn a knob before tapping a parameter to check the incoming port, channel and CC in the top bar. The six boxes along the bottom show which parameters you can map and which input drives each link. The learning turn leaves the sound alone. After **DONE**, the next turn takes control.

Try tapping a mixer pan or send, an envelope handle, a waveform marker or a MIDI FX value. Sample positions scale to the loaded sample. On a plug-in page, use the boxes below the plug-in's own display. A link keeps the plug-in and parameter identity when you change pages.

- **ABS** works with ordinary 7-bit CCs. Before learning an endless encoder, tap **ABS** to choose **REL 1** (+1 sends 1, −1 sends 127) or **REL 2** (+1 sends 65, −1 sends 63). On a Faderfox EC4, these match **CCAb**, **CCr1** and **CCr2** respectively. The setting applies to the next links. Each link keeps its own mode.
- Tap a waiting parameter to stop listening or a linked one to unlink it. Opening a popup stops the pending assignment and keeps your completed links. Reusing the same input, channel and CC moves its link. **CANCEL** discards this session. After **DONE**, **UNDO** reverses the session in one step.
- During mapping, DriftOS listens to CCs on every enabled input. Pause other CC automation first. Notes, clock, sustain (CC 64) and channel mode (CC 120–127) keep their normal routing. After **DONE**, mapped CCs take priority over built-in CCs and controller profiles. **LEARN** in **CONTROLLERS** takes the selected input until you leave the LEARN page. A DIN link identifies the socket, so it also works with another device sending the same channel and CC there.

### Chord Mode

On a PLUGIN, MIDI or External Synth track, open **TRACK MENU › NOTE › CHORD MODE**. For this example, choose an instrument that can play five notes at once. On a pitched SAMPLE track, set TIME STRETCH to OFF and open **PLAYBACK › SET SCALE › CHORDS**.

**Try it · Turn A minor into a strummed Am9**

1. Select an empty step and tap **ONE NOTE**. If the keyboard starts at C5, tap **OCT −**. Tap A4. DriftOS calls MIDI note 60 C5.
2. Tap **BUILD CHORD** and add C5 and E5. Tap **Played** to hear A minor. If you add an extra key, tap it again to remove it.
3. Turn knob 2 (**Extend**) to **9th**. Set knob 6 (**Strum**) to **+80 ms**. Tap **Result** to hear A4, C5, E5, G5 and B5, each starting 20 ms after the last.
4. Tap **Write** to put Am9 on the step. To change it, tap the filled step, turn Strum to **−80 ms**, listen to **Result**, then tap **Replace**. **UNDO** takes back the edit.

<img src="img/shot-chord-mode.webp" alt="Chord Mode with A4, C5 and E5 selected. Extend is set to 9th, Strum to +80 ms, and Write targets step 1." width="100%">

*Screenshot.* Played shows Am on the left. Result adds G5 and B5 on the right. The green marks show which five notes Write will save.

[Hear Am and Am9 in the web manual](index.html#strum-demo). Move the Strum slider to compare both directions and see when each note starts.

- **Shape the chord.** Turn **Invert** to move notes by octaves and **Spread** to open up the voicing. **Voices** keeps the source on Auto or sets 2–8 notes. Strum runs low to high for positive values and high to low for negative values. Choose Off or 5–200 ms from first note to last, in 5 ms steps.
- **Play while editing the instrument.** Focus **NOTE** on TRACK MENU and switch **Chord Lock** on with knob 1. Choose a set with knob 2 and transpose it with knob 3. Open the **PLUGIN** card to edit the sound. Turn the lock off to use regular SCALE pads.
- **Play the pads.** Open **CHORD PADS** and tap the set name to browse the built-in sets, Reverie’s bundled pad sets, and your own. On a plug-in track, hold a pad to sustain the chord. Tap **KEEP** and a slot from 9 to 16 to keep the voicing and strum for this session. Write it to a step and save the project to keep it after shutdown.
- **Use the chord again.** Under **MORE**, use **COPY NOTES** and **PASTE NOTES** to transfer a voicing between tracks. **SET TRACK DEFAULT** applies it to triggers without their own notes. Selecting a step loads its notes without changing pages. Tap **BUILD CHORD** to edit them, or enable **MORE › AUTO BUILD** for automatic switching. Pitches, length, velocity and strum stay with the step when you clear automation.
- **Instrument limits.** Sample notes share an envelope and must stay within two octaves of C5 after tuning. The AS-1 profile offers Root, Bass or Arp under MORE. THRU and frozen tracks cannot take chord edits.

For your own sets, create `data/driftos/Chords/` on the stick if it isn't there (`driftos-data/driftos/Chords/` up to 0.0.7). Save `User.tsv` in it before launch. The [Chord Mode guide](../chords.md#chord-pads-and-user-sets) includes a sample file and the full control list.

**Also new**

- **17 MIDI FX.** GATE, VELOCITY, SHIFT, NOTE ECHO, ARP, RATCHET, SWING, PITCH, HARMONIZER, QUANTIZER, STRUM, HUMANIZE, CHANCE, UNISON, PLAY FX, MIDI DELAY and GRID GROOVE, in three slots on MIDI, External Synth and PLUGIN tracks. On MIDI and External Synth tracks, FREEZE TO PATTERN writes what they play into the next empty pattern. If none is free, or you hold SHIFT, it asks before replacing the current pattern. The report shows notes that had to be moved or dropped to fit the step grid. Freeze keeps 1ST and !1ST notes on their intended passes. A 4:4 fill still plays on the fourth pass. Other tracks keep counting their original passes. Freeze leaves the pattern unchanged if the loop, conditions or first-pass echoes need more bars than BAR MODE allows, or if first and later chords conflict on one step. When Freeze captures GENERATE, the frozen track plays the written rhythm until you tap PATTERN OFF again.
- **Play it from a keyboard.** In UTILITY › MIDI › PROJECT SETTING (MIDI IN), use CHANNEL MAPPING to set the track's input channel. Send notes on that channel. For MIDI and External Synth tracks, MIDI IN TO MIDI TRACKS under MACHINE SETTING must be on. It is on by default. Arm REC to record the notes.
- **Record chords from the pads.** In SCALE pad mode on a MIDI, External Synth or PLUGIN track, arm REC and press several pads together. A step keeps up to eight distinct pitches, with the lowest as NOTE. Since 0.0.8, each note keeps the length you held it and its own velocity. On a MIDI or External Synth track that needs VELOCITY at OFF, because a fixed VELOCITY plays every pad the same. If you play more, it keeps the eight loudest. The AS-1 profile keeps only the last key.
- **Put a pitch on a step.** Since 0.0.8, in SCALE pad mode, hit a pad, then press an empty step's key. Or hold a step key and hit the pad: a lit step then takes the pitch and keeps its other settings. This also works on SAMPLE tracks. Hold several pads for a chord on a PLUGIN, MIDI or External Synth track.
- **Foundry's drums on the pads.** Choose Foundry on a new PLUGIN track and press <kbd>SCALE</kbd>. Pad 1 plays Bass Drum and pad 16 plays Conga. Since 0.0.8, the pads show the drum names, and step keys enter Bass Drum until you hit another pad. If you changed SET SCALE before, open it, set SCALE to DRUM MAP and choose **MAP › FOUNDRY PADS**.
- **MIDI and External Synth velocity.** Pads and steps default to 100. Set the track's NOTE velocity to OFF to use the played velocity. An OFF lock on a step silences its notes.
- **Hear an external synth.** Connect its outputs to INPUT 1-2. In TRACK MENU on the External Synth track, set AUDIO to IN 1-2 for stereo, or IN 1 or IN 2 for mono. Use DEVICE CHAIN and MIXER for the incoming sound. AUDIO OFF hides the chain, stops its effects and restores the MIDI mixer. Choose an input again to use the same devices and settings.
- **A MIDI mixer.** On MIDI tracks, and on External Synth tracks with AUDIO set to OFF, the first three MIXER encoders send volume, pan and send as CC 7, 10 and 91 by default.
- **Program changes per pattern.** Under UTILITY › MIDI › PROJECT SETTING (MIDI OUT), set PROGRAM CHANGE to PATTERN. BANK SELECT and PROG CHANGE in TRACK MENU then set a MIDI or External Synth track's patch for each pattern. Since 0.0.8, hold a step and turn their knobs to lock a patch to that step.
- **Drum Maps.** Give each pad a MIDI note and a sound name from a GM or device map.
- **INSTRUMENT GUIDE.** On the CC3 and CC4 pages it searches the bundled device profiles and assigns one control at a time. Your own midi.guide CSVs load too.
- **PATTERN OFF.** On the MIDI FX page, it plays the current pattern's steps without the effects.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 08: Move everything

> Record a knob twist and hear it come back.

<img src="img/modulation.svg" alt="A scrolling sine wave feeds two knobs that swing in opposite directions by different amounts. Below, a lane of recorded knob values plays under a moving playhead." width="100%">

*Illustration.* One LFO, two destinations, and a lane of recorded motion.

| Stock | DriftOS |
| --- | --- |
| An LFO on each track, with one destination. You can set a knob value on a step by holding the step, but stock doesn't record knob moves as you play. | A second LFO destination with its own depth. Routes for the envelope and aftertouch. Knob moves that record into the pattern as motion lanes. |

**Try it.** Turn on <kbd>MOTION RECORD</kbd> in TRACK MENU for a SAMPLE or PLUGIN track, arm <kbd>REC</kbd> and play. On LFO, hold <kbd>SHIFT</kbd> for <kbd>DESTINATION 2</kbd> and <kbd>DEPTH 2</kbd>.

<img src="img/shot-lfo.webp" alt="The DriftOS LFO screen with SHIFT held. A sine wave runs across a graph from 0 to past 3 seconds. The six knobs read SPEED 2.0 Hz, DEPTH 63, PHASE OFFSET 0°, DESTINATION 2 VELO, DEPTH 2 24 and SHAPE SINE. Buttons on the left read DESTINATION 2 VELO, SHAPE SINE, SETTING and SYNC." width="100%">

*Screenshot.* LFO with SHIFT held. Knobs 4 and 5 are DESTINATION 2 and DEPTH 2.

Hold **SHIFT** and tap **AT** or **LFO** in the header, then turn a knob to link that source to it. While the source is selected, hold **SHIFT** and tap a linked parameter to remove the link. UNDO restores it. Tap the source again to finish.

### Play the touch strip

For a live arpeggio, select a MIDI, External Synth or PLUGIN track. Hold the strip’s **MODE** button, then release it to open the editor.

1. Choose **USER 1 › PRESETS › GATE ARP**. Set **NOTES** to **HELD KEYS**, press **SCALE** and hold two or three pads.
2. Touch the strip and slide up to lengthen the notes. Press **HOLD** to keep the phrase going when you lift your finger. REC captures your input notes. The arpeggio plays live.
3. To use the same key on the pads and the arp, open **SCALES**, select a root and scale and turn on **LINK PADS**. Each USER bank remembers its link. The track keeps its saved key and AREA. Drum Map keeps its assigned notes.

**Map a control.** With Touch Arp off, hold **MODE** while turning a control such as PAN on its usual page. It joins the next free slot in USER 1, or USER 2 if that bank is active. Release MODE, then repeat the gesture to remove the mapping. Each bank holds eight controls.

**Also new**

- **LFO rhythm.** Both LFO destinations offer STEP PROB and STEP MUTE under SEQUENCE. Fill every step, then try STEP MUTE with FREE mode, SQUARE, SYNC, SPEED 2 steps and DEPTH 127. With phase at zero, even steps play and odd steps rest. A negative DEPTH 2 flips the rhythm. STEP PROB moves the chance around the step lock or track default. On GENERATE, PRE LFO shows the rhythm before live step modulation.
- **Recorded motion.** VOLUME, PAN, SEND, PITCH, AMP ENVELOPE, GRAIN and WAVE controls and the insert FX knobs record as lanes, and so do touch-strip moves. On MIDI and External Synth tracks, the PITCH BEND, AFTER TOUCH and CC1–CC4 rows record while ACTIVE. An M badge marks anything that has a lane.
- **Modulation envelope.** On a sample track, add a filter, open AMP ENVELOPE and select the filter's CUT OFF with ENV DEST or knob 6. Hold <kbd>SHIFT</kbd> to see the second envelope. Use knobs 1, 2 and 5 or drag A, H and D to shape its attack, hold and decay. Turn knob 6 right for positive depth or left for negative depth. At zero the filter stays put. Set ENV DECAY to AMP to follow the volume envelope.
- **Envelope and aftertouch routes.** On audio tracks, ENV DEST and AT DEST live under LFO › SETTING, each with its own depth.
- **See what you hear.** When something modulates a knob, a dot or tick marks the value in use right now.
- **Hear a pitch before recording.** On NOTE, drag the keyboard overview to browse octaves. Tap a key to set the root and hear it. Lift your finger or leave NOTE to release the sound. The new root stays selected. In SET SCALE, drag the map to move AREA and tap a pad to hear it.
- **Master Key.** One key change on BPM/QUANTIZE moves the scale root of every track set to follow it.
- **MATRIX.** Open TRACK MENU › AUTOMATION › MATRIX to see everything that changes a parameter on the track. Switch between GRID and LIST, select a route and turn MOD DEPTH. MUTE silences one route without removing it.
- **Move the sample markers.** On SAMPLE tracks, both LFO destinations offer START and LENGTH. Each note reads the LFO as it starts. Your saved markers stay where they are.
- **MOTION.** Tap an M badge or open AUTOMATION › MOTION to see recorded lanes as they play, with ON / OFF and CLEAR.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 09: Leave the box

> Jam in time with a laptop, then run the same app on a Linux computer.

<img src="img/link-sync.svg" alt="An SP-16 running DriftOS, a laptop and a phone blink together around a four-beat ring. A row of six sync sources has Ableton Link highlighted." width="100%">

*Illustration.* The SYNC SOURCE SELECT list in UTILITY › SYNC, with Ableton Link chosen.

| Stock | DriftOS |
| --- | --- |
| Syncs over MIDI clock and PRO DJ LINK. Runs on the instrument only. Closed source. | Adds Ableton Link for network tempo and phase. AUDIO IN follows the beat of a connected source. The same app also runs on a Linux desktop. Open source. |

**Try it.** In <kbd>UTILITY</kbd> › <kbd>SYNC</kbd>, set <kbd>SYNC SOURCE SELECT</kbd> to <kbd>ABLETON LINK</kbd>. Under <kbd>LINK SETTING</kbd>, turn on start/stop sync if you want it.

<img src="img/shot-sync-link.webp" alt="The DriftOS SYNC settings in UTILITY. SYNC SOURCE SELECT reads ABLETON LINK. AUDIO IN SOURCE reads LINE IN (NOT CONNECTED). LINK SETTING reads START/STOP SYNC OFF." width="100%">

*Screenshot.* UTILITY › SYNC with ABLETON LINK chosen. LINK SETTING, below it, holds START/STOP SYNC.

### Send audio to a Mac

Use a trusted wired network. Network audio is unencrypted, and the dry input can stay live even when the mix is muted.

1. Connect the SP-16 and Mac with one Ethernet cable or on the same wired network. On the sampler, open **UTILITY › AUDIO › NETWORK AUDIO**. Leave **CONNECTION** at **AUTO** (**SEND 16 TRACKS** in DriftOS 0.0.7). **PROTOCOL** reads **FROM MAC**.
2. In [DriftNet for Mac 0.6.4 or later](https://github.com/hdslave/DriftNet/releases/latest), leave **DriftNet** selected under **SP-16 Input** (or choose **VBAN / Emberline**). Under **Auto**, DriftNet opens the only compatible SP-16 and starts the stream itself. To switch protocols, stop routing and choose the new protocol; DriftNet connects the sampler again. On a direct cable with no router, DriftNet newer than 0.6.5 supplies a temporary 169.254.x.x address to the SP-16 while the Mac Ethernet port is on **Using DHCP**.
3. In the DAW, choose **DriftNet SP-16** as the 48 kHz input. With the full stereo layout, tracks 1–16 use pairs 1–2 through 31–32. The next four pairs carry master, send return, headphones and dry input.

**Manual routing.** For another VBAN receiver, set **CONNECTION** to **OFF** first. Choose **VBAN / EMBERLINE**, enter the receiver’s address under **MAC IP 1–4**, then select **MAC IP**. See [network audio setup](../../README.md#driftnet-network-audio-to-a-mac) for stream names and older receivers.

**Also new**

- **Sync to a drum machine’s audio.** In UTILITY › SYNC, choose AUDIO IN under SYNC SOURCE SELECT and set AUDIO IN SOURCE. Play a steady beat. When BPM/QUANTIZE shows the tempo, tap BEAT 1 on a downbeat. Use AUDIO IN OFFSET to move DriftOS earlier (−) or later (+) by up to 50 ms.
- **USB OUT.** Send a track to a channel or pair on a USB audio interface, in MIXER › OUTPUT SETTING.
- **Projects that keep their samples.** Since 0.0.8, SAVE copies the samples a project uses into its folder, so you can move that folder to another stick. A resume copy can restore patterns without their audio. Each SAVE and SAVE AS checks for missing samples first. Choose CANCEL to reconnect them or SAVE ANYWAY to keep the references. Set UTILITY › SYSTEM › COPY SAMPLES INTO PROJECT to OFF to leave samples where they are.
- **SAVE TO USB in the DriftOS format.** As in stock, SAVE TO USB saves the project to a stick. In DriftOS it writes a native project. Choose it on the first SAVE or in SAVE AS. The project on the stick is then the open one, so later SAVEs go there, since 0.0.8 without a question. The DriftOS boot stick is a valid destination. OPEN lists the copy under the stick’s label. For a stock package, use SAVE AS PACKAGE instead.
- **Move a project to another DriftOS machine.** Since 0.0.8, choose PROJECT › SAVE AS PACKAGE › DRIFTOS. One `.driftos` file holds the whole project: every scene, the samples it plays, frozen tracks, and the plug-ins it uses with their settings. If something cannot be found, DriftOS names it before it saves. Copy the file to a `Projects` folder on the other machine's stick and choose it in OPEN. DriftOS asks before it installs a plug-in from the package, says if it is not from a DriftOS release, and never replaces one you have.
- **RENDER AUDIO with plug-ins.** Stock renders sample tracks only. In DriftOS, PROJECT › RENDER AUDIO includes PLUGIN tracks too. Choose stereo outputs, OUT1-2 to OUT7-8, and individual tracks. Output pairs use the scene routing, and individual tracks include their own inserts. Since 0.0.8, individual tracks follow RENDER MODE: with ARRANGEMENT each one plays the whole song, with the song's mutes and solos. In 0.0.7 they render the current pattern in either mode. Since 0.0.8, DESTINATION <kbd>EXTERNAL</kbd> writes the files to `PIONEER DJ SAMPLER/RenderedAudio/` on a USB stick and asks which one if several are connected. In 0.0.7, EXTERNAL is on the page but always refuses.
- **A desktop build.** On Linux x86-64 the app opens in an 800 × 480 or 1280 × 768 window, the larger one when it fits the screen. Use the [keyboard layout](../../README.md#run-on-the-linux-desktop) for the panel and the mouse for the touch screen.
- **Yours to read and change.** The app is AGPL-3.0-only. DriftOS's SP-16 CLAP SDK is MIT.
- **Web Display.** UTILITY › DISPLAY › WEB DISPLAY shows the live screen in a browser on the same trusted network, at the BROWSER ADDRESS below it. Open that address and the page connects straight away. DriftOS 0.0.7 and earlier ask for the 8-digit code shown on the sampler first. Click to tap, drag to touch, use the wheel to turn the selector and right-click to press it. In text fields, type or paste from your computer. Enter confirms and Escape cancels. Web Display starts off at every launch and works while DriftNet sends all 16 tracks.
- **Link over a cable.** Ableton Link works over the SP-16's Ethernet port, through a switch or straight to the computer. With `log_file=1` the log lists Link's peers and interfaces.

<img src="img/divider.svg" alt="" width="100%">

## Chapter 10: The way back

> Take a project to DriftOS and bring it home again.

<img src="img/round-trip.svg" alt="A project file travels from a stock project card to a DriftOS project card, then back again with a small sidecar file riding along. A list names what a stock export changes." width="100%">

*Illustration.* What a project keeps on the trip, and what it leaves behind.

| Going in | Coming back |
| --- | --- |
| OPEN reads early and newer stock projects. SAVE writes a DriftOS copy. Keep the original samples connected. | SAVE AS PACKAGE carries forward unfamiliar fields from the imported project. In 0.0.7, DriftOS restores supported extras when the saved data still matches the stock project. Since 0.0.8, they can also come back after edits in stock. |

**Try it.** <kbd>PROJECT</kbd> › <kbd>OPEN</kbd> lists stock projects and supported freesp16 v2 and LiveSP16 projects. OPEN makes a converted copy in DriftOS's Projects folder and leaves the source project in place. Since 0.0.8, if that copy cannot be saved, for example on a full or read-only stick, a stock project opens unsaved until you use SAVE. For freesp16 v1, use the original stock project or export a stock .prj from v1. <kbd>PROJECT</kbd> › <kbd>SAVE AS PACKAGE</kbd> writes a package the stock software can open, and reports what the stock format could not hold. If a sample that a track plays is missing from its folder, OPEN lists it under MISSING SAMPLES. Samples the project no longer plays are left out of that list.

**Start playback after opening.** During OPEN, pressing PLAY once queues the start. DriftOS waits for samples, plug-ins and the audio engine to finish setup. Press STOP to clear a queued start. CANCEL is available until the old project is replaced. If OPEN reports missing samples or a recovery warning, review it before starting playback manually.

**Know before you export to stock**

- **Export to stock software.** Choose PROJECT › SAVE AS PACKAGE, then STOCK SP-16. Name the package and tap SAVE TO USB or SAVE TO INTERNAL. Confirm any replacement and wait for SAVING PACKAGE to finish. From 0.0.8-fix1 the `.tpkg` goes to `PIONEER DJ SAMPLER/Projects/` at the root of either disk. Export older internal packages again so stock can find them. In 0.0.7 it goes at the root of the stick: move it to that folder yourself, and create the folders if they are missing. Your original project stays open. Since 0.0.8, it also writes your unsaved changes to the recovery copy. With RESUME on, the project is open again when you put the stick back, even if you have never saved it.
- **Chords and strum.** The stock MIDI format has four note fields per step, with one velocity and one length. The stock software plays the first four notes. Save a native `.sixteen` project to keep all eight pitches and strum timing. Since 0.0.8, it also keeps each note’s own velocity and length.
- **Stock plays the first four bars.** DriftOS keeps bars 5 to 8 in the package, including their steps and locks.
- **TWO BAND becomes MASTER TEMPO.** DriftOS builds with TWO BAND can restore it when they reopen a matching package.
- **GRAIN and WAVE switch off.** The stock software plays those tracks as TIME STRETCH OFF.
- **FLAC and MP3 become 16-bit WAV.** The export converts them.
- **Stock has two insert slots.** Stock skips the other four inserts. Unsupported effects in stock slots are written as Off, and a PLUGIN track is written as a SAMPLE track.
- **Keep a native copy.** The package stores supported DriftOS extras inside the project and, when available, in a matching sidecar. If another app owns the sidecar, DriftOS preserves it and keeps its own extras inside the project only. Stock can strip those extras on save. Since 0.0.8, keep the `.tpkg` beside the `.prj` that stock saves, or in `PIONEER DJ SAMPLER/Projects/` on the connected stick, and DriftOS takes the extras back from it when you open the `.prj`. Edits you made in stock stay. Where an edit contradicts an extra, the edit wins. If too much of the project changed, it opens as stock saved it. Keep a native .sixteen project for plug-in instruments and plug-in state. Re-saving a package in DriftOS 0.0.5-alpha also drops per-pattern MIDI programs, and re-saving it in a build that predates GENERATE drops its generator settings.
- **Opening a newer DriftOS project.** In supported file formats, unrecognized settings use defaults and unrecognized step locks are skipped. SAVE reports replacements in the parts it rewrites. Use SAVE AS with a new name to keep the original.

<img src="img/divider.svg" alt="" width="100%">

<p align="center"><b>MORE · AFTER THE TEN CHAPTERS</b></p>

## Smaller changes

> Shortcuts and settings for sequencing, sampling, mixing and the panel.

<img src="img/small-changes.svg" alt="Twelve small animated tiles: several held steps taking one knob's lock, a soloed pad, a motion lane being drawn, a slow LFO wave beside 256 and 512, a start marker moving past silence, tape reels with fading echoes, an EQ curve dragged by a handle, a touch strip with four, six and eight zones, headphones beside a crossed-out speaker, a file going to a bin and coming back, a two-tone waveform, and a temperature meter." width="100%">

*Illustration.* Twelve of these changes, drawn small.

**Sequence and play**

- **Lock many steps at once.** Hold several step keys and turn a knob. Every held step takes the lock.
- **Solo from the pads.** Hold MUTE and hit a pad to solo that track.
- **MUTE MODE.** Per track, a mute either stops the sound or stops the steps.
- **MUTE / SOLO MEMORY.** Mutes and solos stay with each pattern, or with the whole scene.
- **Copy a scene.** Choose PROJECT › COPY CURRENT SCENE TO. Pick the destination and confirm which scene to replace. Undo restores it in one step. The clipboard stays available.
- **Undo and redo.** Hold SHIFT and tap BACK to undo, or tap HOME to redo. You can step through 16 edits. Hold SHIFT and touch the UTILITY key to see them listed. Pick one and push the selector to go straight there. Close any popup first. A two-second SHIFT + BACK hold returns to the menu when available.
- **Find a project.** In PROJECT › OPEN, tap NAME, TIME, SIZE, SCENES or LOCATION to sort. Tap the same heading to reverse it. TIME puts the newest first. Tap REFRESH after changing sticks. A moving waveform shows loading progress.
- **Sort your samples.** In BROWSE and FILES, use SORT for A to Z, Z to A, smallest first, largest first or TIME (newest first). Folders stay at the top.
- **Undo a track swap.** Stock swaps tracks too. In DriftOS, TRACK SETTING moves their pattern columns and plug-ins with them, in one undo step.
- **Six or eight REPEAT rates.** UTILITY › PADS & STRIP › TOUCH STRIP › REPEAT ZONES offers four rates, six with triplets or eight from 1/2 to 1/64. REPEAT VELOCITY defaults to PRESSURE. Choose FIXED to repeat the first hit’s velocity.
- **Pick a track without a sound.** In UTILITY › PADS & STRIP › TRACK MODE, choose SILENT to select with a pad in TRACK mode or with TRACK + pad from any mode. Choose SHIFT+PAD to select silently only when you hold SHIFT in TRACK mode.
- **Timing Correct.** Tap the tempo to open BPM/QUANTIZE. Choose a grid and TIMING CORRECT (in 0.0.7, leave LIVE QNT off). Pads play immediately. REC places the note on the nearest line. An early hit plays once, then comes back on the next loop. QUANTIZE OFF keeps your timing.
- **LIVE QNT.** On BPM/QUANTIZE, choose LIVE QNT and a QUANTIZE grid. With playback running, a short tap between lines plays at the next line even if you lift early. A hit up to 25 ms after a line plays immediately. The window is shorter on fine grids. LIVE QNT needs a QUANTIZE grid other than OFF.
- **STOP BUTTON.** By default the first STOP cuts all samples, including one-shots and loops. Live synth and plug-in notes release naturally. The second STOP cuts those releases and effect tails. Under UTILITY › PLAYBACK, set SAMPLES ON FIRST PRESS to STOP LOOPS to let one-shots finish, or PLAY ON to keep loops too. Turn FIRST PRESS CUTS REPEAT off to keep strip repeats going. FIRST PRESS CUTS ALL cuts releases and effects on the first press as well.
- **GATE PLAY and PAUSE.** From stop, hold STOP and press PLAY to cue from step 1 without a count-in. Release PLAY to cut voices and tails and return to step 1. Release STOP first and the song plays on. Keep STOP held to cue again with held XY FX. A second STOP clears the effect. During normal playback PLAY pauses loops. On resume, LOOP AFTER REC takes rejoin in phase. Other loops wait for a trigger.
- **Settings that now work.** Since 0.0.8, these UTILITY settings do what they say: PATTERN SWITCH, SCENE BPM, SONG END, the metronome's MONITOR and INPUT LATENCY. In 0.0.7 you can change them, but nothing happens. SCENE BPM starts at APPLY, which takes a scene's own tempo. ASK lets you choose first and IGNORE keeps the current tempo. UI SCALE and OUTPUT LATENCY never did anything and are gone.

**Samples and files**

- **Slice 1 can start later.** Since 0.0.8 in SLICE › CUTS, in 0.0.7 in CHOP on the track, move slice 1's START past silence or a count-in.
- **AUTO TRIM and REVERSE SELECTION.** In SAMPLING/EDIT, cut the quiet ends off a selection or render it backwards to a new file.
- **PAUL STRETCH.** In SAMPLING/EDIT, select audio and choose EDIT › PAUL STRETCH. Set 1× to 16×, choose WINDOW and check NORMALIZE. Larger windows soften attacks. RENDER shows duration, memory and file size. Name the copy in `Recordings/`. The track loads it with playback stretch off. Undo restores the track and keeps the file.
- **Preview in the headphones only.** Stock can also send previews to the headphones alone. With PREVIEW MONITOR at HEADPHONES in DriftOS, a preview on the SP-16 never reaches MAIN or a resample.
- **Trash with a way back.** Trash entries can be put back where they were. TRASH AUTO-EMPTY can delete entries older than 7 or 30 days.
- **FIND UNUSED SAMPLES.** Checks the open project, your saved projects and stock projects on mounted storage.
- **A MIDI file onto a track.** IMPORT TO TRACK in FILES puts a MIDI file on the selected track.

**Sound and effects**

- **DECAY and SUSTAIN.** Hold SHIFT on AMP ENVELOPE and turn knobs 3 and 4. AMP DECAY OFF keeps the original attack, hold and release.
- **REVERSE while it plays.** PLAYBACK's REVERSE changes direction mid-sample, with TIME STRETCH at OFF or RESAMPLE. MASTER TEMPO and TWO BAND apply it on the next trigger. WAVE ignores it. Since 0.0.8, GRAIN plays backwards too. In 0.0.7, GRAIN ignores it.
- **TAPE delay.** Set a delay's MODE to TAPE. Changing TIME bends the echo's pitch, and each repeat gets darker.
- **Drag the EQ curve.** Touch a band's handle on 2 BAND EQ, PARAM EQ, CHANNEL EQ or DYNAMIC EQ and drag it.
- **Pre or post sends.** Press the selector on an audio track in MIXER to choose a pre- or post-fader send. FX MODE sets where the send return enters.
- **Longer LFO SYNC.** Two more synced lengths: 256 and 512 steps.
- **Sound Mode.** UTILITY › AUDIO › Sound Mode saves Drift, SP16 or 2000 with the project. SP16 changes SAMPLE playback in OFF, RESAMPLE and MASTER TEMPO. In [2000](../2000-mode.md), LEVEL, ATTACK and DECAY run from 0 to 100. DECAY MODE selects START or END. Set VELO > ATTACK and VELO > LEVEL in AMP ENVELOPE › SETTING. TOO SHORT flags a one-shot silenced by the 30 ms rule.

**Screen and system**

- **TWO TONE waveforms.** WAVEFORM STYLE draws peaks in a muted tone and loudness in a strong one.
- **Draw motion with a finger.** On AUTOMATION, turn the selector to scroll through the four visible lanes. Tap a name to select a lane or drag across its graph to draw step locks. Push the selector to zoom a lockable lane. ADD PARAMETER opens a lane for a parameter that has no motion yet.
- **CPU TEMP, DSP USAGE and RAM USAGE.** Optional readouts in the status row: processor temperature, where there is a sensor, audio load, and since 0.0.8 the memory in use.
- **AUTOSAVE.** UTILITY › SYSTEM › AUTOSAVE writes a recovery copy and leaves your project file alone. Since 0.0.8, choose OFF, 1 min or 5 min. While music plays, it waits at least 5 minutes. In 0.0.7 the choice has no effect: a copy is made after 1 minute, or 5 while music plays.
- **MUTE LED BRIGHTNESS.** A muted track's pad can stay lit, at a level you choose.
- **PAD PALETTE.** Since 0.0.8, the pads light in the stock unit's colours. In UTILITY › PADS & STRIP, SOFT brings back the paler colours of 0.0.7 and AMBER lights every pad in one colour. The screen keeps its own colours.
- **SLICE PAD COLOR.** In UTILITY › PADS & STRIP, TRACK COLOR lights the SLICE pads in the track's colour and PER SLICE gives each slice a different one. PER SLICE is the default in 0.0.7. Since 0.0.8 the default is TRACK COLOR, as in stock, and a slice you gave a PAD COLOR keeps it.
- **PAD TRIG FLASH.** In UTILITY › PADS & STRIP, ON flashes a track's pad each time it plays, from a step or a MIDI note as well as a press. It starts ON.
- **TRACK TRIG FLASH.** In UTILITY › DISPLAY, OFF keeps the track tiles on HOME and TRACK SETTING still when a track plays. It starts ON.
- **MOTION STEP LEDS.** Turn this on in UTILITY › PADS & STRIP to see dim white lights for recorded motion, PARAM steps and locks on steps without notes. It starts off. The playhead stays bright white either way.
- **Send hint.** When something modulates SEND AMOUNT but the send cannot be heard, a toast names the reason.
- **Aftertouch, tuned.** AFTERTOUCH FEEL sets sensitivity, curve, threshold and attack for pad pressure. AT RELEASE, saved with the project, sets how a pressed sound settles back after a lift. Aftertouch mappings add up to eight destinations.

Each of these is in the DriftOS README or source code. Several are also on freesp16's own list of what is new compared to the stock software.

<img src="img/divider.svg" alt="" width="100%">

## Summary

The ten chapters and selected smaller changes in one table.

| What | Stock 1.60 | DriftOS |
| --- | --- | --- |
| Where it runs from | Built into the instrument | A USB stick, started by its launcher |
| Source code | Closed | **Open**, AGPL-3.0-only |
| Steps in a pattern | 64 (four bars) | **128** (eight bars) |
| Insert effects on a track | 2 (FX1, FX2) | **6** devices in a rack |
| Effect types | The stock set | The stock set **plus 19 more** |
| Plug-ins | None | **CLAP and LV2** instruments and effects. Palette joins the 22 plug-ins from 0.0.8, bringing the total to 23 in 0.0.8-fix1. The updated 0.0.7 stick includes thirteen instruments and one effect. |
| MIDI notes per step | 4 | **8** with adjustable strum, Chord Mode and a piano roll |
| Track types | SAMPLE, THRU, MIDI, TORAIZ AS-1 | SAMPLE, THRU, MIDI, **EXTERNAL SYNTH** (with an AS-1 preset), **PLUGIN**, **DECK** (a whole song). Since 0.0.8, **EXTERNAL MIDI** replaces MIDI and EXTERNAL SYNTH |
| TIME STRETCH modes | OFF, RESAMPLE, MASTER TEMPO | Those plus **GRAIN**, **WAVE** and **TWO BAND** |
| Sample files | WAV, AIFF | Those plus **FLAC** and **MP3** |
| Randomize sequenced slices | Not available | **RANDOMIZE SLICES**: one press, new slices, same triggers |
| LFO destinations on a track | 1 | **2** |
| Longest LFO SYNC cycle | 128 steps | **512** steps |
| Amp envelope stages | Attack, hold, release | Those plus **DECAY** and **SUSTAIN** |
| Touch-strip REPEAT rates | 4 | 4, **6** or **8** |
| MIDI CC pages | CC1, CC2 | Those plus **CC3** and **CC4** (7-bit CC, 14-bit CC or NRPN) |
| Step conditions, probability, polymeter, follow actions, MIDI FX, GENERATE | Not available | **Included** |
| Knob moves recorded live | Step by step only | **Included**, as motion lanes |
| Sync | MIDI clock, PRO DJ LINK | Adds **Ableton Link** and **AUDIO IN** beat tracking |
| Multitrack audio over Ethernet | Not available | **DriftNet** or **VBAN / Emberline** |
| Screen themes | 1 | **6** |
| Runs on a computer | No | **Linux** desktop build |

<img src="img/divider.svg" alt="" width="100%">

## Get DriftOS

Get the ZIP from the [DriftOS 0.0.8-fix2 release](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8-fix2).

[Get DriftOS](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8-fix2) ·
[Stick setup](../../README.md#run-on-the-sp-16) ·
[Full README](../../README.md) ·
[Report a bug](https://github.com/hdslave/DriftOS/issues)

Builds from `main` are on the [Actions page](https://github.com/hdslave/DriftOS/actions/workflows/ci.yml?query=branch%3Amain) as a `stick-package` artifact. GitHub asks you to sign in for that download. Use the ZIP and checksum from the same run.

## Contributors

- [hdslave](https://github.com/hdslave) (maintainer) built DriftOS, porting and combining features from freesp16, LiveSP16 and EMBER16, created DriftNet and its network audio protocol, and started freesp16's plug-in tracks branch.
- [tristantinus](https://github.com/tristantinus)
- [labestiaroot](https://github.com/labestiaroot)
- [technopop47](https://github.com/technopop47)

## Where these facts come from

- The [source at v0.0.8-fix2](https://github.com/hdslave/DriftOS/tree/v0.0.8-fix2) covers the controls described here. The [bundled plug-in list](https://github.com/hdslave/DriftOS/blob/main/tools/bundled-plugins.tsv) names the plug-ins on the stick.
- The [single-track editor](index.html#generate) and [eight-track listening lab](generator.html) illustrate GENERATE in the browser. Use DriftOS to check the timing and sound of your project.
- The stock comparison draws on DriftOS’s import and export code, Pioneer DJ’s operating instructions and the [firmware 1.60 addendum](https://www.bhphotovideo.com/lit_files/775211.pdf) (PDF hosted by B&H). See page 13 for sync sources.
- Smaller changes: the same source code, and freesp16's list of what is [new compared to the stock software](https://github.com/freesp16/freesp16.github.io/blob/main/src/content/docs/features.mdx).
- The screenshots come from DriftOS main at `f85a1dd8` with pull requests [101](https://github.com/hdslave/DriftOS/pull/101), [102](https://github.com/hdslave/DriftOS/pull/102) and [105](https://github.com/hdslave/DriftOS/pull/105) added, drawn by the software renderer on Linux with test projects and generated test sounds. TRACK MENU in chapter 04, RANDOMIZE SLICES in chapter 06 and the GENERATE pictures are newer: main at `4db4fb79` with 102 and 105. [105](https://github.com/hdslave/DriftOS/pull/105) gives every SP-16 CLASSIC screen the bottom row that HOME has. 0.0.7 still draws the older row. All but the theme pictures in chapter 02 use SP-16 CLASSIC.
- DriftOS changes often. Where this page and the app disagree, the app is right.

## About these pictures

The drawings in `img/` are generated: `tools/make_images.py` writes every SVG, with the lettering outlined so it
looks the same wherever GitHub shows it. To change one, edit the Python and run:

```bash
docs/quest/tools/fetch-fonts.sh        # once: DM Serif Display, Michroma and Titillium Web from npm (SIL OFL 1.1)
pip install fonttools
python3 docs/quest/tools/make_images.py
```

The effect icons come from `resources/icons/fx/`. `img/driftos-poster.webp` is the DriftOS poster, an image file the
tools do not generate. `img/caustics.svg`, `img/wave.svg` and `img/wave-lime.svg` are the water textures of the web page.

### The screenshots

`img/home-themes.gif` is a copy of `.github/screenshots/home-themes.gif`. The `img/shot-*.webp` files show SP-16 CLASSIC
at 1280 × 768. They were captured with `GuiHost::writeScreenshot` on a Linux headless build of main at `f85a1dd8` with pull requests
101, 102 and 105 added. `shot-track-menu.webp`, `shot-randomize-slices.webp` and the three GENERATE pictures, `img/generate-*.png` (scaled down to
800 × 480), come from main at `4db4fb79` with 102 and 105 added. The theme animation comes from main at `0c5ecb8e`. The other
pictures are older than the header's bar counter. `shot-chord-mode.webp` shows a new MIDI track after step 3 of the Am9
walkthrough. TRACK MENU has four effects on track 1 with LO-FI bypassed. To take the frames again on the desktop,
choose SP-16 CLASSIC under UTILITY › DISPLAY › THEME and use a window scale of 1.6.

```bash
python3 docs/quest/tools/make_test_sounds.py <library>/Samples/Quest   # six computed test sounds, no recordings
driftos --window_scale=1.6 --console=1                                 # the desktop build, see the main README
shot sequence.ppm                                                      # typed at its console: saves the frame on screen
python3 docs/quest/tools/make_shots.py <folder with the frames as PNG>
```

`make_shots.py` stores each frame as lossless WebP and compares the result with the frame, pixel for pixel. Nothing is
retouched. `shot-wave-knobs.webp` is the knob row cut from one frame. `shot-randomize-slices.webp` shows five frames
in turn: the bar before, the frame after each of three presses of RANDOMIZE SLICES, and the last one again once its
message has gone.

TORAIZ and SP-16 are Pioneer DJ / AlphaTheta trademarks and identify the compatible hardware. DriftOS is independently maintained.

This manual and the drawings its tools generate are part of DriftOS and share its licence, AGPL-3.0-only. Lettering inside the drawings is set in DM Serif Display, Michroma and Titillium Web, each under the SIL Open Font License.
