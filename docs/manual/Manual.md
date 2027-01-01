# First session

## Start here {start}

A sampler turns a recording into an instrument. A sequencer remembers when to play it. By the end of this chapter you’ll have a drum beat you can play, change and save.

### What you’ll need

Bring a TORAIZ SP-16, headphones or speakers, a computer and a USB stick. Find three short WAV files. A kick, a snare and a closed hi-hat work well. A thump, a clap and a click work just as well.

### Choose a starting point

| First session | Start with [[install]]. Follow the chapter in order. If DriftOS is already running, go straight to [[panel]]. |
| At a rehearsal | Open [[keys]] to check a button combination. For a silent pad, try [[silent]]. If the beat slips, try [[timing]]. |
| At the workbench | Look up a term in the [[glossary]] or use the alphabetical index. Save a copy of your project before experimenting. |

### How to read the controls

**Tap** the display. **Press** a physical button. **SHIFT + BACK** means hold SHIFT, press and release BACK, then release SHIFT. In a menu path like **PROJECT > SAVE**, choose the items in order. Number the six knobs below the screen from left to right.

> **About this edition.** This guide covers DriftOS 0.0.8. The screenshots show SP-16 CLASSIC shortly before that release, at revision 0c5ecb8e, so a detail can look different on your sampler. Check **UTILITY > INFORMATION > Version No.** on your sampler.

## Prepare the stick {install}

DriftOS runs from a USB flash drive. Nothing is installed on the SP-16 itself.

### Format and fill a new stick

1. On your computer, open the [latest release](https://github.com/hdslave/DriftOS/releases/latest) and download **driftos-** followed by the version, without **docs** or **source** in its name. In 0.0.7 it ends in **-stick.zip**.
2. Format the stick as **FAT32** with **one partition**, unless it already is. This erases it, so copy off anything you need. Windows: right-click the drive, choose **Format** and **FAT32**. Mac: in **Disk Utility** show all devices, select the stick's top line, then **Erase** with **Master Boot Record**, not GUID, and **MS-DOS (FAT)**. Linux: format it as **FAT** in **Disks**. A stick of 32 GB or less is easiest. With a second, hidden partition DriftOS starts only at some times: the [project guide](https://github.com/hdslave/DriftOS#check-that-the-stick-has-one-partition) shows how to look.
3. Extract the ZIP on the computer. Open the extracted folder and copy everything inside it to the stick. Look for **autoexec.bin**, **package.txt** and the folders **app** and **plugins** side by side at the top level (**autoexec.bin**, **driftos**, **driftos-data**, **Plugins** and **PluginDocs** in 0.0.7). Keep their names. The first start puts everything in its place.
4. Make a folder called **updates** on the stick, and in it a folder called **First Beat** with your three sounds. The launcher asks at the first start whether to add them to your samples: choose **Add**. Eject the stick from the computer.

### Update a stick

Copy the whole stick to your computer first. Then drop the new ZIP, unopened, into **updates/** on the stick. If your computer has unpacked it, drop the folder it made. The next start installs it, takes the ZIP away and leaves your work, your settings and your own plug-ins as they are.

A stick from 0.0.7 or earlier, or one with another program on it, has no **updates** folder yet. Make it and put the ZIP in it. Then extract the ZIP on the computer and copy only **autoexec.bin** from it to the top level of the stick.

To add a plug-in or another program, see [[plugin]] and the [project guide](https://github.com/hdslave/DriftOS#programs-plug-ins-and-samples).

> **Never unpack a ZIP onto a stick that is in use.** Finder on a Mac would replace your **Plugins** folder, and with a ZIP of 0.0.7 or earlier your **driftos-data** folder too. For every step and help with a stick that won't start, see the [project guide](https://github.com/hdslave/DriftOS#run-on-the-sp-16).

## What is on the stick {stick}

Your work is in one folder, and it is the one the original SP-16 software uses. Every program on the stick can find it there.

| autoexec.bin | The launcher. It starts DriftOS, or shows a menu if there are more programs. |
| apps/ | The programs, one folder each. DriftOS is **apps/driftos/**. An update replaces that whole folder. |
| data/ | What the programs keep: **data/driftos/** has your settings, recovery copies, Trash, chord sets and MIDI guides, and **data/presets/** your plug-in and effect presets. |
| Plugins/ | All plug-ins, yours and those that came with DriftOS. |
| updates/ | Drop a new version or a plug-in here. It is installed at the next start. |
| PIONEER DJ SAMPLER/ | What you make: **Projects**, **Samples** with **Recordings**, **RenderedAudio** and **Scenes**. DriftOS makes each folder when you first save into it. |
| kernel/ | Kept for the launcher. Most sticks don't have it. |

### Save inside the SP-16

What you make goes to the stick, also when DriftOS itself is installed inside. Set **UTILITY › SYSTEM › SAVE TO** to **INTERNAL** to keep new work on the internal storage. Projects and samples from both are listed, and a project stays where it is. Without the stick, SAVE offers INTERNAL.

### Samples from a computer

Put a folder or a ZIP of sounds in **updates/**. The launcher asks at the next start, then adds them to the samples in BROWSE and never replaces a sound. You can also bring them on a second stick. Leave **PIONEER DJ SAMPLER** alone on the computer: Finder on a Mac replaces a folder of the same name, with everything in it.

### A stick from an earlier version

Your files stay where they are. DriftOS still opens the projects in **Projects/** and the samples in **Samples/** at the top level, and it saves a project from there in the same place. New projects, takes and renders go to **PIONEER DJ SAMPLER/**. Presets in **Presets/** still load, and new ones go to **data/presets/**. The launcher moves your settings from the old data folder to **data/driftos/**.

> 0.0.7 and earlier have the older folders: **Projects**, **Samples** and **Presets** at the top level, and **driftos-data** in place of **data**.

## Start up and create a project {boot}

Start with the volume down. You’ll create a project called **First Beat** and leave the tempo at 120 beats per minute.

@booticon

1. Connect headphones to **PHONES** or connect the main left and right outputs to a stereo monitor system. Keep the monitor level low.
2. Start the SP-16 with the USB stick out. Wait for the original home screen. Insert the stick. In the menu, turn the large rotary selector to **DriftOS** and press it, or wait 8 seconds. From then on the stick can stay in when you switch the SP-16 on.
3. Wait for HOME. If a previous project opens, save any changes you want to keep. The RESUME setting can reopen the last session.
4. Tap the paper icon at the far left of HOME to open **PROJECT**. Choose **CREATE NEW**. An empty project opens on HOME. Keep the internal clock and the default tempo.

### Save before you switch off

Choose **PROJECT > SAVE**. The first time, enter **First Beat** and choose the stick. Later, SAVE updates that project without asking. Recovery copies are a separate safeguard.

Then switch the rear **POWER** off. DriftOS writes its recovery copy, the launcher releases the stick, and the unit goes off. The screen and lamps stay as they are until then. It always goes off: a running save is finished first, and a write that fails is noted in the log. Switch POWER back on before that and DriftOS carries on.

> **Leave the boot stick in until power is off.** The launcher still needs it. For ejecting other drives and returning to the menu, see [[storage]].

## Pads, keys and knobs {panel}

Strike a square pad to play a sound. Press a narrow step key to decide when it plays. Both sets of controls run from 1 to 16.

@pads

### Five controls to learn first

| Pads | The square bank starts at 1 in the bottom left. In ordinary PLAY mode each pad plays its track. Pressing a pad can make sound without changing the track you are editing. |
| Step keys | The row of 16 runs left to right. In normal use each key places or removes a hit for the selected track. Other modes borrow the row to choose patterns, scenes and lengths. |
| Rotary selector | Turn to move the highlight or change the focused value. Hold SHIFT and turn to jump to the next folder or section of a list. Push to open or confirm. BACK returns one level. HOME brings you to the track grid. |
| Six knobs | The strip along the bottom of the display tells you what each encoder does now. Try holding SHIFT for finer control or a second row. SHIFT + tap an editable knob or readout to reset it. A small slip of the finger still counts as a tap. A longer drag edits the value. |
| Transport | PLAY starts time moving. REC arms recording in the sequencer. STOP halts playback. Press STOP again to clear lingering sounds. |

> When a knob surprises you, look at the bottom strip and the selected track number before you turn any farther.

## Find your way around HOME {home}

HOME shows the 16 tracks in one scene. Use it to select a sound, check levels or open an editor.

![Track 1 holds the kick. The white outline shows where your next edit will land.](images/home.png)

**Across the top.** Tap the paper icon for PROJECT, the tempo for BPM/QUANTIZE or the scene and pattern area for scene work. To the right of the position counter are TRACK SETTING, MIXER, XY FX, ARRANGER and UTILITY, in that order.

**In the grid.** Turn the selector or tap a tile to select it. Push the selector or tap the selected tile again for TRACK MENU. Tap the master meter for a closer look at your levels.

**Along the bottom.** Here the sample controls are volume, stereo position, pitch, time stretch, looping and trigger mode. Change tracks and watch the labels change with you.

**Reading the pads.** SAMPLING/EDIT names a take by scene, track and number, such as REC S01 T04 001. LIVE SAMPLING names it by tempo and length, such as bpm120_32beat_1. The label after SMPL on a HOME pad is that track's TIME STRETCH setting. A live take turns it from OFF to MASTER TEMPO (M.TMP). A SAMPLING/EDIT take leaves it as it was.

## Load your first sounds {load}

The easiest first test is one kick. It should play once, at the same pitch each time, whenever you strike pad 1.

1. On HOME turn the selector to track **1**. Push it. Check **TRACK TYPE > SAMPLE**. Tap **BROWSE**. On a Sample track you can also hold SHIFT and push the selector on HOME.
2. Set **FILTER TYPE** to **FOLDER** and **LOAD TO** to **TRACK**. Keep PREVIEW VOLUME low. Turn the selector to a location and push to expand it. Open **USB SAMPLES**, then **First Beat**. (In 0.0.7, copy the folder to the top level of the stick and open the stick by its name.)
3. Turn **PREVIEW** on to listen as you move between files. Highlight the kick and push the selector to load. Check for the assigned-file mark. A preview alone leaves the pad unchanged.
4. Return HOME. Leave TRACK, MUTE, SLICE and SCALE modes off. Strike pad 1 and raise your listening level gradually. Look for activity on track 1 and MASTER. If only the preview worked, see [[silent]].
5. Select track **2** on the screen and load the snare the same way. Put the closed hat on track **3**. Play the bottom row from left to right. You should hear three distinct sounds.

### One small experiment

Select track 1 on HOME. Play pad 3, then look at the outline. It should still be on 1. Turn PITCH slightly and play both sounds again. Only the kick moves. SHIFT + tap its pitch readout to restore the default.

> A long sound that cuts off when you lift your finger may be in GATE mode. Choose ONE SHOT for this lesson.

## Program a one-bar beat {beat}

Count “one e and a, two e and a” through four beats. Each syllable takes one step. Beats fall on **1, 5, 9 and 13**.

@beat

1. On HOME select track 1. Leave REC, SCENE and PATTERN off. Press step keys **1, 5, 9 and 13**. Each lit key marks a hit. Tap it again to remove that hit. Hold it to edit the hit and it stays.
2. Press **PLAY**. At 120 beats per minute each kick should land half a second after the last. One full trip through the row takes two seconds.
3. Tap track 2 on the screen. Its row is empty. Add steps **5 and 13**. The snare shares two kicks. Select track 3 and add **3, 7, 11, 15**. The hat now answers every kick halfway to the next one.
4. Press **STOP**. Use **PROJECT > SAVE**. Save a second version with **SAVE AS** before the next experiment.

### Make the last beat lean forward

On track 3 add step **16**. Press PLAY. Listen for the pair of hats leading into the next kick. Remove 16 while it runs. The tempo stayed fixed. The extra event changed how quickly the bar seemed to turn around.

## Record a pad performance {record}

The step keys write a score. Dynamic recording listens to the pads while the score runs. Use either method on the same pattern.

1. Load a short clap on track 4, or use a copy of the snare. Open **BPM/QUANTIZE** by tapping the tempo. Set **QUANTIZE** to **1/16**, **COUNT IN** to **1 BAR** and turn on the metronome. Choose **TIMING CORRECT** (in 0.0.7, leave **LIVE QNT** off).
2. Return HOME. From stopped, arm **REC**, then press **PLAY**. Count the lead-in. Play pad 4 just before beat four, once per bar. Listen for the recorded sound coming back.
3. Press **REC** again to leave recording while playback continues. Select track 4 on screen to see where the hits landed. STOP when you want to inspect them in silence.
4. To undo the dynamic pass, use **SHIFT + REC** outside the sampling screens. Try again with QUANTIZE off. Compare the spacing in SEQUENCE. Save the take you like.

### What does "record" mean here?

| Pad performance | REC in the sequencer stores events. You can replace the clap later and the timing stays. |
| Audio recording | REC in SAMPLING/EDIT captures audio. Use it for a microphone through a suitable preamp, a synth or the mix itself. See [[take]]. |
| Control movement | Enable MOTION RECORD on a track and record a knob turn. DriftOS replays the changing value. See [[motion]]. |

> Finished a take? Check the REC light before you jam along. A second pass can add more hits to the first.

# Tracks and performance

## Project, scene, pattern, track {model}

If you want the same sounds to play a different beat, change patterns. If you want a different collection of sounds, give it a scene.

@model

| Project | The working document. It holds the scenes, song order and shared choices such as tempo. Keep the audio files it points to with your backup. |
| Scene | A collection of 16 tracks and 16 patterns. Each project has 16 scenes. A new scene can have an entirely different kit, mixer setup and instruments. |
| Track | One playable part in the scene. Its sound is shared by the scene's patterns. Replace a kick on track 1 and the other patterns using that track will play the new kick too. |
| Pattern | A loop of instructions for those 16 tracks, from 4 to 128 steps. Steps can play notes and change controls. A track may cycle through a shorter phrase inside it. |
| Arrangement | A list of scene and pattern numbers with repeat counts and optional tempos. Editing a referenced pattern changes each occurrence in the song. |

### Choose the right copy

For a fill, copy a pattern. For a whole new drum sound in the chorus, copy the scene and edit that copy. For a second version of the entire piece, use SAVE AS. See [[manage]] for the clipboard and [[project]] for project files.

## Look inside a track {track}

Push the selector on HOME. TRACK MENU puts the instrument, its processing and its score on one page.

![Find the sound at the top and its effects in the middle. The bottom two strips control timing and movement.](images/track.png)

**Top.** Check the track number. Use the pencil by the name to identify a part, then choose the source or recording task. MOTION RECORD lets a sequencer pass capture knob movements.

**Middle.** On a sample, PLAYBACK chooses the audio to read and AMP ENVELOPE shapes its level over time. Devices process the sound. MIXER places it in the mix. LFO moves a control automatically.

**Bottom.** SEQUENCE edits events. AUTOMATION shows control changes. Returning to this screen is often the shortest route between the two.

## Choose a track type {types}

Tap TRACK TYPE in TRACK MENU. Choose by what must travel into and out of the track. Save a copy before converting a working part.

![Changing the type also changes which controls appear in TRACK MENU.](images/types.png)

| SAMPLE | Play recorded audio. Load a file, record a take or cut a loop into slices. Start at [[load]]. |
| PLUGIN | Run an installed instrument inside DriftOS. Use a plug-in effect in a rack for processing instead. See [[plugin]]. |
| EXTERNAL MIDI | Play another instrument over MIDI. See [[midi]]. It can also bring that instrument's audio back through the same track. See [[external]]. |
| THRU | Process an incoming sound continuously. Use it to mix a synth you play by hand. See [[thru]]. |
| DECK | Play a whole song from the stick like a DJ player, with cues, SYNC and an XY pad of its own. See [[deck]]. |

> Changing type drops that track's recorded motion lanes in this scene. Decide on the source before automating it.

## Pad modes {pads}

An unlit mode bank means ordinary PLAY. If the pads start selecting, silencing or pitching things, check the illuminated mode first.

| PLAY | Strike a pad to play the corresponding track. The editing outline stays put. |
| TRACK | Choose the track to edit with the pads. For the quiet selection options, see below. |
| MUTE | Press a pad to toggle its track's mute. The light goes dark or dims. Tap the same pad again to bring the part back. |
| SLICE | Play different regions of the selected sample. With SLICE lit, SHIFT + SLICE opens the SLICE screen. See [[slices]]. |
| SCALE | Play different pitches of the selected sound. With SCALE lit, SHIFT + SCALE opens SET SCALE. See [[scale]]. |

### Select quietly during a show

**UTILITY > PADS & STRIP > SHIFT LATCH** defaults to **OFF**, so you hold SHIFT for a shortcut. With it **ON**, press SHIFT once to use shifted controls across multiple actions. Press it again to return to normal. The screen shows **SHIFT ON** or **SHIFT OFF**. DriftOS saves the preference and starts with Shift inactive. Computer keyboard Shift remains momentary.

**UTILITY > PADS & STRIP > TRACK MODE** changes how TRACK works. STANDARD is the initial setting. With SHIFT+PAD, hold SHIFT while selecting a pad in TRACK mode to change focus silently. SILENT makes ordinary TRACK selection quiet too.

In SILENT, hold **TRACK first**, then hit a pad from any mode. You keep your present screen and pad mode where possible. A device's XY pad stays attached to its track, and an instrument page follows only another plug-in track. Press SHIFT first and TRACK second and you will open LIVE SAMPLING instead.

> SAMPLING/EDIT switches TRACK mode off. Pads still play, mute or address slices and pitches there. Select the intended track before entering.

## Velocity, choke and colour {setting}

On HOME, tap the 4×4 grid to open TRACK SETTING. The pencil appears while you can swap tracks. A short closed hat and a long open hat make a good test pair.

1. Turn the selector to your closed hat. Set **CHOKE** to group 1. Give the open hat the same number. Leave the kick outside the group.
2. Start the open hat and immediately hit the closed one. Listen for the open hat to stop. The eight numbered groups let instruments cut one another off. Use the unassigned setting to let them overlap.
3. Enable **VELOCITY**. Hit a pad softly, then firmly. Velocity describes the initial impact. Aftertouch describes the pressure you add after it, covered on [[pressure]].
4. Use **PAD COLOR** to group related parts. Try one family of colours for drums, another for tuned parts. **MOTION REC** enables control recording and **MUTE MODE** chooses how the track goes quiet.

### Move the instrument with its music

In TRACK SETTING, choose the source and then the destination when prompted. A swap exchanges both tracks throughout the scene, including the pattern columns, instruments and insert devices. It is one undo operation. Finish any temporary takes on those tracks first.

> Use the rotary to highlight a track for the knobs. Watch for the destination prompt when tapping tiles. To move only the notes and leave the sounds in place, use SCENE MANAGER > SEQ. instead.

## Mute, solo and pause {mute}

Try this with the beat running. Take the kick away for a bar, then bring it back. The hat keeps time while you work.

![Check MUTE and SOLO on each strip. The last two meters show the send return and master.](images/mixer.png)

**One part.** In MUTE mode press a pad. **MUTE MODE** in TRACK MENU sets what that does, track by track. STOP SOUND silences everything the track plays. A plug-in's held notes, drones and own sequence go quiet too and are heard again when you unmute. STOP STEPS suppresses only the sequenced hits, useful when you still want to play the pad. A plug-in's own sequence stops with them and returns in time. Notes that are already ringing carry on.

**A short list.** Hold MUTE and press each pad you want to solo. Repeat to remove a solo. SHIFT + MUTE + pad mutes the others. Repeat to unmute all. Outside MUTE, SHIFT + pad pauses a track, subject to TRACK MODE.

**On MIXER.** Touch a track number to mute the track at once. The selected track stays selected, so you can keep playing it in SCALE or SLICE. SHIFT + tap a number to solo.

**What comes back?** UTILITY > PLAYBACK > SEQUENCE > MUTE / SOLO MEMORY stores new changes with the PATTERN by default. SCENE carries them across patterns. Unmuting in SCENE clears that track's pattern mutes in the scene too.

## Play, pause, stop and cue {transport}

A sequencer can be stopped while a cymbal decays. The second STOP is the quickest way to establish silence before your next test.

| PLAY in motion | Pauses and fades ordinary loops. On resume they wait for a new trigger. A LOOP AFTER REC take follows the phrase. One-shots, tails and strip REPEAT can continue. |
| First STOP | Ends the run. By default loops fade, strip REPEAT stops and DECK tracks stop. A fresh pad hit restarts repeat. One-shots and effect tails can finish naturally. |
| Second STOP | Cuts voices and tails. Use this after testing a long delay or a latched effect. |
| GATE PLAY | From stop, hold STOP and press PLAY on the same device. Hear step 1 immediately, without count-in. Release PLAY to cut and return to the start. Release STOP first instead and the song plays on. |

### Rehearse a drop

Hold STOP and tap PLAY repeatedly. Try releasing on the third kick. When a cue lands well, let go of STOP before PLAY to keep it running. A held XY gesture or its HOLD latch can carry across these cues. A second STOP clears it.

**UTILITY > PLAYBACK > STOP BUTTON** remembers three machine preferences. Disable FIRST PRESS CUTS LOOPS or REPEAT to let that part continue. Enable FIRST PRESS CUTS ALL for a hard first stop. A received MIDI Stop behaves like a pause and can leave loops and repeats running.

> PAD STARTS SEQUENCE in PLAYBACK lets a pad launch the run. Turn it off when you want to audition sounds from silence.

# Sequence and arrange

## Tempo, swing and quantize {tempo}

Tap the BPM readout. Set the pulse first, then decide how tightly the instrument should place your hits around it.

1. Turn the selector for whole beats per minute or hold SHIFT for tenths. Tap **TAP** on successive beats to estimate the tempo. Use NUDGE for a temporary correction and RESET to return. A sync badge can give an external clock control instead.
2. Use **SHIFT + selector push** for the metronome. Set its VOLUME in UTILITY > PLAYBACK. MONITOR at HEADPHONES keeps the click out of MAIN and resamples. At MASTER the headphones hear it only while they follow the master. In 8CH mode, MASTER also plays in the headphones because no output carries the master. COUNT IN gives you no lead-in, one bar or two.
3. Choose a recording grid. **1/8** gives two positions per beat, **1/16** four and **1/32** eight. A **T** means triplets, three evenly spaced notes in the time normally occupied by two. OFF keeps your timing.
4. Choose **TIMING CORRECT** to hear each pad immediately. REC snaps the note to the nearest grid line. Play just before a beat and you hear one hit now, then the corrected hit on the next loop. In 0.0.7, leave **LIVE QNT** off.
5. Choose **LIVE QNT** to put pad playback on the grid too. A brief tap waits for the next line and keeps its length. A hit just after a line plays immediately. Stopped pads always play immediately.

### Swing the spaces

SWING delays alternate steps. At 100% the delay is a third of a step. At 120 BPM that is about 42 ms on a sixteenth grid. Put hats on every step to hear it. The four kicks alone will tell you very little.

**RETRIGGER SWING** applies the same idea to alternate repeats at their own speed. Triplets stay even and FUNKY ROLL has its own timing. New projects enable it. Earlier projects can open with it off.

> QUANTIZE here shapes recording. PATTERN QUANTIZE schedules section changes. REC QUANTIZE in the sampler aligns audio capture.

## Edit a step {step}

Open TRACK MENU > SEQUENCE. The step keys enter triggers on HOME and target edits here. Watch the selected cells.

![Each cell belongs to the selected bar. The labels below the grid identify the six knobs.](images/sequence.png)

**Choose an event.** FULL starts a hit. With RETRIGGER on in AMP ENVELOPE, HALF restarts the volume envelope while the audio keeps moving. PARAM carries settings without starting another note. Try a filter change halfway through a sustained tone.

**Choose targets.** Tap grid cells to select or deselect them. Hold a step key, or touch a cell for half a second, to edit a held step. Mixed values show a dash. With no targets, the timing knobs change the track defaults.

**Copy a step.** Hold SHIFT and tap the source step key, then tap each destination before releasing SHIFT. The top bar shows the source and last destination. Trigger type, timing, velocity, repeats and locks travel together. A fresh trigger starts from the track settings.

**Clear carefully.** Check the selected range before CLEAR TRIGGERS. PATTERN + pad clears the corresponding track's triggers in this pattern. In SLICE or SCALE it addresses the selected track.

## Timing and retriggers {offset}

A hit can sit on step 13 in the score and still arrive slightly before beat four. That small displacement is its offset.

| Knob 1 | OFFSET moves a hit early or late from -47 to +47. Start near zero. Select the two snares and move them a little late. Leave the kick alone for comparison. |
| Knob 2 | RETRIGGER CNT sets the hit count from 1 to 16. Start at 2. A count of 1 gives the original stroke alone. On a SAMPLE track the repeats carry on past HALF and PARAM steps, each time with that step's count, speed and settings. |
| Knob 3 | RETRIGGER SPD sets the distance between strokes. At 1/32, two strokes fit a 1/16 step. Try 1/48 for three. A smaller note value means faster repeats. |
| Knobs 4 and 5 | Set SHIFT AREA to BAR or ALL. Turn the on-screen SHIFT control one click to rotate the track a step. Locks travel with their triggers. The physical SHIFT key opens other controls. |
| Knob 6 | TRANSPOSE moves the pitches of the track's steps, as knob 3 does on HOME. An instrument plug-in made for it also moves its own running sequence and the notes you play live. Check the lowest and highest notes after moving a phrase. |

### Repair a loose performance

On SEQUENCE select just the hits to straighten and tap **QUANTIZE**. It zeros offsets immediately. With no targets the operation covers the displayed bar. On an EXTERNAL MIDI or PLUGIN track QUANTIZE opens a dialog instead: choose the grid (1/1 to 1/32, 1/8T to 1/32T) and SWING, then tap APPLY. With no targets it covers every bar. 1/16T moves straight sixteenths onto the beat's triplets, a shuffle. ORIGINAL brings back the timing you played. Hold SHIFT and tap CLEAR to clear every bar of the track's pattern. Compare with a quick SHIFT + BACK to undo. Redo with SHIFT + HOME.

> For a roll that grows into the last beat, give the earlier hat two strokes and the next four faster strokes. Listen for the next kick. Too many repeats can obscure its attack.

## Pattern length and bars {bars}

The 16 keys are a window onto one bar. Selecting a bar moves the window. Selecting it in LENGTH mode changes the music.

1. Press **SHIFT + PATTERN** once for LENGTH, release SHIFT and press **BAR 2**. The pattern becomes two bars. Added space repeats the earlier steps and locks. Press **BACK**.
2. Select bar 2. Remove one kick from the new bar. The steady bar light marks the edit page and the flashing light marks playback. On bar 1 your original beat remains intact.
3. Use **SHIFT + BAR 1 through 4** to reach bars 5 through 8. In LENGTH mode those combinations also set length. To end partway through the last bar, press the step key that should finish that bar while still in LENGTH.
4. In **UTILITY > PLAYBACK > SEQUENCE**, BAR MODE at 4 BARS hides and skips bars 5 through 8. The saved steps return when you choose 8 BARS.

The strip below the position digits shows the bars in the pattern. Solid cells mark the bars that play. Thin lines mark the bars past the end. In CLOUD POP these appear as glass beads and empty rings. A short final bar fills only part of its space. The playing bar lights up and an underline marks the bar you are viewing.

### Copy one event

Hold SHIFT first and tap a source step on HOME or SEQUENCE. Keep holding SHIFT while tapping destinations. You can change bar or track. Release SHIFT to finish. This replaces the trigger, timing, velocity, repeats and locks with their end modes. Copying an empty step erases those details. Leave SCENE, PATTERN and length modes first.

**SEQUENCE FOLLOW** uses AUTO for following in eight-bar mode and staying put in four. ON follows in either and OFF holds the page. When following, select a bar to pin it and select again to release. A held step keeps the page steady while you edit.

**NOTE TRACKS OPEN IN** in the same list picks STEP or ROLL as the view SEQUENCE opens in on EXTERNAL MIDI and PLUGIN tracks. A drum plug-in's track always opens in ROLL.

## Track loops and polymeter {poly}

A three-step figure against four beats keeps changing its point of contact with the kick. DriftOS calls independent track cycles POLYMETER.

@poly

1. Pick a percussion track. Press **SHIFT + PATTERN** twice to reach TRACK LENGTH. Press step **12** to cycle steps 1 through 12. For a region such as 5 through 12, hold the first key and press the last. Leave with BACK.
2. In SEQUENCE hold SHIFT. **Knob 6** sets track LENGTH. **Knob 5** sets RATE, from 1/32 through 1/4 including triplets. Rate is the duration of one local step.
3. **Knob 4** sets RESET for the pattern. FREE lets local cycles cross the boundary. PATTERN restarts them each pass. The bar choices realign them every 1, 2, 4, 8 or 16 bars.

### Choose a direction

On **SEQUENCE > STEP**, hold **SHIFT** and turn **knob 1** for DIRECTION. With a step held or selected, it edits OFFSET instead. Each pattern remembers the direction of each track.

Try four steps with RESET on FREE. FORWARD plays **1 2 3 4** and REVERSE plays **4 3 2 1**. PENDULUM plays **1 2 3 4 3 2**. PING-PONG repeats both ends, **1 2 3 4 4 3 2 1**. RESET PATTERN can cut the return short.

### Hear the arithmetic

With both rates at 1/16 and FREE selected, a 12-step phrase and a 16-step bar start together every 48 steps. That is four turns of the short phrase and three turns of the long one. Change RESET to PATTERN and the short phrase restarts at every one-bar boundary.

> If shortening the pattern puts the track's region outside it, that track plays the whole pattern. Recheck its start and length.

## Conditions and probability {chance}

A condition chooses eligible passes. Probability makes a fresh decision on eligible hits. Use both when a fill should be possible only at a particular point.

1. Enter a snare on step 16. Open SEQUENCE, hold **step 16 first**, then press **SHIFT**. Turn knob 2 to **4:4** and knob 3 to **100%**. Play from the beginning. Listen at the end of pass four.
2. Lower probability to **50%**. That fill now has one chance in two each fourth pass. You may hear it twice in succession eight bars into a run, or miss both opportunities.
3. To change several steps, target them together. Without held or selected steps the same controls change the defaults for that track. Use ALWAYS on a step that should escape the track condition.
4. For speed, stay on TRACK MENU: hold the step and turn **knob 6**, whichever card has the focus. It runs from 0 to 100% and on through 1ST, !1ST, 1:2 and the rest to 8:8.

| 1ST | Play on the first pass after a start or pattern change. Try a crash that announces the new section. |
| !1ST | Play after the opening pass. Leave room for the crash before the hats enter. |
| A:B | Play on pass A of each group of B passes, up to eight. 2:3 lands on passes 2, 5, 8 and so on. |
| 0 to 100% | A missed event skips the note, its parameter changes and its repeats. A 100% setting still observes its condition. |

> Live starts draw again. Offline renders repeat their decisions so a set of stems can line up with its mix.

## Parameter locks {locks}

A parameter lock recalls a control value at a particular step. The ordinary knob setting remains the starting point for the rest of the part.

1. Select the snare on HOME. **Hold its occupied step 13 first** and turn PITCH a little higher. Release. Let the bar run twice. Step 5 should keep its original pitch.
2. Open TRACK MENU > AUTOMATION. Find the pitch lane. Push the selector to enlarge a lockable lane. Select the point and use **CLEAR STEP** to remove it. A push on an occupied point clears it. BACK returns to the lanes.
3. To take off one lock from any page, hold its step, then hold SHIFT and tap the locked readout on the knob strip. With several steps held, that control's lock comes off each of them. The other locks, the trigger and the step's own notes stay. On a second page of knobs that SHIFT opens, a lock with end modes, such as MIX of DYNAMIC EQ, changes its mode instead. Clear that one in AUTOMATION, as in step 2. EXTERNAL MIDI tracks have no lanes for their effects there.
4. For a longer change, hold a step with a mixer lock and tap its locked strip column. Read the end mode under the value. Each tap cycles the available choices.

| STEP | Return at the next local step without a lock for that control. Note-specific changes use this behaviour. |
| LATCH | Keep the setting until the next lock on that control, a transport start or stop, or a pattern or scene change. Try it on VOLUME, PAN, SEND AMOUNT or MUTE. |
| RING | On supported built-in insert knobs, restore the incoming sound while the effect tail keeps the locked setting. Try a long delay on just one snare. |

Built-in rack knobs generally offer all three modes. PLUGIN FX and ANALOG FILTER CTRL use STEP. Editing a value preserves its end mode.

> The order of your fingers matters. Step then SHIFT edits that hit. SHIFT then step starts a copy.

## Motion recording and automation {motion}

A lock is a point. Recorded motion follows a gesture through time. AUTOMATION lets you inspect both on the same track.

1. Tap **MOTION RECORD** in TRACK MENU. Arm REC and play. Turn PAN from the centre to one side and back over a bar. Disarm REC and listen. The lane yields while you move the control and keeps the first movement value in each eighth of a step.
2. Tap **M** on a knob, track or mixer strip to open the recording in **AUTOMATION**. The line shows what plays between steps. Switch the clip off and on to compare.
3. Tap a clip and press **FOCUS** to use all four rows for it. Tap a step to select it. Turn **VALUE** or drag to replace the movement in that step. Other steps keep their timing. Tap **GRID** or BACK to return.

Draw **VOLUME**, **PAN**, **SEND AMOUNT**, **MUTE** or a built-in insert knob across blank steps to change the sound between notes. AUTOMATION adds **PARAM** steps there. These steps play the control changes without striking the pad. A swipe keeps existing triggers. Steps with other dormant locks and tracks running GENERATE keep their rhythm. Undo the swipe to restore the original steps.

### Know what you are erasing

**CLEAR STEP** removes the points in that step. UNDO reverses a whole drag. On a lock lane, CLEAR PARAMETER also clears its matching recording. SHIFT + tap an M badge asks before clearing. The HOME badge covers the track in this pattern.

Record volume, pan, send, pitch, envelope, insert, GRAIN and WAVE movements except FRAME SIZE. Strip targets can write too. The controls of a track's plug-ins record from their own screen, the encoders and mapped MIDI. See [[clips]]. Active MIDI bend, pressure and CC1-4 lanes transmit with triggers. **REC INTO OFF LANE** in PLAYBACK decides whether a new pass enables a disabled lane or leaves it off for later.

## Edit notes in the piano roll {roll}

Use ROLL on an EXTERNAL MIDI or PLUGIN track. Time runs across the page and pitch runs upwards. A vertical stack of notes is a chord.

![Read the three notes at step 1 vertically. They start together. The yellow bar below shows velocity.](images/roll.png)

1. Open **TRACK MENU > SEQUENCE > ROLL**. Tap an empty cell to add a pitch. On the same step add two more, leaving a few rows between them. A step holds up to eight pitches. The AS-1 profile takes one.
2. Tap a note for pitch, bar, step, velocity and length. Tap it again to take its whole chord. A step key takes the chord first, then each of its notes. Turn the selector to walk the notes in time.
3. Turn the knobs below to change what you selected. A chord's notes keep their differences when you turn it as a whole.
4. For a close view, choose **1 BAR** and the BAR keys. Drag vertically to pan. ZOOM + and - centre on the selection. FIT restores the pitch range. ALL restores the full pattern.

| KNOB 2 | Velocity. You can also drag up or down in the VEL lane, or on another chord's stem to change that whole chord. |
| KNOB 4 | Move by a step. A note leaves its chord or joins another. A whole chord goes to a step without notes. |
| KNOB 5 | The gate, the time before release. |
| KNOB 6 | Pitch, a semitone at a time. The chord's other notes stay. |

**DONE** deselects. Double-tap a note to remove it, or push the selector to remove the selected note or chord. Hold **SHIFT** and tap CLEAR to clear every bar of the track's pattern.

## Timing in the piano roll {rolltime}

Each note has its own start, length and velocity, so a chord can be rolled instead of struck. Select a note, hold **SHIFT** and turn knob 4 to move it by a tick, 1/480 of a quarter note.

While **REC** records a pad or MIDI key on a note track, its note's bar grows in the roll until you let go. The note keeps the time you played it and the length you held it, to a tick or closer.

### Quantize and return

1. Select a step or targets, or nothing to take every bar. Tap **QUANTIZE**. On these tracks it opens a dialog.
2. Tap the grid, 1/1 to 1/32 or 1/8T to 1/32T. Set SWING from −50 % early to +50 % late. Tap **APPLY**. CANCEL or BACK leaves the notes alone.
3. Listen, then try another grid. It starts from the timing you played. **ORIGINAL** puts the notes back there, also after recording on a QUANTIZE grid.

A note stays put when the step it should move to is full, already plays that pitch or has locks of its own.

### Shift the whole part

With no note selected, knob 1 moves the pads' AREA through the scale and knob 4 rotates the pattern. Hold SHIFT for ROTATE on knob 1 and TRANSPOSE, for every note of the pattern, on knob 4. POLYMETER's knobs are on STEP.

> PLAY starts on the pattern's first step and skips it when it begins early. One note of its chord therefore goes no earlier than the step; the whole chord can. RETRIGGER repeats the whole chord. A note that starts later than the next repeat is heard only after the last one.

## Copy in Scene Manager {manage}

Use SCENE MANAGER when you need to move a larger piece of music. Make a second pattern now, before building a song.

1. Press **SHIFT + SCENE** or tap the scene and pattern display. Open **PATTERN**. Turn to the current scene and push to enter its patterns. Focus pattern 1. Choose **COPY**.
2. Focus an unused pattern 2 and choose **PASTE**. Check the destination first. Push to select it for playback. With touch, tap a scene to see its patterns, then tap a pattern once to switch to it. A blinking choice is waiting for its boundary.
3. Return HOME and change the last beat of pattern 2. Switch back to pattern 1 to check the original. The two beats share the scene's sounds.

### What the clipboard carries

| PATTERN | At scene level, name or colour a scene, choose SCENE BPM, or copy a whole scene. Inside, copy a pattern. SHIFT + PASTE swaps like items. DELETE resets the chosen item. |
| SEQ. | Set the pattern and range with the knobs or grid. BAR LENGTH takes any number of bars from 1 to the pattern's length, or to 4 in a shorter pattern. Push the selector to alternate between moving across bars and down tracks. COPY, PASTE or DELETE affects that range. A paste can wrap. A line marks the step being played in the pattern that is playing. |
| TRACK | Pick a scene and a pad. Choose one track or ALL, then decide on INCLUDE SEQUENCE before copying. Paste into the same number of tracks. |

**PROJECT > COPY CURRENT SCENE TO** is the quick route for a whole scene. Confirm the destination. One undo restores it. Your clipboard remains available.

## Chains and follow actions {chain}

A chain loops the patterns you hold. A follow action tells DriftOS what to do after a chosen number of passes.

In **UTILITY > PLAYBACK > SEQUENCE**, set PATTERN SWITCH to RESTART from the beginning or CONTINUE in phase. SCENE BPM decides what a scene with its own tempo does when you switch to it. APPLY takes that tempo and is the default. ASK lets you choose USE, KEEP or CANCEL before the switch, whether you pick the scene on screen or with the step keys. IGNORE keeps the current tempo. Songs use the tempo of their rows.

### Conduct from the step keys

Press PATTERN. Hold keys 1, 3 and 4 together. Those patterns loop from left to right, marked in dim white, and play on when you let go. For the order you pressed them, set **CHAIN ORDER** under **UTILITY > PLAYBACK > SEQUENCE** to ORDER HELD. While stopped the choice is immediate. During playback PATTERN QUANTIZE sets the switch boundary.

While the chain runs, SHIFT + a pattern key schedules that pattern next. A member continues the chain from there. An outside choice visits once and returns to the next member. A plain pattern choice ends the chain. Press PATTERN to return the row to ordinary use. For a scene change, press SCENE, choose the scene number, then the pattern number.

### Let a section make the choice

In **SCENE MANAGER > PATTERN**, focus a scene or enter its patterns. Hold SHIFT. Knobs 3 through 6 set **FOLLOW**, **COUNT**, **CHANCE** and **GOTO**. Count 1 to 64 plays or, for a scene, continue into bars. Try NEXT after four plays at 100%. For a single track, use the TRACK tab and knobs 3 through 6.

Choose NEXT, PREV, FIRST, LAST, RANDOM, OTHER to avoid the current choice, or GOTO for a specific destination. Scenes and patterns can STOP. OFF disables the rule. Changes land at the pass end. A chain counts as one pattern and a follow action ends it. Your own choices and song playback take priority.

## Build an arrangement {song}

An arrangement is a set of instructions for visiting patterns. With two one-bar patterns you can build an eight-bar song in three rows.

@song

1. Tap the musical note on HOME to open **ARRANGER**. Turn the selector to **END OF ARRANGEMENT**. Push to insert the current scene and pattern or turn a row knob to append.
2. Use knobs 1 through 4 for **SCENE, PATTERN, REPEAT and BPM**. Set the first row to scene 1, pattern 1, four repeats. Keep the tempo inherited. Add pattern 2 twice, then pattern 1 twice. Read POSITION and LENGTH to check the result. Rows with an explicit BPM set the tempo when entered.
3. Turn **ARRANGEMENT** on. Press PLAY from the start or use **SHIFT + selector push** on a row to rehearse from there. REPEAT on the playing row counts its passes, from 1 / 4 to 4 / 4. Set **SONG END** under UTILITY > PLAYBACK for stopping or looping.
4. Turn ARRANGEMENT off to resume manual pattern changes. Save the project. To make an audio file of the song see [[render]].

### Revise the form

SHIFT + turn moves a row. COPY then PASTE inserts before the focus. SHIFT + COPY duplicates. DELETE removes a row. The list can hold 999 rows with up to 99 repeats each. Knobs 5 and 6 control headphones and master, so watch your level when reaching for BPM.

You can edit the list while the song plays. The playing row keeps its pass count when you turn its REPEAT or when you insert, delete or move rows around it. If you delete the playing row, its pattern plays to the end and then the row now in its place starts. UNDO before that point lets the row play on. When no row follows, **SONG END** decides whether the song stops or loops. If you delete every row, the pattern keeps looping and UNDO starts the song from row 1 at the next pattern end.

# Generate rhythms

## Preview a generated rhythm {generate}

Select an unused track with a short sound. Tap **GENERATE** on TRACK MENU, open SEQUENCE > GENERATE, or use SHIFT + the strip's HOLD button from anywhere. BACK returns to where you came from. The next page, [[rhythms]], has ready-made ones.

![Five generated hits in sixteen steps. The rows along the bottom compare the stored sequence with the output.](images/generate.png)

1. Start with **EUCLID**. Set HITS to 5, LENGTH to 16 and ROTATE to 0 with knobs 2 to 4 on the RHYTHM tab, or tap minus and plus. Tap GEN OFF or the centre of the ring to enable it. With no other modifiers you hear steps 1, 5, 8, 11 and 14. Five evenly distributed hits cannot divide sixteen perfectly. Listen for the longer gap.
2. Turn ROTATE or drag the wheel to move that gap. LENGTH 0 follows the track loop. A shorter cell repeats inside the loop.
3. Prefer the selector? Turn it to step through the controls on the screen. The step cells on TRACKS are touch only. Push to press a key or take hold of a value, turn to set it, then push again or press BACK to let go. SHIFT + turn jumps from group to group.
4. Try the three routes against a few manually programmed notes. **PLAY** uses the generated positions and picks up programmed details where they meet. **GATE** keeps only written hits that coincide with the generator. **ADD** keeps written hits and fills gaps.

## Pick a rhythm from the library {rhythms}

GENERATE knows 84 named rhythms from around the world. Each one shows its pulses, so you can read it before you hear it.

1. On the **RHYTHM** tab tap **LIBRARY**. Pick one of the eight pages, then tap a rhythm. With GEN on it plays at once.
2. Turn knob 1 to run through all of them, page after page. With the selector, take hold of the library and turn.
3. Tap BODY, ECHO, GHOST or HALF to hear another part of the same rhythm.

| BASICS | FOUR FLOOR, BACKBEAT, OFFBEAT, GALLOP and other everyday patterns. EUCLID and RANDOM are here too. RANDOM gives each position a HITS divided by LENGTH chance. |
| AFRICA, CARIBBEAN | Bells and claves such as BEMBE, GAHU, SON and RUMBA. |
| SOUTH AMERICA | SAMBA, BOSSA and their neighbours. |
| MIDDLE EAST, EUROPE | MAQSUM and its relatives, BULERIA, and the uneven dance metres. |
| SOUTH ASIA, EAST ASIA | KEHERWA, JHAPTAL and SEMACHI among others. |

A named rhythm has its own count and length, so those keys dim.

### Rhythms that do not count in sixteen

A 12-pulse cell such as BEMBE repeats its first four pulses in a 16-step loop. RUCHENITSA counts seven, AKSAK nine and JHAPTAL ten. Set the pattern or the track's loop to a multiple of the rhythm's length to hear it go round whole.

## Shape the generated pattern {woggle}

A repeating figure can change its accents without losing its identity. Start with one named rhythm. Add a moving control only after you can clap the original.

| PART | BODY plays the cell. ECHO shifts it half a cycle. GHOST uses the spaces, except on an empty or full cell. HALF thins it while keeping the first hit. |
| FIXED, REACT | On MOTION choose REACT to keep the hits. FIXED also stops the part answering its neighbours. Start with SON, WOGGLE 45%, RATE 1/4 and SEED 01. Listen to accents and small timing changes. The first pulse stays anchored. RANDOM can still redraw hits. |
| EVOLVE | WOGGLE moves the hits. Tap HITS, ROTATE or VEL beside the scope to connect it and drag its bar for the depth. HITS alters density, ROTATE turns the cell and VEL shapes velocity accents. WOGGLE scales all three. They start connected. |
| INPUT | STEPPED holds each new value. WOGGLED follows a moving curve. SMOOTH controls settling time and DISTURB changes its excursion. Watch the trace while listening. |
| CLOCK | SYNC follows tempo from 1/16 to four bars. Tap the clock key for FREE and set 0.05 to 20 Hz with knob 6. The modulation then has a fixed speed in seconds. |
| DRIFT | Moves played hits early or late by up to half a step, even with WOGGLE at zero. A roll moves with its parent note. Start small against an unchanging kick. |

**SEED** 1 through 16 repeats a track's random sequence from the same start. LINK at zero shares a stream redrawn on PLAY. The green loop icon means the hits repeat; the colour-shifting die means they can change. Tap it to see what can change them. CLEAR takes WOGGLE, DRIFT and FUNKY ROLL off in one undo.

## Let the parts answer {kit}

A linked kit can leave space for its neighbours. A programmed rim shot can tell a generated conga where to reply.

1. Enable GENERATE on a kick, snare and hat. Open the **KIT** tab and tap **LINK ACTIVE GEN**. It reads **LINK GEN** on a track that also has the DRUM MACHINE key. AUTO uses the sample names. Tap another role, or turn knob 1, if the suggested part seems odd. A second drum of the same role gets a variation.
2. Choose BODY on RHYTHM and REACT on MOTION. On **FEEL**, drag the snare's ACTIVITY near 50 and then 75. Listen for the quiet extra notes. Programmed tracks still participate when their generators are off. Muting an open hat can invite a closed hat into its place.
3. On **KIT**, choose a programmed source under **LISTEN TO**. The part starts on **ANSWER**. WITH reinforces the source, ANSWER looks for the next gap and AVOID leaves its position clear. AUTO hands the decision back to the kit. Drag RESPONSE to change how strongly it reacts.
4. On **FEEL** or **JAM**, tap the bottom grid to pin a position, force a rest or release it. This override repeats every 16 local steps. On the other tabs the grid edits your programmed steps. FIXED repeats one bar, REACT responds to neighbours and plays the four-bar phrase, and EVOLVE also lets WOGGLE move the hits.

### Control the conversation

Knobs 5 and 6 are WOGGLE and RATE on most tabs, with SEED and CLOCK on SHIFT. NOTES has knobs of its own. On FEEL and JAM, knobs 1 to 4 are GROOVE, FUNKY ROLL, ACTIVITY and POCKET, and SHIFT gives ROTATE, MAX COUNT, RESPONSE and DRIFT. Knob 6 is KIT STYLE there and, with a style, knob 5 is MORPH. POCKET shifts placement in milliseconds. Choosing a rhythm retains the role. ROLE BEAT on KIT recalls its suggestion. Set one role OFF or use UNLINK ALL for the scene.

## Play a whole kit on one track {drummachine}

One PLUGIN or EXTERNAL MIDI track can play the whole generated kit, each drum on its own note. Use it for Foundry, or for a drum machine at the end of a MIDI cable. The TORAIZ AS-1 plays one note at a time, so a track with that preset has no DRUM MACHINE key.

![DRUM MACHINE on a Foundry track. The kick is selected, so the wheel and the steps are the kick's.](images/drummachine.png)

1. Load Foundry on a PLUGIN track, or give an EXTERNAL MIDI track the channel your drum machine listens on. Open GENERATE and its **KIT** tab.
2. Tap **DRUM MACHINE**, then **GEN OFF** to turn the generator on. Pick a KIT STYLE on BEAT.
3. Tap a drum. It sounds while the pattern is stopped, and the wheel and the steps show its part.
4. If the wrong sound answers, change its **NOTE**. AUTO finds notes by the names of the plug-in's pads. An EXTERNAL MIDI track gets the General MIDI drum notes.
5. Tap **KICK ON** to rest the kick. Every drum has its own switch.

| STEPS | A tap adds or removes the selected drum's note. ADD and MY PARTS play your notes with the kit. PLAY replaces them. GATE plays only the drums that fall on your steps. |
| PERC | ROLE BEAT plays the style's percussion, MY RHYTHM the rhythm you pick on RHYTHM. |
| WRITE STEPS | Writes all eight drums into the pattern as notes you can edit. |

## Give the kit a groove {kitstyle}

One choice sets how every linked part plays together. Try it on a kick, snare, closed hat and open hat.

1. On **BEAT** tap a **KIT STYLE**. A new kit starts on ORIGINAL, the plain generator. Any other style brings GROOVE to 50% and FUNKY ROLL to 25%.
2. On **FEEL** raise **GROOVE** with knob 1 for stronger accents, late notes between the beats and soft ghost strokes. Step 1 stays put.
3. Choose REACT on MOTION. From GROOVE 40% the kit holds its bar and leans into the turn at the end of every fourth. BEAT 1 of DRIVE and CLAVE, and a few other beats, also answer in the second. FIXED repeats one bar.

| HATS | An open hat in the closed hat's gaps over a tight kick and snare. |
| DRIVE | Four on the floor. |
| SHUFFLE, LAZY | One swings, the other sits behind the beat. |
| HALF TIME | The backbeat lands on three. |
| CLAVE | Builds the kit around the named rhythm one of its tracks plays. |
| NEW JACK | Hard triplet swing with a clap on the snare. |
| TRAIN | Rolls in two on soft, accented snare strokes. |
| BOOGALOO | A Latin kick and bell. |
| FUNK | One drum at a time, with ghost strokes all around the backbeat. |
| ELECTRO | A drum machine for breakers: broken kick, clap, running hats and cowbell, dead on the grid. |

A named rhythm keeps all its strokes, with accents that follow its long and short gaps. From GROOVE 70% hats, percussion and toms add a soft stroke at the end of its longer gaps. A track you have not used GENERATE on joins the kit already playing.

## Change the beat, keep your parts {beats}

Every style but ORIGINAL has six named beats and 32 kit seeds, each with its own kick, backbeat, hats and percussion. Morph between any two, around anything you wrote yourself.

1. Open the **BEAT** tab and pick a KIT STYLE. ORIGINAL has no beats, so its tiles stay blank.
2. Tap a tile for BEAT A. Set **TILES SET** to BEAT B and tap another.
3. Tap **KIT SEED** for a new beat on every part at once. Tap again for the next, or hold SHIFT to go back.
4. Drag **MORPH**, or turn knob 4, to walk the kit from one to the other a step at a time. Percussion goes first, then the hats, the kick and the backbeat.
5. **AUTO MORPH** goes there and back by itself over 4 to 32 bars. Moving MORPH takes over again.
6. Set **CHANGES** to THIS PART to change the hats and keep the drums.

### Play with your own parts

With **MY PARTS** on, tracks that have steps play them as you wrote them, and the generated parts fit around them. The clap joins your snare, the kick stays off it (DRIVE keeps its four), the hats share the steps, and percussion answers in the gaps. GROOVE can add soft strokes around them and a turn at the end of every fourth bar. Turn GEN off on that track to keep it bare. The kit still listens. MORPH hands your tracks over to BEAT B and back. With MY PARTS off, PLAY uses the generated part in place of your steps. The steps stay in the pattern.

| SNARE | Your snare on step 9 brings the clap to it and keeps the kick off it, except in DRIVE. |
| HATS | Closed hats, open hats and shakers share the steps you leave them. |
| PERCUSSION | Toms and percussion answer in the gaps. |
| ADD | Your steps stay and the generated part fills in around them. |

## Give the kit a bass and chords {melody}

A track can play a bass, a lead, chords or a techno riff in the kit. They follow the KIT STYLE and share one key.

![CHORDS in E minor. The tiles name the four bars of the phrase and the roll shows one of them.](images/melody.png)

1. Set up a kick, snare and hat with a KIT STYLE. Select a track with a bass sound, open **NOTES**, tap **BASS** and turn GEN on.
2. Set **KEY** to your song's key. SCALE starts on the style's own. A MASTER KEY sets both.
3. On two more tracks, tap **CHORDS** and **LEAD**. They join in the same key, over the same four chords, and follow MASTER KEY.
4. To change a chord, tap its bar and a degree from **I** to **VII**. STYLE undoes it.
5. Try another **LINE**, then raise **MOVEMENT**. **LENGTH** goes from short stabs to held notes.

| BASS, LEAD | One note at a time. The bass stays with the kick, except in DRIVE, CLAVE and TRAIN. |
| TECHNO | A percussive riff for a strange sound, off the kick and backbeat. MOVEMENT 0 is one note. |
| CHORD SIZE | Fifths to ninths. The AS-1, slices and TIME STRETCH get only the root. |
| SAMPLE NOTE | The note the sample holds, on a Sample track. |

MORPH brings in BEAT B's chords, FILL leads into the next chord and STRIP BACK drops to the drums. PLAY puts the line in place of the notes on your steps. MY PARTS keeps yours. **WRITE STEPS** writes the line as steps to edit. A pattern of 64 steps holds all four chords.

## Perform and save a variation {jam}

Make a four-bar conversation, rehearse a fill and decide which changes should survive the performance.

| TRACKS | Switch banks of eight. Tap M to mute, a name to select or the percentage to change chance. SOURCE STEPS shows the first 16 positions before chance. LAST BAR PLAYED folds actual hits into 16 columns. Tap a cell to edit a step or generator pin. |
| PHRASE | On JAM, tap a shape for each of the four bars. Try BODY, BODY, ANSWER, FILL. BREAK opens space. The phrase plays on REACT and EVOLVE, and editing it on FIXED switches to REACT. BALANCE changes density and roll strength. |
| JAM | Hold a gesture or LATCH it. Strip Back leaves the kick, the backbeat and an offbeat hat. Lay Back keeps the kick in place and drops the rest behind it. In Trade Hits the closed hat keeps time while the other parts answer the kick and snare. Turnaround runs into the next bar at the end of every bar. The strip adds temporary rolls. FILL queues one bar that builds through its second half. |
| CATCH BAR | Repeats the last complete sequenced bar with its timing and rolls. Current sounds, locks and mutes still apply. RELEASE BAR, stop, changing patterns or leaving GENERATE ends the hold. You can still open TRACKS for its mutes. |

**FUNKY ROLL** with GROOVE up puts rolls where a drummer would: hats into the backbeat, percussion in reply, and snares on their ghost strokes only. Swung kits roll in triplets. Every roll keeps strict time, and one that builds lands on the next step. The kick and the open hat stay single. Higher settings add more places, then longer rolls. With GROOVE at zero it starts with doubles, triples become possible at 40% and four-stroke pickups at 75%. Busy neighbours shorten the space. GATE adds no rolls. A manual count takes priority. A manual speed edit evens out a printed roll.

**WRITE STEPS** commits the current cycle inside the active loop and BAR MODE. Release temporary gestures first. Check the plus and minus counts. Removed notes lose locks. PRE LFO shows the result before live step modulation. Writing resets DRIFT and, on FIXED and REACT, WOGGLE. GROOVE stays on and leaves the written steps as they are. Switch GEN off to judge the stored steps. One undo reverses the write.

### Drive a plug-in that has its own sequencer

Some PLUGIN instruments, Slink among them, play a pattern of their own. Turning GENERATE on hands the plug-in the track's notes. Turning it off gives the plug-in its pattern back, unless the track has steps for it to play or the project was closed in between. If the plug-in is set to its own pattern while GENERATE is on, the key above the wheel reads **PLAY SLINK BY NOTES**. Tap it.

# Sample playback

## Find a file and audition it {browse}

Choose sounds in **BROWSE** and manage files in **FILES**. Both use the same preview monitor.

![Green PREVIEW means you’re auditioning a file. Push the selector to load it.](images/browse-track3.png)

1. Select a Sample track on HOME. Hold SHIFT and push the selector. BROWSE opens at the linked file or the last view for an empty track. Use **ASSIGNED SAMPLE** to find the file again.
2. For a search across locations, set **FILTER TYPE** to TEXT, enter part of a name and tap GO. Results can persist when you leave. Choose FOLDER to return to the tree.
3. **SORT** by name, size or newest. Drag to scroll. Enable PREVIEW. On SP-16 use **SETTING > PREVIEW MONITOR > HEADPHONES** to keep previews out of MAIN and resamples. Without a headphone bus they play on MAIN.
4. Set **LOAD TO**. TRACK loads one file. SLICES resets the slice layout. FOLDER TO TRACKS fills tracks from this one onwards. In a search, only matching files in the chosen folder load.

### Library locations

Browse Samples, Recordings, RenderedAudio and other mounted locations. Preview or load WAV, AIFF, FLAC and MP3. Hidden files stay hidden. You can browse during loading.

Samples longer than 40 seconds play from the drive. See [[storage]].

> **UNLOAD TRACK** in SAMPLE ACTIONS clears a pad for a new take. **MOVE TO TRASH** acts on the file itself.

## Set the part that plays {playback}

In TRACK MENU > PLAYBACK place the first sound at S. L decides where the second trip begins. E decides where the trip ends.

@wave

1. Tap the waveform to hear it. Move **START** to just before the attack. Set **LENGTH** to put the end marker after the useful part. END is START plus LENGTH.
2. Turn **LOOP** on and put **LOOP START** in the steady middle of the sound. The first pass includes the attack. Subsequent passes return to L. To hear the attack every time, bring L back to S.
3. Choose **ONE SHOT** to launch with a tap, **GATE** to let the pad's release end the note or **TOGGLE** to start and stop with separate hits. Try GATE and a long hold on a looping vowel.
4. Turn **PITCH** to transpose. **REVERSE** changes direction during OFF, RESAMPLE and GRAIN playback. MASTER TEMPO and TWO BAND change on the next hit. WAVE builds its own oscillator and ignores reverse.

> A clean loop needs a similar tone and level on both sides of the join. A zero crossing helps with clicks. It cannot turn two different chords into the same chord.

## Zoom and edit the waveform {zoom}

A waveform draws pressure changes over time. A frame is one instant of audio across all channels. Zoom in until the cut you hear is also the cut you see.

| Navigate | Turn the selector or use the minus and plus keys to zoom in time. SHIFT + turn changes height. Slide the overview window to pan. Drag its ends to change magnification. Double-tap for a close view, then again for the whole sound. |
| Aim | Touch a marker or its line. The filled flag becomes the zoom centre. Tap it again or pan to release it. Drag slowly and use the enlarged view under your finger. |
| ZERO SNAP | Looks for a nearby crossing of the centre line within 10 ms. A knob advances to the next crossing. This shared waveform switch starts on each session. |
| GRID SNAP | On PLAYBACK it takes precedence and uses the equal or edited slice grid. Turn it off for free placement. It starts off for a fresh session. |
| Fine placement | With GRID SNAP off, hold SHIFT to bypass zero snapping. A knob moves one frame per click. A drag travels an eighth as far. |
| Undo | Use UNDO under the overview. Hold SHIFT for REDO. Read the named edit to confirm which operation was reversed. |

### Diagnose a late kick

Zoom in around S. If you see a flat stretch before the first large peak, move S closer. If the click at the front vanishes, you went too far. Move back a few frames. Only change sequence OFFSET after the sample itself starts cleanly.

## Match a loop to tempo {stretch}

The project tempo tells the band how fast to play. The source tempo tells DriftOS how fast this particular recording used to be.

| OFF | Natural sample playback. Pitching up also shortens the sound. Use it for most individual drums. |
| RESAMPLE | Changes speed to follow tempo. A faster project raises the pitch like speeding up a record. The recording source called RESAMPLE is a separate function. |
| MASTER TEMPO | Changes duration with independent pitch. Try it first for a phrase with a known tempo. |
| TWO BAND | Uses longer pieces for bass and shorter ones for treble, aligning at attacks. Try it on a mixed drum and bass loop. Pitch can move an octave either side. |
| GRAIN and WAVE | Turn the recording into a cloud of fragments or a pitched oscillator. See [[grain]] and [[wave]]. |

### Correct a loop running at half speed

Select an exact bar in **SAMPLING/EDIT > EDIT**. Set BAR to 1 or set BPM directly. For four beats taking two seconds, the source is 120 BPM. The correction applies to this track, preserves a compatible stretch mode or selects MASTER TEMPO, and leaves other pads alone. Use **PAD PLAYS SELECTION** if this should also become the playable span.

**AUTO BPM** returns to file information or estimation. DriftOS uses stored BPM, then bar count. With neither available, the time of the playable loop supplies the duration estimate. A file with valid bars and tempo metadata can enable MASTER TEMPO on an empty pad. A replacement keeps the existing stretch choice.

## Shape the volume over time {amp}

The amp envelope sets how the volume changes during a note. Use it to soften a sharp attack or let a short sound end without a click.

@env

1. Open **AMP ENVELOPE**. Listen to a sustained sound. Drag **A** right to lengthen ATTACK. Drag it vertically to change VELOCITY. A slow attack lets every hit fade in, also over the hit before it.
2. Adjust **HOLD** with H. **RELEASE** controls the fade out. Drag to the right limit where infinity is available. The source must still contain audio or loop for a long envelope to be audible.
3. Turn on **SYNC** to measure times in note values. Open **SETTING** for attack and release curves and retrigger behaviour. The playhead dot shows the last hit moving through the shape.
4. Hold SHIFT and use knobs 3 and 4 for **AMP DECAY** and **SUSTAIN**. Decay brings the initial level down to the sustained level. OFF restores the simpler attack, hold and release shape.

**Velocity and looping.** A one-shot track keeps its velocity setting when you load a sample. Switching LOOP on disables velocity. Switching LOOP off enables it. You can override either choice in TRACK SETTING.

**Try it.** On the hat, shorten the release until each step is distinct. On the snare, lengthen it until the sound runs into the next hat. Compare at the same volume. For the second envelope that can move a filter or another control, see [[modenv]].

## Sound modes {sound}

UTILITY > AUDIO > Sound Mode is saved with the project. Audition the same pattern at several pitches before committing to a character.

### Drift

Use the general playback engine for a new beat. For MASTER TEMPO, the machine's STRETCH ENGINE preference chooses WSOLA, which joins similar sections of audio, or TWO BAND. This choice also affects offline renders in Drift and 2000. Set TWO BAND directly on the track to make that choice travel with the project.

### SP16

OFF and RESAMPLE mimic the instrument's playback behaviour. Downward pitch shifts darken and reduce level. OFF loops need at least 128 frames. RESAMPLE ranges from a quarter to four times speed. MASTER TEMPO uses its own splices at half to double speed. The internal RESAMPLE recording follows the selected OUT 1-2 pair and its mute gate at half level. The main sum bypasses the optional soft limiter here.

### 2000

Sample playback uses linear repitching and a different amp envelope. LEVEL, ATTACK and DECAY run from 0 to 100. START places decay after the attack. END times it near the sample's end. SETTING adjusts velocity influence on attack and level. TUNE runs from -120 to +120 in approximately ten-cent increments. The same stored controls can sound different when you switch modes.

> A one-shot with 30 ms or less left at its playing pitch can be silent in 2000. Lengthen it, tune down or switch mode. Check the warning in PLAYBACK, SLICE or AMP ENVELOPE.

## Granular playback {grain}

A grain is a brief, windowed piece of audio. Overlap many grains and you can hold a single instant of a sound in the air.

![Hold SHIFT to see the six GRAIN controls along the bottom of PLAYBACK.](images/grain.png)

**Find a texture.** Start at SPEED 32 for normal travel. Reduce it to 0 to stay in place. Negative values travel backwards. PITCH still sets the speed inside each new grain.

**Turn it around.** REVERSE starts at the end of the region and plays every grain backwards. With REVERSE off, a negative SPEED only changes the direction of travel, so each grain still plays forwards. With REVERSE on, SPEED 0 stays at the end of the region and a negative SPEED travels forwards.

**Shape the cloud.** SIZE sets fragment duration. DENSITY changes how many overlap. JITTER varies the gaps between them. If you hear a regular buzz, introduce a little jitter before changing pitch.

**Widen it.** SPRAY draws from nearby times, reaching up to three seconds away. SPREAD scatters pitch and stereo position. Bring these up separately on a voice. First the syllables get mixed up, then the singer becomes a crowd.

## Wavetable playback {wave}

Set TIME STRETCH to WAVE. Instead of travelling from the start to the end, the player repeats a tiny shape at the pitch of your note.

![Hold SHIFT on PLAYBACK for the WAVE controls. Each column corresponds to one encoder.](images/wave.png)

1. Choose a region that changes tone over time. Set **SCAN** and **DETUNE** to zero. Sustain a pad and turn **POSITION**. Each location supplies a different short repeating frame.
2. Compare **MORPH** at 0 and 127. At zero you hear the nearest frame. At maximum, neighbouring frames crossfade as you move.
3. Turn SCAN above zero for continuous travel or below zero for backwards travel. The last frame wraps to the first. **FRAME SIZE** rebuilds the table. It changes detail while preserving the pitch reference.
4. Increase DETUNE to hear two slightly different pitches spread left and right. Lower **TONE** to roll away high frequencies. Try modulating POSITION slowly with the LFO.

### What changed about playback?

The track region supplies the table. Ordinary looping, reverse, individual slice choices and per-step start and length changes do not drive it. End the note with the envelope or transport. All six GRAIN controls and all WAVE controls except FRAME SIZE accept locks and modulation.

# Capture and slice

## Record an input {take}

Choose an unused Sample track and open TRACK MENU > SAMPLING/EDIT. This page records sound. A pad strike here still does the job of the current pad mode.

1. Connect a line-level source to INPUT. Tap **SOURCE** or use knob 1. Pick LINE IN for stereo, L or R for one side, or an available USB pair or channel. For the whole mix playing inside DriftOS, use RESAMPLE. For a single part of it, choose **ONE TRACK** and a track from TRACK 1 OUT to TRACK 16 OUT. Keep the return out of its own input.
2. Play the loudest phrase. Watch the INPUT meter. Reduce the source level if it overloads. MONITOR LEVEL changes how loudly you listen. SOFT LIMITER can restrain peaks, but cannot repair an overloaded input.
3. For a free take, set **REC QUANTIZE** off with SHIFT + knob 3. Set REC THRESHOLD off for an immediate start, a level from -60 to -20 dB to wait for sound, or PLAY to wait for transport. Watch the standby message.
4. Use **REC LENGTH** for a timed take of up to eight bars. To align the start instead of using threshold, choose REC QUANTIZE at 1, 2, 4, 8 or 16 beats. Arm REC ahead of the chosen boundary.
5. Press **REC**. The waveform grows while recording. Press REC again to finish early or leave standby. Listen before choosing SAVE CHANGES. Keep the **.wav.dat** tempo file beside its WAV on bar-length takes.

**Play while it records.** Once REC is armed or running you can go to other tracks and pages, and change scene. The take goes on and lands on the track and scene where you pressed REC. HOME marks the track, and the top line shows **ARMED T04** or **REC T04** on every page. Tap that label to return to the take, then press REC to finish it or choose DROP THE TAKE. Once a finished take is saved or discarded, BACK returns to the page and track you left. With REC LENGTH off a take ends by itself after 32 seconds. Only one of these takes runs at a time, and its SOURCE stays fixed until it ends. On other pages REC still records steps.

> RESAMPLE takes the whole mix, with any sound you audition on another page. The input is not heard while SOURCE is RESAMPLE or a track, so a microphone stays out of the take, even with INPUT MONITOR on in LIVE SAMPLING. To record an input with the mix, play it through a THRU track ([[thru]]). To keep auditions out, set **SETTING > PREVIEW MONITOR > HEADPHONES** in BROWSE.

> For a clean resample, first mute anything you want to exclude. Record a short test and listen with the original parts muted so you hear the recording only once.

## Selection, pad or file? {selection}

Drag across a waveform in SAMPLING/EDIT. You have drawn an editing selection. Hit the pad and you can still hear the old region. That separation lets you compare the two.

![Use the waveform to select a region. Audition it before changing what the pad plays.](images/sampling.png)

| Hear a possible edit | Tap the selection to audition. Enable LOOP to repeat it as you move the ends. The selection initially covers the whole sample. Knobs 4 and 5 refine its boundaries. |
| Play that span | PAD PLAYS SELECTION sets the track's PLAYBACK region. TO PAD puts the selection on another track sharing the audio. Check the destination before replacing a sound. |
| Make a shorter copy | TRIM writes the selection to Recordings and assigns it, adjusting the slice points and region locks. AUTO TRIM removes quiet ends. |
| Keep the full take | SAVE CHANGES on a temporary take opens SAVE RECORDING. Keep its name to retain the take in Recordings or enter another to write a copy. |
| Export just the span | EDIT > SAVE SELECTION writes to Saved/<project>/ in your samples. A saved sample's SAVE CHANGES also opens this dialog. SAVE keeps the pad assignment. SAVE & REPLACE loads the saved file. |

**DISCARD** restores the old pad. A file that might already be used by a different pad, project or recovery copy can remain on disk.

## Repair, reverse or stretch {edit}

Use SAMPLING/EDIT > EDIT for changes to the audio itself. Start with a saved source and listen at the same listening knob position before and after each operation.

| Normalize | Scales the peak to full level for the selection or entire sample. Quiet background noise rises too. Use a whole-file pass if changing the loudness of one region would cause an awkward jump. |
| Fade in or out | Ramp the selected region up or down. Select just the tail to soften a cut. A fade over the whole file can remove the impact you wanted to keep. |
| Silence | Replace the selection with silence while keeping its duration. Useful for a cough before a vocal entry. Trimming would move the entry. |
| Reverse selection | Read the highlighted part backwards into a new file. Compare with the reversible REVERSE playback switch on [[playback]]. |
| Snap ends to zero | Move the two ends near crossings to reduce discontinuities. Check the timing again if the loop must be exactly one bar. |

### Make a slow cloud with PAUL STRETCH

Select a short cymbal. Choose **EDIT > PAUL STRETCH**, try STRETCH 4x and a small WINDOW. Larger windows soften the attack. Tap RENDER, check duration, sample memory and disk space, then name the result. The range is 1x to 16x. A three-second sound at 8x becomes 24 seconds.

The track loads the new WAV with playback stretch off. Its region data scales with the result. Undo restores the track and leaves the file in Recordings. In EDIT SLICES this process takes the place of reverse, pitch and tempo matching.

## Live sampling {live}

SHIFT + TRACK opens LIVE SAMPLING on the current scene. Empty Sample tracks have a red frame. Red take names mean there is still work to save.

![Choose a red frame for a new take. The bottom strip controls the selected track.](images/live.png)

1. In PLAY or TRACK mode, choose an empty track with knob 1. Use **SHIFT + knob 1** to choose SOURCE for this track. INPUT MONITOR starts off. Enable it with knob 6 if needed and set its level with SHIFT + knob 6.
2. Set RETRO off, REC LENGTH to 4 BEATS, LOOP AFTER REC on and REC START to BAR. Start playback. Strike the empty pad before beat one. Recording starts at the boundary. Play a one-bar phrase.
3. Let the window finish or hit the pad again to end it at the next PATTERN QUANTIZE boundary. Listen to the loop against the beat. Push the selector or tap the framed track for waveform view. Use NUDGE to shift the window. The recording keeps a beat of margin on either side.
4. Use SAVE for the selected take. In waveform view **RENAME**, **NORMALIZE** and **SAVE ALL LIVE TAKES** help finish the session. The last command includes other scenes. UNLOAD restores the previous assignment.

### Choose when to begin

With **RETRO** off, tap **REC LENGTH** or turn **SHIFT + knob 2** for **REC START**: **FOLLOW PATTERN**, **FREE**, **BEAT**, **BAR**, or **BAR 1–8** (waits while stopped; for example **BAR 5** + **16 BEATS** records bars 5–8). The take keeps the choice made when armed. Lengths run from 1/4 to 32 beats, **MANUAL** or **TRACK CYCLE**; unsaved takes block track edits, swaps, undo and IMPORT SCENE until saved or unloaded.

## Sample one track {onetrack}

Sing into a vocoder or play a synth part and keep just that part, with every other track still running.

1. Select an empty Sample track. Tap **SOURCE**, choose **ONE TRACK** and pick the track to record, for example TRACK 5 OUT. SHIFT + knob 1 reaches the tracks after RESAMPLE.
2. Set REC START to BAR and choose a REC LENGTH, or MANUAL to stop by hand. Start playback and hit the empty pad. The take starts on the next bar line.
3. Perform the part. To finish by hand, hit the pad again. Its tile blinks and the take ends on the next PATTERN QUANTIZE boundary. With PATTERN QUANTIZE set to BAR it ends at the next bar, and while stopped it ends at once.

The take has the track after its inserts and fader. The other tracks, the SEND and MASTER effects and the monitored input are not in it. A muted track records silence. Several pads can record the same track at once, but not two different tracks.

> To keep the whole mix, choose RESAMPLE as SOURCE. In LIVE SAMPLING, switch INPUT MONITOR off first, or the input you hear is in that take.

## Two inputs and an overdub {overdub}

A stereo cable can carry two independent mono performances. Give each side its own Sample track to mix the takes separately.

@inputs

1. Feed a synth into the left input and percussion into the right. In LIVE SAMPLING select empty track 12, set SOURCE to LINE IN L, then select empty track 13 and set LINE IN R.
2. Set a common length and BAR switching. With playback running, hit pads 12 and 13 before the same bar line. Confirm that each recorded waveform contains just one instrument.
3. Mute them in turn. Pan or process the two tracks independently. Simultaneous takes must share one physical pair, or record the same track. The same principle works with the two channels of one USB pair.
4. For another layer on a looping take, open waveform view, choose the input or another track's output and arm **OVERDUB** at the take's original tempo. The pass starts at the next wrap. **UNDO LAYER** can recall up to eight earlier layer versions.

> A stretched take cannot overdub. Return to its recording tempo and allow another pass. A following clock can keep a loop in stretch even when the rounded BPM looks right. Live source choices belong to this session.

## Retroactive recording {retro}

Enable RETRO with knob 5 before improvising. DriftOS needs a history of the input to recover a performance after the fact.

| Short windows | With a length below four beats, the window advances on beats. For 4, 8 or 16 beats it advances on bar lines. Press REC to take the latest completed window shown on the ring. Fresh history can wait for the first available boundary. |
| 32 beats | The capture ends at the next PATTERN QUANTIZE boundary. A window over 64 seconds is halved until it fits. |
| TRACK CYCLE | With transport running, hit an empty Sample pad. The selected track's sequencer length and rate set the cycle. Its next start overrides the normal switch boundary. Forward recording begins there. RETRO takes the preceding cycle ending there. |

### Give it a fair test

Open LIVE SAMPLING with RETRO on, choose four beats and let two full bars pass. Play an answer to the kick during the second bar. Press REC just after the next downbeat. Listen to the capture before adding a layer.

Changing input pairs or projects starts fresh history. Missing earlier audio becomes silence. Internal tempo changes can be tracked across both ends. With external steering or incomplete history, duration can use the end tempo.

A LOOP AFTER REC take plays naturally at its recorded tempo. When tempo changes it rejoins stretched at its next phrase pass. Changing to a different scene cancels its automatic loop. Save the take and project explicitly.

## Cut a sample in place {slices}

A newly loaded sample starts with an equal 16-slice grid. Press SLICE to play it right away. To change the slices, open the SLICE screen: press SHIFT + SLICE while SLICE is lit, or tap SLICE in PLAYBACK or SAMPLING/EDIT. The file on the drive stays as it is. What you see is what the pads play.

![Slice 5 plays backwards. The keys of slices 7, 8 and 9 show their own sound.](images/slice.png)

While the screen is open the pads play the slices. Tap a slice, or hit its pad, to select and hear it. PADS steps through the slices in sixteens. Hold PLAY or push the selector to hear the selected slice.

### Set the cuts

Open **CUTS**. A tap on the waveform never moves a cut.

1. To skip a count-in, select slice 1 and drag its START grip to the first hit.
2. **GRID SLICE** divides what remains into equal pieces. If you have moved cuts, or set pad colors or slice sounds, it names what the new grid replaces and asks first. SNAP CUTS TO ZERO moves each cut to the nearest zero crossing. Slice steps follow their audio to the new slices.
3. **AUTO SLICE** finds attacks and skips leading silence. Turn SENSITIVITY until the cuts you see are right, then tap APPLY.
4. To cut by hand, tap the place and check the green line. Knob 2 refines it. **CUT HERE** cuts there. With **TAP TO CUT** lit, each tap cuts. **JOIN** adds the selected slice to the one before it.
5. Drag the START and END grips of the selected slice, or turn knobs 3 and 4. SHIFT and the selector's zoom make small moves. Knob 6 sets PAD COLOR (AUTO: the track's).

## Slice sounds and steps {slicesound}

One slice can play backwards, tuned or at its own level while the others stay as they are. Its settings come on top of the track's and are saved with the project.

### Give a slice its own sound

Open **SLICE > SOUND** and select a slice.

1. **REVERSE** plays that slice backwards. If the whole track is reversed already, it plays forwards.
2. **PITCH** tunes it up to 24 semitones either way on top of the track's PITCH. **LEVEL** runs from -60 to +12 dB. With SHIFT held, their knobs move in cents and tenths of a dB.
3. The key of each changed slice shows what is different, such as REV or +3. **RESET SLICE** takes that slice's own settings off. **USE FOR ALL** gives its settings to every slice.

> **No change to hear?** PITCH does nothing while the track's TIME STRETCH is RESAMPLE, and REVERSE does nothing while it is WAVE. The card then says so. With **LISTEN** on, a change plays the slice while the pattern is stopped.

### Put a slice on a step

Press SLICE and open HOME. Hit the slice's pad, then press a step key. Or hold a step key and hit the pad, which also changes the slice of a lit step. While REC runs, a pad hit under a held step goes to that step only.

## Spread slices across pads {kitcut}

Several pads can share one recording. Export individual files when you want to take the pieces to another sampler.

### Give each slice its own pad

1. Open **SLICE > COPY / SAVE** on the source track. Select the slice, then tap the pad on the screen that should play it. A pad that has a sample asks before it is replaced.
2. Play the new pad. It is a copy, so later changes to the cuts leave it alone. It keeps the pitch, direction, stretch and AMP ENVELOPE VELOCITY of the source and uses the destination track’s effects.
3. For several slices, choose **AND UP** and tap the first pad. The spread begins with the selected slice and passes over tracks that are not SAMPLE tracks. Undo restores the previous assignments.

> A copy keeps the slice's LEVEL when its VELOCITY has room for it. If not, the message asks you to set LEVEL on that track.

### Save a separate file for each slice

**SLICE > COPY / SAVE** writes the slices of a track to Samples. **SAVE SLICE** makes one WAV, and **SAVE ALL** makes a folder with one for each slice. The files have each slice's own sound and the track's PITCH, REVERSE and TIME STRETCH, but no envelope or effects. The pads do not change.

To cut a file that is on no track, open **CHOP** from **FILES** or **BROWSE**. Choose equal, BPM grid, transient or manual cuts. Turn **ZERO SNAP** off for exact grid durations.

**CHOP IN PLACE** plays up to 64 slices directly. On a track that already plays the file, steps, pad colors and tempo stay with their slices. **EXPORT TO SAMPLES** writes the individual files. MP3 cuts become 24-bit WAV.

> **Already made the cuts?** In SLICE, choose **COPY / SAVE > OPEN IN CHOP** to carry them into the file editor. See [[exportcuts]].

## Process a batch of slices {exportcuts}

Build a playable kit from a field recording. Start with a few marked sounds. You can audition processed cuts before filling an entire scene.

1. Open **EDIT SLICES > WAVEFORM**. Pads 1 through 16 select and audition. Knob 5 moves them to the next sixteen slices. Use TAP CUTS, SPLIT or DELETE SLICE to repair boundaries. SHIFT + pad marks a piece.
2. In **EDIT** set PROCESS TARGET to THIS SLICE, MARKED or ALL. Try a small gain change, fade, mono conversion, reverse or pitch shift up to two octaves either way. Each change plays at once while the pattern is stopped. The slice list and the waveform show what you changed, such as REV +12 -6 dB.
3. TRIM SILENCE removes ends at or below -60 dBFS after mono conversion and before reverse, pitch or tempo processing. For tempo matching, check **SOURCE BPM** and turn on TIME STRETCH. SOURCE BPM starts at the tempo the track or the file has, else at the project's. Pitch changes preserve duration. Tempo changes preserve pitch.
4. **LISTEN** auditions up to 30 seconds. STOP, BACK or HOME ends the preview. Name the export folder and choose one, marked or all. TO PAD here exports and assigns the cut.

The editor stays open after an export, a CANCEL or an error. BACK asks before it drops slices that you changed and did not export. HOME or a screen key closes the editor and keeps them until DriftOS is turned off: open the file in CHOP again and choose GO ON. Slices you left alone show what SLICE changed meanwhile.

### After export

Set **AFTER EXPORT** in CHOP or in EDIT SLICES. CHOP IN PLACE can give a track's slices REVERSE, PITCH and GAIN. Any other edit reaches a track this way.

**LOAD TO TRACK** joins the exported material with a playable grid, up to 64 pieces and 64 seconds. **MAKE KIT** addresses tracks 1 through 16 in order from the first 16 cuts, skipping non-sample tracks and pieces longer than 64 seconds. Check the confirmation before replacing assignments. Undo restores the tracks while the individual files remain in Samples.

## Randomize slice playback {random}

Keep the timing of a good performance and change only which pieces of the recording it plays.

@sliceorder

In this example, leave the first hit alone and select the other three. Each selected hit can change slice without moving in time. The SLICE lane counts from zero, so a value of 15 chooses slice 16.

1. In SLICE mode hit a pad and press a step key to put its slice there. Do this for several steps. You can also arm REC and play the slices. Each recorded hit stores the slice it used. Alternatively create FULL hits and open AUTOMATION > ADD PARAMETER > SLICE. Give each hit a slice value.
2. Go to SEQUENCE. Look for slice numbers above the events. Select just the hits you want to change, or leave the whole displayed bar available.
3. Tap **RANDOMIZE SLICES**. Each eligible FULL trigger with a valid slice lock receives a different playable slice. The hit positions and other locks stay put. Each press has its own undo.

> Keep beat one unselected and randomize only the answers. If the button is absent, check the current bar and look for FULL hits with slice numbers.

# Notes, instruments and MIDI

## Set the pad scale {scale}

With SCALE on, all sixteen pads address the selected track. Start by finding two notes that sound good together.

1. On a Sample track open **PLAYBACK > SET SCALE**. On a note track use **SET SCALE** in TRACK MENU. With SCALE lit, SHIFT + SCALE is the panel shortcut.
2. Choose a **SCALE**. CHROMATIC gives all semitones. A smaller scale puts just its selected degrees under your fingers. Tap the pad map to audition. Move **AREA** with knob 1 or drag the overview to reach another group of pitches.
3. On a sample, use **KEY SHIFT** to tune the map. On a note track set **ROOT NOTE**. DriftOS names MIDI note 60 C5. Some connected instruments call the same number C4.
4. Set **MASTER KEY** in BPM/QUANTIZE to move compatible parts together. In SET SCALE choose the track's AUTO, FOLLOW or OFF behaviour. Confirm the result on the map.

### One pitch, two octave names

@octave

### Put a pad's pitch on a step

With SCALE lit, open HOME, hit a pad, then press a step key to give it that pitch. Each track remembers its last pad. Or hold a step key and hit the pad. A lit step keeps its timing and velocity and takes the new pitch. A Foundry step adds the drum to the ones it has. On a PLUGIN or EXTERNAL MIDI track hold several pads together for a chord. The step holds the notes REC would store, all at its own velocity. While REC runs, a pad hit under a held step goes to that step only.

### Map drum sounds

**MAP** on a note track's SET SCALE loads GM or a device drum map from the MIDI guides. Pick the pad by touch or knob 1 and adjust its note with knob 3. The names and assignments save with the project. Foundry brings its own map, with pad 1 as Bass Drum and pad 16 as Conga. FOUNDRY PADS in the MAP list restores it. For a Keys Voice sound such as 808 Bass Keys, choose another scale in SET SCALE. On a drum map, a step key pressed before any pad enters the track's NOTE if it is one of the drums, otherwise pad 1's drum.

## Write and audition a chord {chords}

Play A, C and E together and you have A minor. CHORD MODE lets you hear the notes, reshape the chord and write it to one step.

@chord

Open **TRACK MENU > NOTE > CHORD MODE**. On a Sample track, turn stretch OFF and open **PLAYBACK > SET SCALE > CHORDS**. Select an empty step.

1. Choose **ONE NOTE** and tap A4. Choose **BUILD CHORD** and add C5 and E5. OCT - and OCT + move the keyboard window. Tap a selected pitch to remove it.
2. Set **EXTEND** to 9th. Use **PLAYED** to hear the original and **RESULT** to hear the extension. Read the pitch lists for notes off screen.
3. Return to the three original notes. Tap **WRITE** to store them and advance. **TRANSPOSE +2** moves A minor to B minor. **INVERT +1** lifts the lowest note an octave. Select the second step and write. An occupied step offers **REPLACE**.
4. Under **MORE**, choose strike, length and advance. Try +4 to write on the four beats. COPY NOTES and PASTE NOTES carry the voicing and strum to another track. SET TRACK DEFAULT sets what steps without a note override will play.
5. Select a filled step to recall its chord on the current page. Open **BUILD CHORD** to edit it, or turn on **MORE > AUTO BUILD** to switch pages automatically. Pitches, length, velocity and strum stay with the step when you clear automation.

> **Listen to the bass note.** Transposing shifts every note by the same amount. Inverting changes which note sits at the bottom. Hear both before you write the second step.

## Shape the voicing {voicing}

On BUILD CHORD and CHORD PADS the six knobs change the result. Play the original and result to hear what each operation does.

![The three played notes form A minor. Compare PLAYED and RESULT after each change.](images/chords.png)

| Transpose and Extend | Move the whole result up or down 24 semitones, or add intervals relative to the detected or chosen root. |
| Invert and Spread | Move outside pitches across an octave, or open the voicing with Played, Open, Drop 2 or Wide. |
| Voices and Strum | Keep the original count with AUTO or request 2 to 8. Strum spans 5 to 200 ms. Positive goes up, negative down and OFF lands together. |

The calculation applies extension, voice count, inversion, spread, transpose and strum in that order. Invalid pitches and chords beyond eight voices are refused.

## Chord pads and banks {chordpads}

Use **CHORD PADS** to audition a whole chord with one finger or keep a voicing you’ve just built.

1. Tap the set name to browse 12 built-in sets and 272 Reverie sets in Original, Factory and Mood. Drag the list or scrollbar, or hold SHIFT and turn the selector to jump sections. Search by set name, category or chord.
2. Use the hardware pads to play chords. In TRACK MENU, focus **NOTE** and enable **CHORD LOCK** with knob 1 to keep playing the set while you edit the instrument on **PLUGIN**.
3. Choose **KEEP** and a slot from 9 to 16 to store a voicing for this session. Tap again to replace it. **ORIGINAL** resets your edits. **MORE > TRANSPOSE ON KEYS** moves the voicing to the root you tap.

### Bring your own chord bank

Create **Chords/User.tsv** in the active library before launch. Save it as UTF-8 with LF line endings. Start with the line **DriftOS Chords 1**. Each following tab-separated row has a name, category and exactly 8 or 16 pad fields. For example, **Am|9|57,60,64** describes one pad.

| Am | The chord label. Leave this field empty for automatic naming. |
| 9 | The pitch class of the root, A. Use -1 to detect it automatically. |
| 57,60,64 | The MIDI note numbers for A, C and E. Use each note once. |

Up to 512 sets fit within a 1 MiB file. See the [format example at this revision](https://github.com/hdslave/DriftOS/blob/v0.0.8/docs/chords.md).

### Voice limits

Plug-in polyphony depends on the instrument. AS-1 offers **Root**, **Bass** and **Arp** in MORE, with a 120 ms sweep for Arp if no strum is set. Sample chords share one amp envelope and use offsets within two octaves of the tuned sound. Save natively to preserve eight notes, their own velocities and lengths, and strum. A stock step carries four note fields with one velocity and one length.

## Send MIDI notes {midi}

MIDI carries messages for playing an instrument. Connect an audio cable from that instrument to hear the result.

@midipath

1. Connect a MIDI output to the receiver's MIDI input. Check **UTILITY > MIDI > MIDI PORTS**. Enable the intended port. In the project's MIDI OUT settings enable **NOTE/CC**.
2. Set TRACK TYPE to **EXTERNAL MIDI** and use **SELECT CH** to match the receiver. Press its pad. Check the receiving instrument before adding a second port or a second track on the same channel.
3. Open **NOTE** for root pitch, velocity, gate length and chord intervals. Use NOTE touch keys to audition. Drag the overview through octaves. Hold a step and use the knobs or touch keys for its own notes, or use [[roll]].
4. Use **BANK SELECT** and **PROG CHANGE** for patches. Under MIDI OUT, PROGRAM CHANGE selects SCENE or PATTERN scope. In PATTERN, untouched settings inherit the scene. Choose **USE SCENE** to return a picker to inheritance. Hold a step and turn the knobs of either one to lock a patch to that step. It goes out just before the step's notes and stays until another step locks a patch. PLAY and a change of pattern or scene bring the track's own patch back. A lock passed while the track is muted goes out before its next note that sounds. With MUTE MODE on STOP STEPS, a muted track's locks do nothing. Many synths need a moment to load a patch, so try it on a step with space before it.

### Move a control on the receiving synth

Open CC1 or CC2. A CC is a numbered control message. Choose a number, enable ACTIVE and adjust the value. Bend and AFTER TOUCH are separate message types. CC3 and CC4 can also send 14-bit CC or NRPN if the receiver expects them. **INSTRUMENT GUIDE** searches factory profiles one control at a time. Custom CSVs go in **MIDI/Guides/<Maker>/** in the library or under **PIONEER DJ SAMPLER** on a stick.

The MIDI MIXER defaults to CC 7 for volume, 10 for pan and 91 for send. SHIFT edits their assignments or switches them off. A dash means no initial value is sent until edited. Audio sent back to the sampler has its own gain.

## Connect an external synth {external}

An **EXTERNAL MIDI** track can use a profile made for your instrument and bring its audio back into the same track.

@external

1. Open **SYNTH PRESET** and search by maker or model. A new track uses Generic MIDI, and TORAIZ AS-1 is first in the list. Select the actual device for its CC names and addresses. Focus a CC card, then tap again or use SHIFT + selector push to change its parameters.
2. Connect the synth's outputs to the SP-16 INPUT jacks. In TRACK MENU tap **AUDIO** below MUTE MODE and select IN 1-2, IN 1 or IN 2. OFF leaves the return silent. A mono input is heard on both sides.
3. Play a note. Use the AUDIO knobs for volume, pan, send and OUT ASSIGN. Insert effects process the return. While AUDIO is on, the track's MIXER fader sets its level. With AUDIO OFF it sends MIDI volume.
4. If pitch changes work and knobs do nothing, inspect the hardware synth's CC receive setting. Access Virus profiles, for example, expect controller data on LoPage or Page A according to model.

On an **EXTERNAL MIDI** track, open **TRACK MENU** and tap **MIDI XY** below the mixer. Drag on the grid to send controller values. Tap a setting or turn the corresponding encoder. **SEND CH** is the track’s **SELECT CH** setting, so changing it also routes the track’s notes.

**X CC** and **Y CC** start at 85 and 86. **TOUCH CC** starts off. Assign it to send 127 when you press and 0 when you lift. Turn a controller below 0 to disable it. **REVERSE** flips X, Y or both. The pad shows the values after reversal. If the page says **NOTE/CC OUTPUT OFF**, enable **NOTE/CC** under **UTILITY › MIDI › PROJECT SETTING (MIDI OUT)**.

In the CC number list, turn the selector to move one place or hold **SHIFT** to move ten places per click. Swipe to scroll, drag the right edge to jump through the range, then tap a row to assign it. The same controls work in **CC1** and **CC2** under **CC NUMBER**. **PAD ACTIVE** shows that a finger is on the grid. With **TOUCH CC** off, pressing and releasing send no separate gate messages.

DriftOS saves these assignments per track number across scenes. Playing this pad leaves the shared audio effect unchanged.

A missing profile after an update can mean the stick has your own **MIDI/presets.tsv** in **data/driftos/** (**driftos-data/driftos/** up to 0.0.7). Compare it with the one in **apps/driftos/**. Stock AS-1 projects keep their monophonic profile, bank and program behaviour. In 0.0.7 this was two types, MIDI and EXTERNAL SYNTH. Projects made with either open as they were. In a package, stock and EMBER16 read a track with the TORAIZ AS-1 preset and AUDIO on as TORAIZ AS-1, which plays one note at a time. A track that stock made as AS-1 stays one. They read every other one as MIDI, which plays chords.

## Play a plug-in from an External MIDI track

1. Load an instrument on a **PLUGIN** track.
2. On an **EXTERNAL MIDI** track, open **TRACK MENU → NOTES TO** and choose the instrument by name.
3. Set **PART CH** to the instrument’s channel. Repeat on another MIDI track for a second part. Each MIDI track can use its own steps, chords and MIDI FX.
4. To switch back to hardware, choose **NOTES TO → MIDI OUT**. The original output channel is still set. **MIDI XY** continues to send hardware CCs on that channel.

The destination and part channel belong to the current scene. A missing destination stays silent. **LOOP** marks an assignment that would feed notes back into its source. Check **NOTE THRU** on the destination if a choice is disabled.

## Record notes generated by a plug-in

On the **PLUGIN** track, tap **NOTE THRU** to monitor generated notes on a track or a hardware channel. Set **CAPTURE TO** separately. Both destination lists are also available in **UTILITY → MIDI → PLUGIN MIDI** for the current scene.

| Capture To | Where a note on channel 6 goes |
| --- | --- |
| This Track | The plug-in’s own track |
| A named track | The chosen track, regardless of channel |
| By Channel | Track 6 |
| Split Parts | The lowest-numbered MIDI track assigned to this plug-in on part channel 6. With no match, the plug-in’s own track receives the note. |

Select **CAPTURE → CONTINUOUS**, **1 BAR**, **2 BARS** or **4 BARS**. Enable **REC** and run the transport. The bar containing the first recordable note counts as the first bar. For a two-bar take starting halfway through bar 3, capture ends at the start of bar 5. Held notes end at the cutoff. Playback, monitoring and global REC continue.

Continuous capture stays selected between passes until you turn it off. A scene change or project load clears the live capture setting. The destination stays saved. Plug-in monitoring takes one render block. Recording compensates for that delay and respects the plug-in’s do-not-record flag.

## Play from a MIDI keyboard {keyboard}

Use a keyboard to play a plug-in, send notes to an external synth or record a part into a pattern.

Enable the port in **UTILITY > MIDI > MIDI PORTS**. In **CONTROLLERS** choose **INSTRUMENT** for a keyboard driving a plug-in. AUTO handles mixed use. CONTROLLER gives a control surface its own role and profile.

1. Enable **NOTE/CC** under MIDI IN. Set **CHANNEL MAPPING** for the target track. Initial channels follow track numbers. OFF disables that track's input. Check **TRACK n SENDS HERE** if there may be a return loop.
2. For EXTERNAL MIDI, enable **MIDI IN TO MIDI TRACKS**. Incoming notes are relative to MIDI 60 and the track NOTE. They pass through MIDI FX and follow mute and solo. For PLUGIN, bend, sustain, pressure, CC and program changes go to the instrument too.
3. Arm REC. Play a short chord, release, then disarm. Each recorded note keeps its pitch, its velocity and the length you held it. QUANTIZE affects placement. SHIFT + REC undoes the pass.
4. Use the controller page for a supported profile or **LEARN** to bind logical panel functions. Test transport and pads before assigning the rest.

**Velocity.** For EXTERNAL MIDI, NOTE velocity of 100 gives an even strike. Set it to OFF to use played velocity. A step VELOCITY lock of OFF silences its notes. A PLUGIN track's velocity switch defaults on. Off sends 127 before MIDI FX, while recording retains your original dynamics.

## Map a hardware fader {learn}

Use Touch-n-Turn for project-specific links to sound parameters. Use the controller profile for recurring panel controls.

@learn

1. Open MIXER. Tap **SHIFT three times quickly**. Tap track 1's meter, then move the external fader when MOVE CC appears. Repeat on track 2 with a different fader.
2. Tap **DONE** or triple-tap SHIFT. Test both faders while an unrelated track is selected. Each link keeps its input port, channel, CC and track. Save the project.
3. For a relative encoder, choose **REL 1** for the 1 and 127 format or **REL 2** for 65 and 63 before learning it. ABS is for ordinary 7-bit absolute controls. A link remembers its mode.
4. Tap a waiting target to stop listening or a linked target to unlink. Reusing the same incoming address moves its link. CANCEL discards the session. One undo reverses a completed map.

Waveform markers, envelope handles, modulation controls and plug-in parameter boxes can also be targets. Pause other outgoing CC data during learning. The learning move itself leaves the sound alone. Afterward a learned CC takes priority over its built-in or controller-profile use.

## MIDI effects {midifx}

MIDI FX change the notes on EXTERNAL MIDI and PLUGIN tracks. Each track processes three slots in order.

In TRACK MENU tap a slot once for its knobs and again to open the page. Choose **SELECT FX**. Hold SHIFT for controls beyond the sixth.

| GATE | Scale note length from 10 to 400%, or pick FIXED and choose a note value. Try shortening an organ phrase. |
| VELOCITY | Scale the strike, offset it, vary it with RANDOM or bend the curve. Compare soft and hard strikes with the same notes. |
| SHIFT | Move note time with ticks or milliseconds. Use a few positive milliseconds to sit behind the beat. |
| NOTE ECHO | Generate up to 16 delayed notes. Adjust time, feedback, pitch, gate and scale following. SYNC off selects TIME MS. |
| ARP | Play held pitches one by one. Pick up, down, up-down, random or played order. Set rate, octaves, gate and latch. |
| RATCHET | Divide a note or step into 2 to 8 strokes. Set a velocity ramp, probability and gate. |
| SWING | Choose the grid and a swing or groove shape, including Laid Back, Shuffle and Drunk. Check against the original. |
| PITCH | Transpose by up to two octaves, quantize to the scale or randomize pitches within range. |

**BYPASS** skips one slot. **PATTERN OFF** makes the pattern play its dry steps. On EXTERNAL MIDI use **FREEZE TO PATTERN** to write the result to the next empty pattern and queue it. Holding SHIFT or having no empty slot asks before replacing. Whole conditional cycles and echoes must fit BAR MODE. Incompatible pass-specific notes can be refused. Read the results before confirming. This writes events and includes a running generator.

# Plug-in instruments

## Install, choose and play {plugin}

CLAP and LV2 add instruments and effects. Each platform needs builds made for its architecture and operating system.

1. Drop the plug-in's ZIP, unopened, into **updates/** on the stick. The launcher puts the plug-in in **Plugins/** at the next start. If the ZIP has no **package.txt** in it, extract it on the computer and copy the **.clap** file or the complete LV2 bundle into **Plugins/** by hand. If it holds a **Plugins** folder, copy only what is inside it, because a Mac would replace your whole folder. Keep an LV2 bundle's **manifest.ttl** and its referenced files together. Restart DriftOS to rescan.
2. Set an empty track to **PLUGIN**. In TRACK MENU choose **SELECT PLUGIN**, open a category or **ALL**, pick an instrument, then strike its pad. An audio effect belongs under SELECT FX > PLUGIN instead.
3. Open the **PLUGIN** card for its controls or canvas. Choose **SET SCALE** in TRACK MENU to set the pad register and starting note. SHIFT gives fine steps or parameters 7 and 8 where supported. LV2 uses the encoders.
4. A plug-in that plays your own files can open **BROWSE** for them. Push the selector to load a file into the plug-in. Tap the on-screen BACK button to return to it. Files it cannot read are greyed out.
5. A plug-in that listens to other tracks, such as a vocoder, lets you choose the track in its own controls. Turn that track down with its fader to hear it through the plug-in alone. Do not mute it: a muted track gives the plug-in nothing. FREEZE and stems print the plug-in without the other track, so render the mix instead.
6. On HOME knobs **5 and 6** follow the last adjusted parameters. Tap a populated column to pin or unpin it. Pins save with the project. Adjust velocity on HOME, NOTE or TRACK SETTING.

Unit plug-ins require compatible ARMv7-A, VFPv3 and NEONv1 builds with the SP-16 soft-float ABI and supported libraries. LV2 requires a known unit ABI at this revision. Prefer the publisher's SP-16 build. Some LV2 external-file state and unsupported port or extension requirements cause the scanner to omit a bundle.

> Unit defaults admit up to eight active plug-ins and check an 80% DSP ceiling for new assignments. Existing scenes can still exceed the real-time budget. Check DSP USAGE and freeze a heavy instrument if appropriate.

## Bundled plug-ins {bundle}

**Plugins/** has twenty-two plug-ins. Their guides are in the ZIP that ends in **-docs.zip**. Cirrus, Late Night FM, Necronomicon, PRO1, Psychic, re:encode, Smooth Drive and Spirals are new in 0.0.8.

@bundle

In **PRESETS**, turn the selector to audition. **SAVE PRESET** writes to **data/presets/Plugins/** (**Presets/Plugins/** in 0.0.7). Copy the plug-in with its presets. Projects save their own settings.

## Turn Slink's line into notes {slink}

Slink's own sequencer can write its line into the pattern. You can then edit it in the piano roll like any other notes.

1. Let Slink play the line you want. On its page hold **SHIFT**, push the selector and choose **EXPORT TO PIANO ROLL**.
2. Set the options below. **REVIEW** counts the notes and says what else will change. Nothing is written yet.
3. Tap **EXPORT**, then open **TRACK MENU > SEQUENCE > ROLL**. **SHIFT + BACK** takes the steps back.

| STEPS | REPLACE clears the loop's triggers first. KEEP USED writes only to empty steps. |
| REPEAT | FILL PATTERN repeats the line to the end of the loop. ONCE writes it one time. |
| ACCENTS | Accented notes get velocity 127, the others less. The track's VELOCITY goes on for this. |
| SLIDES | A sliding note is held into the next one, which Slink then glides to. |
| SLINK SWING | Keeps Slink's own swing. |
| SWITCH TO NOTES | Slink plays the notes instead of its own line. This is its Mode, so it holds in every pattern. Undo leaves it. |

### If the export stops

NOTES TOO CLOSE means two notes of the same pitch would share a step. Choose a faster track RATE and export again. NO FREE STEPS means KEEP USED found nowhere to write.

> Notes sit on semitones. Slink's scales with keys between them, its first one included, are rounded to the nearest semitone.

## Freeze an instrument {freeze}

FREEZE renders the instrument into synchronized loops for its patterns. The live plug-in unloads. Racks and mixer controls still process the recording.

1. Save a version. In TRACK MENU tap **FREEZE** beside MUTE MODE. Allow the offline passes to finish. CANCEL backs out during rendering.
2. Play more than one pattern. The last pass supplies each loop so it includes already ringing notes. A later tempo change can stretch it. STOP ends the loop promptly.
3. Make level or insert changes while frozen. NOTE, SEQUENCE, MIDI FX and plug-in controls become unavailable for the frozen source. Keyboard input and strip pitch or scratch cannot change the recording.
4. Choose **UNFREEZE** to restore the instrument and its settings. In motion, the handoff follows the next suitable pattern start. If the card reads MISSING WAV, **DETACH** retries the file and can return the track to its instrument.

### If Freeze refuses

Check all patterns in the scene and any tracks that choke the instrument. Print GENERATE and switch it off. Remove custom track rates, loops and follow actions. Use ALWAYS and 100% on relevant trigs and bypass MIDI FX that process notes. Choose 8 BARS before recording if you need the later bars. Back up the project's **frozen/** folder with the rest of the project.

## Automate a plug-in {clips}

A plug-in can use a different setting for one hit while keeping its saved sound. Try opening a filter for just the last beat of a bar.

@clip

1. Open the hosted parameter page. Hold an occupied step on the track, then turn the plug-in knob. Release the step and compare with a neighbouring note.
2. Open **TRACK MENU > AUTOMATION**. In CLIPS, select the parameter and press **FOCUS**. Use the arrows to move between clips and **GRID** to see four at once.
3. Read BASE for the underlying value. Adjust **STEP**, **VALUE** or **END** where available. **CLEAR STEP** removes its point. Tap the clip's ON or OFF control to compare with the stored patch.

### Record a movement

Turn on MOTION RECORD, arm REC and play. Move an XY pad or a plug-in knob. The take appears in **CLIPS**. Filter by **MOTION** to edit just the recorded takes. A track plays up to 32 plug-in recordings in a pattern.

### Check what else moves the control

A recorded lane replaces a clip's value on the same control. The modulation matrix can show a destination that has both a clip and live routes. Use the parameter name and effect number to distinguish identical controls on two devices. See [[matrix]].

# Mix and process

## From track to speakers {signal}

Follow a quiet track from left to right. Each meter answers a different question about where the signal reached.

@signal

**Source.** A sample reader, plug-in or routed input makes audio. A MIDI-only track sends messages instead.

**Track.** Its envelope and devices shape the sound, then volume and pan place it. OUT ASSIGN decides which output hears it. A send copies some signal to a separate effects chain.

**Buses.** The send return and dry tracks can meet at MASTER. FX MODE decides which chains run and whether the send return enters Master FX. Cue feeds PHONES separately. A track routed to a separate output may show signal while MAIN is quiet.

> Start with one sounding track and each effect bypassed. Add one stage back at a time. Use this test whenever the last audible change is hard to remember.

## Set levels, pan and send {mixer}

Tap the faders icon on HOME. Across MIXER, the first three encoders follow the selected track. The last three change listening and bus levels.

1. Tap a meter to select its track. Drag the selected fader to change level. Knobs 1, 2 and 3 control **VOLUME**, **PAN** and **SEND AMOUNT**. Begin below the top when several sounds play together.
2. Set **HEADPHONES**, **SEND** and **MASTER** with knobs 4 through 6. Tap HEADPHONES for cue instead of dragging. Tap MASTER's meter for analysis.
3. Push the selector on an audio strip to find pre/post send, output, mute and solo. PRE sends before the track fader. POST follows it. Test by lowering the dry channel with a long send reverb running.
4. Under **FX SETTING > MODE**, choose **SEND**, **MASTER** or **BOTH**. In BOTH, choose whether the send return goes through Master FX. Under TYPE tap the SEND or MASTER row to open that chain.

**MASTER LEVEL PER SCENE** in UTILITY > AUDIO recalls the level with each scene. For a steady reference, begin with the software master below its maximum and the physical listening level comfortable. On the SP-16 the main volume pot trims PHONES and OUT 3-8. MAIN itself goes silent at the bottom of the pot's travel.

## Cue and output routing {output}

Use the headphone mix to check a pad or incoming channel without putting it through the show mix.

| Temporary cue | Tap HEADPHONES in MIXER. Choose pads or IN 1, IN 2 or IN 1-2. Selected pads are heard before inserts, mute and fader. Selecting an input replaces that monitor in PHONES. Clear both selections to restore the scene's HP CUE. BACK keeps the cue. |
| Internal output | Open MIXER > OUTPUT SETTING. Choose ASSIGN MODE. M + 6CH gives the master pair and six additional channels. 8CH exposes eight outputs for direct assignment. Set each track's OUT ASSIGN and choose a valid HP CUE source. |
| USB output | Set USB OUT to send a track to a channel or pair on the selected interface. If the required channels are missing, it falls back to internal OUT ASSIGN. |
| USB bus mapping | UTILITY > AUDIO > AUDIO DEVICE shows the active master, rate and buffer. Choose AUDIO INTERFACE, then OUTPUT CHANNEL MAP. A confirmed occupied pair swaps assignments. OFF disconnects that bus from USB. Direct tracks have priority. |

On the next launch the unit starts on INTERNAL. Reselect an interface to recall its mapping. Physical SP-16 outputs and its analog loop keep their wiring.

## Process a live input {thru}

A THRU track is a live channel for an input. Use it to add a filter to a drum machine even while DriftOS's sequencer is stopped.

1. Choose **THRU** in TRACK TYPE. Select LINE IN, LINE IN L or R, LINE IN MONO, or a USB input. Mono sums left and right for LINE IN MONO. A missing USB input stays selected and is silent.
2. Turn the source down, start the external machine and raise its level while watching the input. Set track volume and pan. Assign the return to MAIN first.
3. Add one effect in DEVICE CHAIN and compare its bypass. The input passes through the mixer, sends, mutes and output assignment. In OUTPUT SETTING, **THRU BYPASS** skips the track's insert effects.
4. Set up SAMPLING/EDIT separately when you want a file of the performance. Choose the appropriate input for a clean recording or RESAMPLE for a printed mix.

> If you hear a hollow doubling, listen to the returned track alone. A parallel input monitor can play the same signal again.

## Play a song on a deck {deck}

A DECK plays a song from the stick. The pattern can trigger hot cues. Plain steps leave playback alone.

1. Choose **DECK** in TRACK TYPE, then tap **BROWSE** and load a WAV, AIFF, FLAC or MP3 file. The song waits at its start.
2. Tap **PLAY** in TRACK MENU or strike the track's pad. The same action pauses it.
3. Put a finger on the large waveform and move it to scratch, or to nudge the song with JOG on NUDGE. A short tap leaves the song alone. On the small waveform of the whole song, tap a place to jump there, or slide to it and lift. **SEEK** moves one second at a time, or a twentieth with SHIFT.
4. Turn **TEMPO** for up to 50% slower or faster. Pitch follows the speed. **KEY** changes the pitch alone, up to 12 semitones either way.
5. Tap the large waveform to select it. Tap it again to open the full **DECK** page.

The line in the middle shows what you hear now. The next beats are on the right. Dark shades show bass and light shades show highs. You can play while the waveform, BPM and downbeats load over roughly a quarter of the song's length.

**Sequence a hot cue.** Set a cue in **SLICE** mode. Hold **step 1** and hit the lit pad to start there on the first beat of the bar. On the full DECK page you can also hold a step and tap a cue. **SEQUENCE** in TRACK MENU shows the cue numbers. Each pass jumps back to the cue.

Arm **REC** and tap lit SLICE pads or on-screen cues. The piano roll records cues **1–16** as MIDI notes **36–51**. The same notes on the deck’s MIDI IN channel play and record those cues.

The song goes through the track's effects, sends, mute and fader like any other track. A deck's DEVICE CHAIN takes three devices. Two decks can be open in a scene. A third one says so and stays silent. The song plays on into a scene that has the same song on the same track, and pauses in one that does not.

**STOP and a deck.** STOP stops the song where it is. PLAY does not start it again: a hot cue in the sequence does, or you do. To let a deck play on over STOP, tap **STOP** under MUTE in its TRACK MENU, twice the first time, until it says OFF. Each deck has its own setting, saved with the project.

> RENDER leaves DECK tracks out. To print a song with the mix, record it with RESAMPLE.

## Cue, sync, nudge and scratch a deck {deckplay}

The full DECK page adds more keys. The key with the other deck's number and song switches to it. For loops, see [[deckloop]].

| CUE | While the song plays: back to the cue point and pause. Paused somewhere else: the cue point moves here. Paused on it: plays for as long as you hold the key. Tap PLAY meanwhile to keep it playing. |
| RESTART | Back to the start, playing on or paused as it was. |
| SYNC | The song follows DriftOS's tempo and beats. It needs the song's BPM first. Switched off, the song keeps the speed it has. |
| QUANTIZE | Cues and jumps land on the beat. |
| JOG | What a finger on the large waveform does. SCRATCH: the song follows it like a record under a hand, and stops while the finger rests on it. NUDGE: the song plays on, a little faster while the finger moves the song forward, a little slower while it holds it back. |
| STRIP | Hands the touch strip to this deck. SEARCH moves through the whole song, SCRATCH or NUDGE does what JOG says, RIBBON gives the strip back. |

1. Turn SLICE mode on: the sixteen pads are the song's **hot cues**. Strike an empty pad to set one where the song is, a lit one to play from it. The same cues are on the DECK page. Hold SHIFT with the pad, or tap it there with SHIFT, to remove one.
2. Turn SCALE mode on: the pads change the song's key without its tempo. The root pad brings the song's own key back.
3. To match two songs by ear, set **JOG** to NUDGE and drag the large waveform to the left to push the song forward, to the right to hold it back. The bend lasts as long as the finger moves and goes up to 16%. On the touch strip, up pushes. TEMPO and BPM stay as they are. With SYNC on, the song keeps the place you leave it at until its next start or jump, or until you switch SYNC on again. While the song is paused, the drag places it, four times finer than SCRATCH.
4. Play the deck's own **XY pad**. It changes this deck and nothing else. Tap the effect's name, then tap it again, to choose another effect and what the two directions do. HOLD keeps the effect on after you let go.

Cues are saved with the project. DriftOS also keeps them for the song itself, with its waveform and BPM, so another project that loads the song has them at once.

**Clean up.** UTILITY > SYSTEM > **SONG DATA** lists kept songs. Tap rows or SELECT NOT FOUND, then DELETE; song files and project cues stay (unplugged sticks count as not found).

## Loop a song and jump by beats {deckloop}

On the full DECK page, tap **LOOPS**. The sixteen hot-cue keys turn into loop keys, and the key now says HOT CUES to bring the cues back. The SLICE pads stay hot cues all the time.

| 1/4 BEAT to 32 BEATS | Auto loop. It starts on the beat nearest to what you hear, or right there with QUANTIZE off, and repeats that many beats. Tap another length to change a running loop. |
| LOOP IN, LOOP OUT | Set the start, then the end, by ear. With QUANTIZE on, both land on the beat. |
| HALVE, DOUBLE | Make the running loop half or twice as long. Its start stays. |
| EXIT, RELOOP | Leave the loop and play on. The same key then starts the last loop again. |
| SLIP | The song keeps running silently while you loop, scratch, pause or hold a hot cue. Then it goes on where it would have been by now. After a long loop or a distant cue it can take a moment to load, and still comes back on time. |
| -4, +4 | On the large waveform, with the hot cues too: jump four beats back or ahead. With SHIFT, sixteen. |

1. Play the song and tap **4 BEATS**. The key lights up, the loop shows as a band on both waveforms, and LOOP 4 stands above the time left.
2. Tap **HALVE** a few times for a build-up, then **EXIT** on the one.
3. Turn **SLIP** on and do the same again. A second line on the waveform shows where the song will return. Turn SLIP off before you leave the loop to stay where you are.
4. With SLIP on, hold a lit hot cue on a pad or on the page. It plays for as long as you hold it. With SLIP off, a tap plays on from the cue.

Auto loops and beat jumps need the song's BPM. Until it is found, those keys are dim, and LOOP IN, LOOP OUT and SLIP work. Jumping, cueing or scratching ends a loop. A loop can last about 23 seconds in a 44.1 kHz file and 10 in a 96 kHz file. The page says TOO LONG or TOO SHORT when a loop cannot be made.

**Correct the bar.** When the four lamps count the bar from the wrong beat, tap **SET 1** above them as the first beat plays. DriftOS keeps that with the song. SHIFT + tap goes back to the beat it found.

## Build a device chain {rack}

In TRACK MENU, the DEVICE CHAIN is the order a sound meets its effects.

![Check the Track, Send and Master tabs before editing. Here the selected device is Dynamic EQ.](images/dyneq.png)

1. Tap **+ ADD** and choose STOCK, NEW or PLUGIN. Pick the effect or open an existing device to edit it. A track takes six devices, SEND takes four and MASTER takes six. From the rack editor you can move among all three.
2. Turn the selector through the devices. The focused effect gives its knobs to the bottom strip. Push or tap for the full editor. Swipe to reveal more devices.
3. To change the order, drag a device along the rack editor's row, tap a MOVE key, or hold SHIFT and turn the selector to move the device it is on. With DYNAMIC EQ tap the device first, because the selector picks its bands. The dot at a device's right end turns BYPASS on or off, so drag a device by the rest of its tile. TRACK, SEND and MASTER all work this way. In TRACK MENU, drag a device by its grip. A SEND or MASTER chain that is playing dips for a few milliseconds as the order changes. Locks, motion, modulation and MIDI address follow the device. Try distortion before a delay, then after it. In the second case each echo is also distorted.
4. SHIFT + tap a device to bypass it. Or enable the top BYPASS button, tap devices to bypass or re-enable them, then leave that mode. Saved older scene bus racks can still be present in a file, while the project bus chains play.

A hosted panel may have outward arrows to expand, a plug icon to change effects and a remove button. Tap **XY PAD** for a two-parameter touch control saved with that device. Assign X PARAMETER and Y PARAMETER first. BACK from the full-size panel returns to its device.

## EQ, filters and dynamics {eqfx}

Choose a job first. EQ changes particular frequencies. Dynamics change level according to the input or a trigger. Start with one adjustment and compare at equal loudness.

| 2 BAND EQ | Broad low and high shaping. Take a little weight out of a loop that competes with the kick. |
| CHANNEL EQ | Mix-channel tone controls. Hold SHIFT for HI CUT, LO FREQ, MID Q and HI FREQ, and for fine turns of HI GAIN and OUTPUT GAIN. Start with cuts before boosts. |
| PARAM EQ | Four bands with more precise frequency and bandwidth. Use SHIFT for bands 3 and 4. Sweep a narrow cut across a ringing tone. |
| DYNAMIC EQ | Four stereo-linked bands with level-dependent gain. Tap the band, drag for frequency and gain, then set RANGE and threshold. Try De-ess on sibilants or Tame Kick on an uneven bass drum. The graph shows the input and changing response. |
| MULTI MODE FILTER | Choose which band passes. Low-pass softens the highs, high-pass removes lows and band-pass isolates the middle. RESONANCE emphasizes the edge. |
| COMPRESSOR | Reduces peaks above a threshold. Set attack to keep or soften the hit, release to recover before the next one. Match output by ear when comparing. |
| LIMITER | Restrains high peaks. Reduce the incoming level if it has to work all the time. |
| TRANSIENT | Reshape the hit and its body. Pull tail energy out of a roomy drum without cutting its start. |
| DUCKER | One track's triggers can lower another signal, an EXTERNAL MIDI track's too. Choose the trigger source, then tune the timing and depth against a kick. |

## Echo, space and modulation {timefx}

Start with a single dry hit followed by silence. A repeat, a reverb tail and a moving filter become obvious when nothing else is playing.

| DELAY and TAPE ECHO | Time, feedback and mix form repeats. DELAY's DIGITAL mode crossfades between times. TAPE glides with pitch changes and darker repeats. TAPE ECHO adds its own tape-style character. |
| PING PONG DELAY | Alternates sides. Compare PING PONG and CROSS with a stereo source. Set tempo sync, cuts, width, feedback and mix. |
| REVERB and PLATE REVERB | Give the sound a space. Plate offers PRE DELAY, ROOM SIZE, DECAY, DAMPING, TONE and MIX. Add pre-delay to hear the direct note first. |
| REVERSE REVERB | Reflections swell for TIME, from 80 to 1200 ms, and stop. Use SHAPE, TONE, WIDTH and MIX RATIO to fit the swell before the next hit. |
| CHORUS, FLANGER, PHASER | Chorus layers slightly moving copies. Flanger uses a short changing delay for comb filtering. Phaser sweeps notches. Turn down depth when the pulse disappears. |
| AUTO PAN, TREMOLO, AUTO WAH | Move stereo position, loudness or a filter. Try a slow auto pan and then check the same part in mono. |
| LO-FI, DISTORTION, RING MOD | Reduce resolution, add harmonics through drive or multiply by a tone for metallic sidebands. Turn down effect level when comparing. |
| STEREO IMAGER, FREQ SHIFTER, RESONATOR | Adjust width, add a fixed frequency offset or excite tuned peaks. A frequency shift changes harmonic relationships. A pitch shift preserves them. |
| TRANCE GATE | Pulse the level of a sustained sound. For a 12-step example, see [[trance]]. |

## Tame harsh notes with Dynamic EQ {dynamic}

A cymbal can sound right for most of a bar and sting on one accent. Use one of the four DYNAMIC EQ bands to cut that frequency only when the accent gets loud.

1. Select **PRESETS > De-ess** on a bright voice or cymbal. Tap band 4. Watch the white threshold tick and the meter at the right of the band.
2. Use **FREQ** to find the harsh band. **Q** sets bandwidth. A higher Q narrows a bell. Shelf Q is limited to 2. **GAIN** establishes the resting response you hear whenever the detector is quiet.
3. Lower **THRESH** until the hard sounds cross it. Set a modest negative **RANGE** to limit the maximum cut. Set **RATIO** to decide how quickly the cut grows beyond the threshold. Try the example below.
4. Hold SHIFT to edit **ATTACK, RELEASE, MODE, SHAPE, OUTPUT** and **MIX**. ABOVE reacts to louder material and BELOW reacts to quieter material. OFF disables the band. Each detector measures the original stereo input and applies the change to both sides.

### How much will it cut?

With a **2:1** ratio, an accent 8 dB above threshold asks for 4 dB of reduction. Set RANGE to -3 dB and the cut stops at 3 dB. Lower the threshold to catch more hits, or widen the range to cut each loud hit more deeply.

The plot shows the input spectrum, resting EQ and changing response before output and mix. Use range zero or ratio 1 to hear the fixed band. Locks and modulation address ranges 1 to 4, then OUTPUT and MIX, independent of which band is displayed.

## Play a rhythm with Trance Gate {trance}

Add TRANCE GATE to a sustained part and choose **Wide Pulse** for strong contrast or **Soft Shimmer** for shallower accents.

1. Set **DIVISION** to a straight, dotted or triplet value. **LENGTH** loops the first 1 to 16 steps. Try 1/16 with a length of 12. The rhythm repeats every three beats.
2. Draw the 16 step heights by dragging across the row. Each step has four possible levels. Tap a step number to mute it. With SHIFT you can edit the groups plus **SWING** and **ROTATE**. Change rotation to hear the same rhythm start elsewhere.
3. Set **WIDTH** for pulse duration, **ATTACK** and **RELEASE** for fade edges and **DEPTH** for how far it closes. WIDE GATE's middle levels are -30 and -10 dB at full depth. SOFT GATE uses -6 and -2 dB.
4. Set **STEREO** to linked, delay the right by 1, 2 or 4 steps, read it backwards in MIRROR, or use opposite levels in SPLIT. Check mono when making wide rhythmic changes. DUCK inverts the pattern for timed dips.

### Listen for the downbeat

At 12 steps, the first pulse lands on beat one, then beat four, then beat three of the next bar. After three bars it lines up with the downbeat again.

The gate keeps cycling when transport stops. Play a held pad on its own to hear the selected rate and edge times clearly. Compare bypass with the same fader positions.

## Use the analog filter loop {analog}

The SP-16’s low-pass CUTOFF and RESONANCE knobs control its analog filter. You can put that filter on one part or across the mix.

1. Open **MIXER > ANALOG FILTER SETTING**. Choose **INSERT TRACK** for one part or **MASTER** for the whole mix.
2. Set **INSERT ORDER** where available. Turn on **ACTIVE**. The mixer also gives you **DRIVE** and **HP CUTOFF**.
3. Play a bright part against a second sound. Lower CUTOFF gradually. On a single track the other part should stay bright. On MASTER, listen for the change in both.

### Measure the return time

**MEASURE** under PROCESSOR > EXTERNAL briefly interrupts the filter audio. Use it outside playback for a measured session latency. Open low-pass and turn down resonance and high-pass before measuring. The active MASTER loop's round trip is used for supported MIDI timing compensation. Track and OUT 1-2 insertion in 8CH do not use that compensation.

### Sequence the filter

Add **ANALOG FILTER CTRL** to a track's rack. Its HP CUTOFF, DRIVE and ACTIVE accept locks and LFO. ACTIVE changes at the midpoint. When several controllers are enabled, the lowest track and then lowest insert wins. Bypass or remove all controllers to restore the manual mixer values. Look for a missing-loop warning if the route is silent.

## Meters, spectrum and tuner {meter}

Tap **MASTER** on HOME or MIXER. A peak meter catches brief hits. Integrated loudness measures the programme over time, so the point where you start matters.

@meters

1. Open **LEVELS**, RESET the history and play the loudest section. Read peak, integrated loudness, range and overs. PAUSE holds the programme statistics while live levels continue. Use the target, ceiling, time and range knobs to frame the comparison.
2. Tap **PHASE** for STEREO IMAGE. A mono source keeps the picture near the centre. Compare a wide part with mono playback. Tap **STEREO FIELD** to see the same signal as a **GONIOMETER** and tap again to go back. Knobs 2 and 3 belong to the picture you see. The small panel shows the wave of the signal chosen with **METER**. **SOURCE** does not change it. Set it with **TIME** and **GAIN** and tap it for the full **OSCILLOSCOPE**. For stereo oscilloscope art, set INPUT 2 to OFF and choose **XY**. Use **FLIP X**, **FLIP Y** and **TRAIL** to orient the drawing and sharpen its trace.
3. Choose **METER** with SHIFT + knob 5 on LEVELS or STEREO IMAGE, or knob 1 on TUNER and SPECTRUM. Select MAIN OUT, DRIFTNET, a track or EXT IN 1-2.
4. For **TUNER** play a single sustained note. Choose needle or strobe, set A4, channel, span and tolerance. In **SPECTRUM** drag across the graph for frequency, note and level. HOLD freezes both analysis views.

## Crossfade groups {xfader}

From MIXER open XFADER. Assign the kick and bass to A and a second pair of tracks to B. Group membership follows the playing pattern.

@crossfade

1. Tap a track chip to change its group. Touch A, then B. At each edge one group fades away. In the centre both are at full level, so leave headroom.
2. Set **HP A**, **HP B** and their resonances to thin one side as you change groups. OFF leaves a group's filter alone.
3. Choose **AUTO LENGTH** at 1, 2, 4 or 8 pattern lengths. Tap AUTO to travel across, then again to stop the travel. Drag the fader or turn the selector for manual moves.
4. Set **TOUCH STRIP** to XFADE for control from other screens. **XFADER OFF** restores full tracks. The fader starts at A in a new session, with no crossfade applied until the section is used.

### Rehearse the change

Leave a hi-hat outside both groups. Move from A to B over a bar. Use the hat as a reference while the kick and bass give way to the second pair. Repeat the move with AUTO LENGTH set to one pattern.

## Perform with XY FX {xy}

Tap the square icon on HOME. The same gesture can change two parameters together. Start with FILTER, low dry/wet and a short release.

1. Select the effect on the left. Choose **OUTPUT**. Drag on the pad. Right increases X, up increases Y. Use **X PARAM** and **Y PARAM** to change assignments. A turn of X or Y briefly plays the effect.
2. Set **DRY / WET** and **RELEASE**. Press **HOLD** to keep the last position. **STRIP** plays the diagonal. **LIMIT** protects the wet path at -0.3 dBFS by default.
3. Tap **TRACKS**. FULL MIX processes the chosen output. A first pad tap selects just that track. Add or remove pads, then DONE. XFADER A and B follow their pattern groups without moving the fader. **BYPASS** retains the assignment for later.
4. Test one filtered track against a dry kick. On MASTER the selected tracks are processed after their faders and before Master FX. Sends and input monitoring remain separate. On a jack or pair only the chosen tracks already routed there are processed.

### Choose a gesture

FILTER / REVERB and FILTER / DELAY combine two jobs. Try FLANGER, PHASER, LO-FI, DISTORTION, CHORUS, VINTAGE PITCH, FREQ SHIFTER or RESONATOR for tone. DELAY, REVERB, PING-PONG, SPIRAL and ECHO OUT leave time behind the gesture. LOOPER, BEAT REPEAT, GATE and TAPE STOP rearrange or interrupt it. LOOPER can reverse.

## Marble and gravity {marble}

Open XY FX. For the first trial choose a quiet sound with a clear change from left to right. Enable **MARBLE** and flick across the pad. Touch again to catch the moving point.

![SYNTH SWEEP has ECHO enabled. MARBLE is active and GRAVITY is set to ZERO.](images/marble.png)

| GRAVITY OFF | The point slows and fades over RELEASE. HOLD sustains its movement. Turn HOLD off to start the fade. |
| GRAVITY ON | A flick curves down. A stationary point can drop. HOLD sustains bouncing. |
| GRAVITY ZERO | A flick keeps its speed as it bounces, even with HOLD off. Use a second touch to catch it or switch to OFF for the fade. |

Tap GRAVITY or press the selector on it to cycle the three choices. Switching off MARBLE resets GRAVITY. At minimum RELEASE of 10 ms, MARBLE temporarily uses 1.50 s. Turn RELEASE to store another time.

### Make a sound in the effect itself

**SYNTH SWEEP** adds a waveform with pitch, cutoff and level. Choose supersaw, saw or square and free or semitone steps. **NOISE SWEEP** adds white or pink noise through a high-pass or band-pass filter. Choose **ECHO** to repeat just that generator every half beat, including after a short tap. Each generator remembers its own echo switch.

# Modulate and perform

## Modulate a control with an LFO {lfo}

A low-frequency oscillator makes a repetitive control shape. Try changing a sustained sample's pan with it.

1. In TRACK MENU open **LFO**. Set DESTINATION to PAN, SHAPE to SINE and DEPTH to a small positive value. Check the moving position rather than the stored number alone.
2. Set SPEED. Free-running SPEED counts backwards on the dial. Zero is about 16 Hz, 21 about 2 Hz and 127 one cycle in 16 seconds. Turn on SYNC to use note values. PHASE OFFSET changes where the shape begins.
3. In **SETTING**, choose FREE, TRIGGER or ONE SHOT. TRIGGER restarts on the chosen hit. ONE SHOT makes one pass. Choose PAD, STEP or both and try Random Start to vary that start. Compare triangle, saw, square, pulses and random with sine.
4. Hold SHIFT for **DESTINATION 2** and **DEPTH 2** on knobs 4 and 5. Both follow the same shape. Give them opposite depths to move related controls in opposite directions.

With LFO or AT quick controls selected, hold SHIFT and tap a linked parameter to remove that source. UNDO restores the link.

**START** and **LENGTH** on Sample tracks are read at each hit and stay within the source or slice. **STEP PROB** varies the chance of a trigger. **STEP MUTE** can suppress hits, locks and ratchets. Try synced square at two steps for alternate hits. Live pad hits and saved mutes remain independent.

## Shape a second envelope {modenv}

A filter can open quickly and settle slowly while the volume stays even. Use the modulation envelope for the filter and the amp envelope for level.

@modenv

1. Add an effect with a cutoff control. On **AMP ENVELOPE** select **ENV DEST** and find the filter and slot. Hold SHIFT to see the modulation envelope.
2. Use **ATTACK**, **HOLD** and **DECAY** on knobs 1, 2 and 5 or drag A, H and D. Set signed depth with knob 6. Zero or NONE disables the route. ENV DECAY at AMP follows the amp shape.
3. Play repeated notes. Use a positive depth with a low cutoff for an opening sweep. Compare negative depth with a higher starting cutoff.
4. The LFO page's **SETTING** can also set ENV and AT targets and depths. On note-output tracks it offers AT MODE for PAD pressure instead.

### Isolate the movement

Hold one note and set the modulation depth to zero. Listen for the filter to stay still. Restore the depth and play again. If the note fades before the sweep finishes, lengthen the amp envelope or use a longer source.

## Play with aftertouch {pressure}

Aftertouch begins once the note is held. A light tap can start an ordinary sound and pressure can open its filter.

1. Under **UTILITY > PADS & STRIP > AFTERTOUCH SETTING**, assign one destination and set its low and high values. Enable **AT MAPPINGS** on the Sample track's LFO settings. Try a narrow range first.
2. Press the pad and keep it down. Add pressure. In AFTERTOUCH FEEL set sensitivity, curve, threshold and attack until small deliberate moves are easy. These feel settings belong to the machine.
3. Set **AT RELEASE** for how the sound settles after lift. The project stores a release time and mappings can override it. Incoming channel or poly pressure can feed a track's routes.
4. On EXTERNAL MIDI, choose OFF, CHANNEL or POLY for AT MODE. Match the receiver. Channel pressure changes one channel together. Poly pressure addresses individual held notes.

> For MIDI CC, volume or send that moves on the display without a change in sound, check the receiving control or bus. A post-fader send at zero track volume has no signal to move.

## Inspect the modulation matrix {matrix}

The matrix shows what changes a parameter on the selected track. Use it when a control seems to move by itself.

![One route links the LFO to band 1 range on the first effect. The grid shows its signed depth.](images/matrix.png)

1. On a page with the desired encoder, hold SHIFT and tap **AT** or **LFO** in the header. Turn the supported knob to set modulation depth. Tap the source again or use BACK to leave the assignment. The stored base stays available.
2. Go to **TRACK MENU > AUTOMATION > MATRIX**. Use **GRID** to see destinations against sources or **LIST** for live value, depth and state. Filter ALL SOURCES or ONE TARGET to follow a specific change.
3. Select a route. Turn **MOD DEPTH**. Where the route permits, choose **AT** as DEPTH CTRL and adjust **AT AMT** to let pressure govern modulation amount. Use the selector push for details. Inspect OFFLINE or MUTED before creating another link.
4. Use **MUTE** for a reversible comparison of an editable route. Check for a **CLIP** marker on a hosted parameter. Open the clip to see step values. The matrix also lists ENV, VEL, MIDI and STRIP where used. A strip readout normally keeps the base while a marker follows the live value.

## Assign the touch strip {strip}

The touch strip has dedicated PITCH and REPEAT modes plus USER1 and USER2. Some performance pages can take over its motion.

@strip

1. Hold strip **MODE**, then turn an assignable control on its normal page. A free place joins USER1, or USER2 if already selected. Repeat the gesture on the same control to remove it. Each control responds once per hold.
2. Hold MODE and release without turning to open the editor. Tap a USER bank and choose **ASSIGN**. Select a slot and target or use ADD for a recently moved control. Each bank holds eight.
3. Set bottom, top, curve, smoothing, direction and active state on the six knobs. With Touch Arp off, tap a meter on PLAY to edit that mapping. Presets leave mappings intact.
4. In UTILITY > PADS & STRIP, **STRIP ACTS ON** chooses held pads, selected track or all tracks. USER2 XY FX sends that bank to XY, where the strip's **HOLD** keeps the effect on after you let go. A strip assigned to XFADER or XY can take precedence over scratch or ordinary mapping.

## Bend, repeat and scratch {repeat}

Make three short tests on a held sound. Each starts with a different strip mode.

| PITCH | Set range and BIPOLAR or UP in TOUCH STRIP. Bipolar centres at zero. UP starts at zero at the bottom. Plug-ins use a nominal two semitones either way, or zero to +2 in UP. MIDI-dialect instruments can interpret bend with their own range. |
| REPEAT | Hold a pad and slide to choose speed. Pick four original zones, six including triplets, or eight from 1/2 to 1/64. PRESSURE follows continuing pressure. FIXED keeps the first hit's velocity. HOLD keeps the rate for held pads. On a GATE or TOGGLE track lifting the pad ends the last repeat. On ONE SHOT it rings out. |
| SCRATCH | SHIFT + MODE enters or leaves. Start a sample and scrub. VELOCITY and DIRECT position are the two scratch laws. HOLD retains the platter position after lift. |

REPEAT PRIORITY determines whether held pads or STRIP ACTS ON wins. In plug-in SCALE mode each held pad can repeat its own note. Release just one to hear the others continue. With playback stopped, the first hit sounds immediately and repeats use the current tempo.

## Play the Touch Arp {arp}

Touch Arp plays directly into the selected instrument without using a MIDI FX slot.

1. Hold MODE and release. Select USER1 or USER2, an EXTERNAL MIDI or PLUGIN track and **PRESETS > GATE ARP**. Use NOTE intervals for a chord or set **NOTES > HELD KEYS** and hold scale pads or input keys.
2. Touch the strip. With STRIP set to gate, slide up for longer notes. Switch STRIP to rate or pitch to change that dimension. Turn knob 1 to move in scale. HOLD sustains after you lift.
3. Tap **SCALES** on PLAY. Choose a root and scale, or use knobs 5 and 6. The next arp hit uses it, even under HOLD. Choose TRACK to follow the track root again. BACK or PIANO ROLL returns to PLAY and knob 5 resumes octave control.
4. **LINK PADS** gives SCALE pads the same root and scale. Drum Map keeps its assignments. With HELD KEYS, HOME shows ARP KEYS and the inputs feed the arp. REC keeps the input notes. The generated phrase is live.

> To keep an arpeggiated effect as a new note pattern for an external instrument, try ARP in the MIDI FX chain and FREEZE TO PATTERN.

# Connect and synchronize

## Choose one clock leader {sync}

Two machines can agree on tempo and still disagree about beat one. Set one leader. Test tempo, beat phase and transport separately.

| INTERNAL | DriftOS sets tempo. Enable MIDI OUT CLOCK and START/STOP/CONTINUE if another device should follow. |
| MIDI CLOCK | Enable MIDI IN CLOCK and match transport and SONG POSITION settings. Turn off return clock on the other machine. |
| PRO DJ LINK | Connect compatible players by LAN. No router is needed: on a plain switch DriftOS gives itself an address in about ten seconds. AUTO announces DriftOS to the players and follows the tempo master. MASTER PLAYER 1–4 follows one player and sends nothing. Select BPM, BEAT or BAR to control alignment. |
| AUDIO IN | Choose AUDIO IN SOURCE, play a steady beat and watch AUDIO INPUT BPM. Tap **BEAT 1** on a downbeat. AUDIO IN OFFSET moves DriftOS up to 50 ms early or late. |
| ABLETON LINK | Connect to a shared IPv4 network. Choose start and stop sync under LINK SETTING if you want transport to be shared too. |

**CLOCK LOSS** chooses KEEP TEMPO or STOP. **CLOCK WHILE STOPPED** keeps eligible outgoing clocks running during a pause. **CLOCK OFFSET** moves everything one port sends up to 50 ms early or late.

DIN and USB have their own OUT MODE. OUT sends this instrument's data. OUT+MERGE A/B adds the chosen input. THRU A/B forwards that input. Use MIDI PORTS to choose directions and check for a loop if one strike produces two notes.

## Link and Web Display {lan}

Use wired Ethernet on a trusted IPv4 network. Connect sampler and computer to a switch or router. A direct cable can work with compatible local addresses.

### Share tempo with Ableton Link

Enable Link on the other machine and choose it as SYNC SOURCE. Look for peers or the sync badge. If two interfaces share a subnet, try one cable. USB requires a network interface. A stock USB-B MIDI or storage connection does not supply one.

### Use Web Display

1. Open **UTILITY > DISPLAY** and turn on **WEB DISPLAY**. Enter the displayed **BROWSER ADDRESS** in your browser, including port 8080. The page connects straight away; DriftOS 0.0.7 and earlier ask for the 8-digit code shown on the sampler first. One browser at a time can control the screen. The hardware panel has priority.
2. Click to tap and drag to move a finger. Scroll to turn the selector and right-click to press it.
3. When a text field opens, type or paste from your computer. In **BROWSE > FILTER TYPE > TEXT**, type a sample name and press **Enter** to search. Use the left and right arrows to move the cursor, **Backspace** or **Delete** to edit, and **Ctrl+A** (**Command+A** on Mac) to select all. **Escape** cancels the dialog.
4. Select **Disconnect** or turn the service off at the sampler.

Below the connected screen, **Source code for this build** opens the exact development revision or the source archive for a release.

> Web Display starts off at launch. Heavy audio processing can temporarily slow the display. If WAITING FOR ETHERNET appears, check the cable and IPv4 address. The screen and controls use plain HTTP. Anyone on the trusted local network can connect while Web Display is on; keep the service on the trusted local network.

## Record with DriftNet on Mac {network}

DriftNet carries audio over Ethernet. It can record many of the sampler's parts simultaneously.

1. Install **DriftNet for Mac 0.6.4 or newer** with its CoreAudio device. Connect both machines with one Ethernet cable or on the same wired network and allow local network access. [Downloads](https://github.com/hdslave/DriftNet/releases)
2. On the sampler set **UTILITY > AUDIO > NETWORK AUDIO > CONNECTION** (SEND 16 TRACKS in 0.0.7) to **AUTO**. In DriftNet leave **DriftNet** selected (or choose **VBAN / Emberline** to use VBAN); it finds the only compatible SP-16 and starts the stream automatically. The display reads **FROM MAC** for PROTOCOL. On a direct cable with no router, leave the Mac's Ethernet port on **Using DHCP**: macOS assigns a 169.254.x.x address and DriftNet newer than 0.6.5 gives the SP-16 a temporary address.
3. In the recording app choose **DriftNet SP-16** at 48 kHz. Assign track 1 to input 1-2, track 2 to 3-4, through track 16 on 31-32. Keep output on your listening interface.
4. Test one panned sound before recording all tracks. To change protocol, stop the Mac route and choose the protocol; DriftNet connects the sampler again. OFF on the sampler stops streaming.

**Manual routing.** With CONNECTION on OFF, set PROTOCOL and the four MAC IP fields, then choose MAC IP or MULTICAST. Changing an address later turns CONNECTION off until you choose MAC IP again. DriftNet's **STEREO TRACKS** and **STEREO BUSES** are independent. Full stereo provides 32 track channels and four bus pairs. **NETWORK MASTER** selects the side of the analog filter. Global mute leaves dry input live.

VBAN sends six fixed 44.1 kHz, 24-bit streams on UDP 6980. Four carry tracks and the others carry master and buses. Local peers can request unencrypted audio. Use a trusted LAN. See the [network reference for repair and older layouts](https://github.com/hdslave/DriftOS/blob/v0.0.8/README.md#driftnet-network-audio-to-a-mac).

# Save, transfer and finish

## Save and reopen a project {project}

A project is one folder with the music and the samples it uses. Copy the folder to move it.

1. Tap the paper icon for **PROJECT**. The first **SAVE** asks for a name and place. Later ones update the project at once. **SAVE AS** goes on in a new copy. **SAVE TO USB** writes in **PIONEER DJ SAMPLER/Projects/** on the stick. **CREATE NEW** opens an empty project.
2. **OPEN** scans storage in the background. Sort by NAME, SIZE, SCENES, LOCATION or TIME. SCENES counts populated scenes. Tap a heading again to reverse it. Tap a project to select it, again to open it. **ACTIONS** renames, duplicates or deletes.
3. After changing a stick, tap **REFRESH**. CANCEL stops waiting, but an import that is already writing finishes in the background.
4. **PROJECT NOT SAVED** after opening a stock project means its DriftOS copy could not be written. You can play and edit it. Leave the DriftOS stick in: without it DriftOS closes, and unsaved edits can be lost. SAVE once that stick can be written, or SAVE TO USB on another.
5. **PROJECT IMPORTED** names settings of another app that DriftOS does not use. They stay in the original file and in packages saved from the project.
6. SAVE names samples and plug-ins' files it could not find or fit. **UTILITY > SYSTEM > COPY SAMPLES INTO PROJECT** on OFF leaves samples in place. **MISSING SAMPLES** lists files that Sample tracks still need in any scene. Put one back at its old path or reassign it.

### Recovery and undo

RESUME can reopen the working session. With RESUME OFF, each start is a new project and unsaved changes are not brought back, so SAVE before you switch off. AUTOSAVE makes a recovery copy once a change has gone unsaved for 1 or 5 minutes, or for 5 minutes while the song plays. OFF stops these copies. While the song plays, DriftOS writes both a little at a time to protect the sound, so a SAVE takes longer.

Every finished recording is a file in **Recordings** at once, whether or not you tapped SAVE. OPEN and CREATE NEW never remove it, but they drop the project's unsaved changes, including which pad plays it. After a restart, RESUME reopens the last project you opened or saved, with the unsaved changes its recovery copy holds. A project you have never saved comes back from its recovery copy too. SAVE AS PACKAGE and EXPORT SCENE write that copy before they finish, so you can take the stick out then. If you pull it at any other time, you lose the changes since the last recovery copy. If DriftOS stops twice within a minute of starting, it opens a new project and says so. One you had never saved is then in the project list as **Recovered**.

**SHIFT + BACK** undoes the last 16 edits, SHIFT + HOME redoes them, SHIFT + UTILITY lists them. Some relinks clear undo history. Save temporary takes first if an operation is blocked.

## Library and USB storage {storage}

Open **UTILITY > SYSTEM > FILES** and choose the internal sampler folder or a mounted volume. Press BACK to go up one level.

SYSTEM marks protected items. **LIBRARY LOCATIONS** adds folders to BROWSE.

**Copy, move and rename.** Mark files for a batch. Review affected native projects before applying relinks. Connect other drives that use the file first. BROWSE sample rename keeps the tempo file with it. A stock project or recovery copy can block a rename.

**Trash and cleanup.** MOVE TO TRASH checks references and offers a confirmation. Restore files to their original paths from Trash. FIND UNUSED SAMPLES checks the working project, saved projects and stock projects on mounted storage. An absent drive cannot be checked. TRASH AUTO-EMPTY at 7 or 30 days removes older entries when FILES opens.

### Long samples

Samples of up to 40 seconds load into memory. A longer one plays from the drive and takes a few megabytes at most, however long it is. All long samples in use can be 1 GB together, about 100 minutes in 16-bit stereo. One more is loaded into memory if it fits. A WAV on the boot stick or the internal disk plays as it is when it has 44.1 kHz, one or two channels, and 16, 24 or 32-bit float samples. DriftOS copies any other long sample to **System/LongSamples/** in its own data folder first, which takes a while the first time you load it. The copies take 2 GB at most, and the ones not used for longest go first. You can delete them while DriftOS is off.

### Eject a drive or leave DriftOS

**Other media.** Hold **USB STOP** for two seconds and wait for confirmation. If reads or writes are busy, wait and retry. USB CONNECT can blink during reads, saves, eject or unverified mounts.

**Boot menu.** Use **UTILITY > SYSTEM > EXIT TO BOOTMENU**, hold SHIFT + BACK for two seconds or SHIFT + USB STOP for 1.5 seconds. Stop any take that is armed or recording first. If asked, OK exits with a recovery copy and CANCEL stays. Leave the boot stick inserted until shutdown.

### The USB stick is read-only

A stick can become read-only after a file-system error. DriftOS can still open its projects, but SAVE fails and says that the DriftOS stick is read-only. Keep that stick in: removing it closes DriftOS and loses unsaved work. If a second stick is connected at the same time, SAVE TO USB can keep the work there. Then switch the unit off, copy the files from the DriftOS stick to a computer and run a disk check on it.

If the power goes during a SAVE, DriftOS may ask you to check the drive. Until you have, keep what ends in **.orphan-1**. It may share data with a project.

## Exchange projects and scenes {interop}

Keep a native **.sixteen** project as the working master. Export a package to move music to another machine.

| OPEN stock | Reads stock projects, packages and supported sidecars. A stock project opens even if its DriftOS copy cannot be saved. Check sample links, routing and an arrangement transition after import. An ambiguous missing path stays missing. |
| SAVE AS PACKAGE > DRIFTOS | Puts the project, its samples, frozen tracks and plug-ins into one **.driftos** file for another machine with DriftOS. It names what it cannot find before it saves. OPEN makes a project of the file and asks before it installs plug-ins. Yours are never replaced. WAVs, SoundFonts and SFZ instruments that plug-ins play go along. |
| SAVE AS PACKAGE > STOCK SP-16 | Exports a stock-compatible **.tpkg** without plug-ins. SAVE TO USB writes to PIONEER DJ SAMPLER/Projects/ on the stick, where stock lists its packages. The open project still needs SAVE. FLAC and MP3 convert to WAV. |
| EXPORT / IMPORT SCENE | Use PROJECT or SCENE MANAGER > FILE. A scene carries tracks and patterns. Check the destination's controller mappings and audio sources. |
| IMPORT TO TRACK | Select a MIDI file in UTILITY > SYSTEM > FILES and insert it on the selected track. Check the destination, then inspect events in SEQUENCE or ROLL. |

### What carries over

The original SP-16 software plays the first four bars and offers four MIDI note fields per step. DriftOS additions may travel in inline data and a matched sidecar. Another editor can change the fingerprint or strip settings. After an edit there, a step whose notes stayed the same still gets back its notes' own velocity, length and start. Keep the native copy and a rendered reference.

GRAIN and WAVE export as stretch OFF for stock playback. TWO BAND maps to MASTER TEMPO. Unfamiliar values in a newer native file can fall back to defaults or be skipped. SAVE AS preserves the original for comparison.

## Render a mix or stems {render}

RENDER AUDIO works offline. Use it for a finished stereo mix, separate tracks or a processed part to sample again.

![These settings send a 24-bit stereo mix of the pattern to the library.](images/render.png)

1. Open **PROJECT > RENDER AUDIO**. Choose OUT1-2 MASTER or other routed stereo pairs. **INDIVIDUAL TRACKS** renders selected stems with their inserts.
2. Choose **PATTERN** or **ARRANGEMENT**. For a pattern choose 1, 2, 4 or 8 repeats. **CUT** ends at the boundary, **WRAP** moves the remainder to the front for looping and **LEAVE** keeps the tail. **ARRANGEMENT** renders the whole song once, individual tracks too, with its mutes and solos. A pattern's stem ignores its track's mute.
3. Choose **LIBRARY**, **EXTERNAL** or **TO TRACK**. LIBRARY writes to **PIONEER DJ SAMPLER/RenderedAudio/** on the boot stick. EXTERNAL uses the same folder on a USB stick, and RENDER asks which one if several are connected. TO TRACK needs memory for the files and an empty track for each, without steps: old steps would play the render. Choose 16-bit, 24-bit or 32-bit float. Leave NORMALIZE off to keep each stem at its own level.
4. Press **RENDER**. It waits for samples that are still loading and names those that are missing. The disk needs room for all the files, or RENDER shows the space needed and free and does not start. A long song takes no extra memory. The live mix is muted while rendering, and CANCEL stops it. Wait for the result before taking a stick out, then audition it.

> Before delivering stems, line them up at the same start and compare with the mix. Earlier builds cut slices wrongly and left WAVE tracks silent: render those again. Record a live input or synth as audio first: it is not in an offline render. In stems a plug-in hears no other track.

# Settings and diagnosis

## Utility at a glance {utility}

Open the gear on HOME. Read **INFORMATION** for build and disk space before reporting a problem.

![Start with the group that matches the setting you want to change.](images/utility.png)

| PLAYBACK | Switch quantize, bars and follow, pad starts, restart or continue, chain order, scene tempo policy, song end, FX LFO restart, mute memory, motion policy, metronome and STOP. |
| SYNC | Internal, MIDI Clock, Pro DJ Link, Audio In or Ableton Link. The chosen source exposes more options. See [[sync]]. |
| MIDI | Project input and output groups, maps and programs. Machine ports, controllers, merge and thru, clock loss and offset. |
| PADS & STRIP | Velocity response, sensitivity, mode select timing, lamps, slice colours, aftertouch and strip settings. |
| AUDIO | Sound Mode, stretch backend, input latency, per-scene master, audio device, USB map, SP-16 audio and network audio. |
| DISPLAY | Theme, brightness, screen saver, waveform, activity, calibration and Web Display. |
| SYSTEM | Resume, autosave, save to stick or internal, standby, date and time, library, files, trash, keyboard map and boot menu exit. |

Theme, pad feel and stop behaviour live on the machine. Live sampler inputs and waveform zoom belong to the session. Keep a native project when transferring stored musical settings.

## Display, pads and clock {display}

Choose a screen theme, adjust the touch response and set the pads to suit your playing.

### Screen and touch

**Theme.** Choose SP-16 CLASSIC, DRIFTOS, DARK, LIGHT, NOIR or CLOUD POP in DISPLAY. Classic is the fresh default. CLOUD POP uses rounded Nunito lettering on frosted glass pads. The selected pad turns lime green. Outlined track numbers mark empty pads. Above the position readout, a lime bubble shows the beat number and bobs with each step. Below the digits, a glass bead lights up for the playing bar. A blue underline marks the bar you are editing. NOIR keeps the screen restrained while track colour remains on the swatch and pad.

**Readability.** Set LCD BRIGHTNESS or SCREEN SAVER as available. TWO TONE waveform shows peak and body separately. SCROLL NAMES off shortens long names. PAD TRIG FLASH starts on and operates the pad lamps. TRACK TRIG FLASH animates tiles. MOTION STEP LEDS lights automation steps dim white.

**Touch.** TOUCH BUTTON RESPONSE at ON RELEASE lets you drag off a button to cancel.

**Readouts.** DSP USAGE, RAM USAGE and CPU TEMP show the audio load, the memory in use and the processor temperature at the top of the screen. CPU TEMP appears where a sensor is reported.

**Start.** The launcher's VHS static fades directly into HOME. Your first press, turn or touch works as usual.

### Pads and clock

**Feel.** Compare LINEAR, harder and softer pad curves and FIXED. Adjust threshold and sensitivity against light and firm taps. Use OVER 1sec to require a hold for mode changes. MUTE LED BRIGHTNESS keeps muted pads visible. PAD PALETTE lights the pads in STOCK colours, paler ones (SOFT) or all in AMBER.

**Time.** In SYSTEM > DATE & TIME choose clock display and offset, then set time or enable NETWORK TIME. SYNC NOW requests one update. The boot stick inhibits AUTO STANDBY.

## Find a missing sound {silent}

Use one simple sound, transport stopped and the volume low. Begin at the earliest point that can make sound.

| Preview only | Push the selector to load the file. Check its Sample track and playable range. |
| Pad switches modes or tracks | Check TRACK and MUTE. SCALE and SLICE address the selected track. Return to PLAY. |
| Pad works, sequence silent | Check track, bar, pattern, FULL trigger, chance, condition, loop, mute and GENERATE route. |
| Track meter moves, MAIN quiet | Check OUT ASSIGN, USB OUT, fader, mute, solo, XFADER and PHONES cue. |
| MIDI moves, no sound | Match port and channel and connect audio. On the EXTERNAL MIDI track set AUDIO and the return volume. |
| Very short 2000 sound silent | Lengthen the region, lower pitch or compare using Drift Sound Mode. |
| Plug-in or frozen sound missing | Check the installed platform build or the project's frozen files. Save before DETACH or substitution. |

## Diagnose timing and load {timing}

Save your work, repeat the same short passage and change one thing at a time. Start with the symptom you can reproduce.

**Wrong tempo.** Check clock source and source BPM. Test a known one-bar loop. Compare RESAMPLE and MASTER TEMPO. For audio follow, align BEAT 1.

**Late attacks.** Inspect silence before the onset, OFFSET, SWING and REC QUANTIZE. Test a tightly trimmed click on the same track. Check INPUT LATENCY for audio capture: a take started by PLAY, QUANTIZE or a bar skips that many more samples. Compare MIDI note and monitoring paths separately.

**Crackles on changes.** Show DSP USAGE and note when it peaks. Bypass a heavy insert, stop unused network streams or close a viewer and repeat. Freeze a compatible instrument or render a stretched part. Change SP-16 audio settings one at a time and relaunch where indicated.

**Interface drops.** UTILITY > AUDIO lists interface state, latency, drift and drops. Test INTERNAL, then reconnect and recall the interface map. Check supported channel pairs and buffer before changing the backend.

### Report a problem

In the [DriftOS issue tracker](https://github.com/hdslave/DriftOS/issues), include the version, platform and the steps that reproduce the problem. Attach the smallest project that demonstrates it and, on the SP-16, the relevant **bootmenu.log** if available.

## Linux and DJS-1000 {platform}

**Linux.** Use the mouse as touch and ALSA or desktop audio through the default device. UTILITY > SYSTEM > KEYBOARD MAP lists and edits bindings. Install Linux plug-ins that match your architecture.

| Play, stop, record | Space, B, G |
| Pads, bottom row first | Z X C V / A S D F / Q W E R / 1 2 3 4 |
| Steps | 5 6 7 8 9 0 - = / T Y U I O P [ ] |
| Bars and modes | F1-F4 for bars. F5-F8 for TRACK, MUTE, SLICE and SCALE. |
| Other panel keys | F9-F12 for SCENE, PATTERN, strip MODE and strip HOLD. |
| Navigation | Home, Esc, Enter. Comma and period turn selector. |
| Encoders | Left and right or Ctrl + 1-6 chooses. Up and down turns. Alt gives fine adjustments. |

**DJS-1000.** The bundled launcher starts an experimental deck profile there. It has not been tried on a DJS-1000 yet, but the [freesp16 boot menu](https://github.com/freesp16/bootmenu/releases) has. The profile has stereo MAIN, PHONES and LINE IN and its own DJ controls. [Deck hardware integration](https://github.com/hdslave/DriftOS/blob/v0.0.8/UPSTREAM.md#deck-hardware-integration)

## Panel shortcuts {keys}

Hold the first button, then press the next. For **SHIFT + BACK**, the length of the press matters. A quick press undoes an edit. A long hold can exit DriftOS.

| Gesture | Action |
| SHIFT + tap BACK / HOME | Undo or redo. |
| SHIFT + touch the UTILITY key | UNDO / REDO: list the steps. Pick one and push the selector to go there. |
| SHIFT + REC | Undo last recording pass outside the samplers. |
| SHIFT + SCENE / TRACK | Scene Manager / Live Sampling. |
| SHIFT + PATTERN once / twice | Pattern length / track loop length. BACK leaves. |
| SHIFT + BAR 1-4 | Reach bars 5-8 in eight-bar mode. |
| SHIFT then step | Copy a step, then paste to following keys while SHIFT remains held. |
| Held step then knob | Set a lock. Add SHIFT after the step for the alternate strip. |
| Held step, then SHIFT + tap a locked readout | Take that lock off. |
| SLICE: held step then pad | Put that slice on the step. |
| SCALE: held step then pad | Put that pitch on the step. |
| NOTE: held step then touch key | Put that note on the step. |
| SHIFT + turn the selector in a list | Jump to the next folder, preset group or section. Without them, go a screenful at a time. In ARRANGER, move the row. |
| SHIFT + selector push on Sample HOME | BROWSE. |
| SHIFT + lit SCALE / SLICE | Set Scale / SLICE screen. |
| SHIFT + strip HOLD / MODE | Generate / Scratch. |
| Hold MUTE + pad | Toggle solo. Add SHIFT to mute the others. |
| SHIFT + tap a MIXER track number | Toggle solo. |
| Hold STOP and press PLAY | Gate Play from step one. |
| Hold SHIFT + BACK two seconds | Exit to boot menu where available. |

## SP-16 audio preferences {audioprefs}

**UTILITY > AUDIO > SP-16 AUDIO** groups machine settings that apply after a relaunch. Press the selector on a row, select a value and press again to save.

| Buffer Size | Sets frames x periods on MAIN and LINE IN. 64 x 2 has the shortest delay. Try 64 x 3 or 128 x 2 if a heavy project crackles. |
| Filter Return Headroom | Requests a deeper buffer for return capture. Keep it enabled for normal use. |
| Phones / Send Headroom | Adds queue margin for the two auxiliary playback paths. |
| DSP Helper and Adaptive DSP Split | Share track work with the helper thread when the platform can schedule it. Hosted plug-ins and the bus chains stay on the main audio thread. |
| Playback Dither | Adds low-level noise during output quantization. Default OFF. |
| Audio Diagnostics | Records timing and recovery statistics for comparison. Default OFF. |

A row marked CONFIG is set at launch. Review **driftos.conf** before changing a value there. Keep a working copy of it. The MAIN and LINE IN default is 64 frames by two periods at 44.1 kHz. A bigger buffer gives more queue margin and adds delay.

**UTILITY > SYSTEM > DEBUG** holds experimental features. All are OFF at first and work at once. EFFECTS REST BELOW lets effects rest under the hiss of an input.

**STRETCH ENGINE** offers WSOLA, PVOC, TWO BAND and NONE. PVOC uses a frequency-domain stretcher. Compare sustained tones and percussive material at the same tempo. With NONE, a track relying on MASTER TEMPO can fall back to speed-changing playback. TWO BAND on the track has its own playback selection.

## Glossary {glossary}

| Attack and release | Attack sets how quickly a sound or effect comes in. Release sets how long it takes to fade after the note or trigger ends. |
| Bar and pattern | A bar contains four beats on this sequencer. A pattern groups steps for all the tracks in one scene. |
| Bus and stem | A bus combines or routes audio. A stem is a separate recording of one track or grouped signal. |
| CC and clock | Control Change moves a MIDI parameter. Clock synchronizes the pulse. Transport messages start, pause or continue the run. |
| Dry and wet | Dry is the original sound. Wet is the processed sound. Turn up the wet level on a reverb to hear more of the room. |
| Frame and slice | A frame holds one instant of audio across all channels. A slice is a playable region of a recording. |
| Gate and velocity | Gate sets how long the note stays on. Velocity describes the initial strike. Aftertouch measures pressure while you hold the pad. |
| Lock and lane | A lock recalls a control value on one step. An automation lane shows those values or a recorded movement over time. |
| Quantize and swing | Quantize places an event on a grid. Swing delays alternate intervals. |
| Send and return | The send feeds a shared processor. The return brings processed audio back to the mix. |

## Edition and credits {edition}

This edition describes the [DriftOS 0.0.8 release](https://github.com/hdslave/DriftOS/releases/tag/v0.0.8).

### The instrument

hdslave and the [DriftOS contributors](https://github.com/hdslave/DriftOS#contributors) maintain the project independently. The project credits identify the upstream code, designs and authors. TORAIZ and SP-16 identify compatible Pioneer DJ / AlphaTheta hardware.

### How the examples were checked

The screenshots use the SP-16 CLASSIC software renderer at revision 0c5ecb8e with generated sounds. The diagrams explain controls, signal flow and timing. The workflows were traced through the source and its documentation. Physical hardware, peripherals and third-party instruments were outside this edition's verification run.

### More listening practice

For interactive listening exercises and comparisons with the original SP-16 software, visit [DriftOS Quest](https://github.com/hdslave/DriftOS/tree/main/docs/quest). You can use either guide independently.

### Credits and licence

The stick includes LV2 and Serd notices in **apps/driftos/LICENSES.txt**. The standalone executable comes with a separate notices file.

This manual and the DriftOS imagery follow the repository's AGPL-3.0-only license. Inter, Nunito and JetBrains Mono are distributed under the SIL Open Font License.


## Index A to M {indexam}

| Ableton Link | [[sync]], [[lan]] |
| Aftertouch | [[pressure]], [[matrix]] |
| Amp envelope | [[amp]], [[modenv]] |
| Analog filter | [[analog]] |
| Arpeggiator | [[midifx]], [[arp]] |
| Arrangement | [[song]], [[render]] |
| Audio interface | [[output]], [[timing]] |
| Automation | [[locks]], [[motion]], [[clips]] |
| Autosave | [[project]] |
| Backup | [[install]], [[project]], [[storage]] |
| Bars and lengths | [[bars]], [[poly]] |
| Boot menu | [[boot]], [[storage]] |
| BPM | [[tempo]], [[stretch]] |
| Browse and preview | [[load]], [[browse]] |
| Build and edition | [[edition]] |
| Calibration | [[display]] |
| CC messages | [[midi]], [[learn]] |
| Chain, devices | [[rack]] |
| Chain, patterns | [[chain]] |
| Choke groups | [[setting]] |
| CHOP and slices | [[slices]], [[slicesound]], [[kitcut]], [[exportcuts]] |
| Chord pads | [[chords]], [[voicing]], [[chordpads]] |
| CLAP | [[plugin]], [[bundle]] |
| Clock | [[tempo]], [[sync]], [[timing]] |
| Compressor | [[eqfx]] |
| Conditions | [[chance]] |
| Controls, first steps | [[start]], [[panel]] |
| Count-in | [[record]], [[tempo]] |
| Crossfader | [[xfader]] |
| Cue and headphones | [[output]] |
| Decks | [[deck]], [[deckplay]], [[deckloop]] |
| Delay | [[timefx]] |
| Display | [[lan]], [[display]] |
| DriftNet | [[network]] |
| Drum machine | [[drummachine]], [[plugin]] |
| Dynamic EQ | [[eqfx]], [[dynamic]] |
| Effects | [[rack]], [[eqfx]], [[timefx]], [[xy]] |
| Envelopes | [[amp]], [[modenv]] |
| Euclidean rhythm | [[generate]] |
| Export | [[exportcuts]], [[interop]], [[render]] |
| External MIDI | [[midi]], [[external]] |
| Files and Trash | [[storage]] |
| Follow actions | [[chain]] |
| Freeze | [[midifx]], [[freeze]] |
| Generate | [[generate]], [[rhythms]], [[woggle]], [[kit]], [[kitstyle]], [[beats]], [[melody]], [[jam]] |
| Glossary | [[glossary]] |
| Grain | [[grain]] |
| HOME | [[home]], [[track]] |
| Input, audio | [[take]], [[overdub]], [[thru]] |
| Installation | [[install]], [[plugin]] |
| Keyboard | [[keyboard]], [[platform]] |
| LFO | [[lfo]], [[matrix]] |
| Live sampling | [[live]], [[onetrack]], [[overdub]], [[retro]] |
| Locks | [[locks]], [[clips]] |
| Loop points | [[playback]], [[zoom]] |
| LV2 | [[plugin]] |
| Marble | [[marble]] |
| Metronome | [[record]], [[tempo]] |
| MIDI | [[midi]], [[keyboard]], [[learn]], [[midifx]] |
| Mixer | [[signal]], [[mixer]], [[output]] |
| Modulation matrix | [[matrix]] |
| Mute | [[mute]], [[keys]] |

## Index N to Z {indexnz}

| Network | [[lan]], [[network]] |
| Note length | [[roll]], [[midi]], [[midifx]] |
| Offset | [[offset]] |
| Oscilloscope | [[meter]] |
| Output routing | [[signal]], [[output]], [[thru]] |
| Overdub | [[overdub]] |
| Package files | [[interop]] |
| Pads and colours | [[panel]], [[pads]], [[setting]] |
| Pan | [[mixer]] |
| Pattern changes | [[bars]], [[manage]], [[chain]] |
| Paul Stretch | [[edit]] |
| Piano roll | [[roll]], [[rolltime]], [[slink]] |
| Pitch | [[scale]], [[repeat]] |
| Play and pause | [[transport]] |
| Plug-ins | [[plugin]], [[bundle]], [[freeze]], [[clips]] |
| Polymeter | [[poly]], [[retro]] |
| Probability | [[chance]], [[lfo]] |
| Project files | [[project]], [[storage]], [[interop]] |
| Quantize | [[tempo]], [[offset]], [[rolltime]], [[chain]], [[take]] |
| Randomize slices | [[random]] |
| Record audio | [[take]], [[selection]], [[live]] |
| Record events | [[record]], [[motion]], [[roll]] |
| Recovery | [[install]], [[project]] |
| Render and stems | [[render]] |
| Repeat | [[repeat]] |
| Resample | [[stretch]], [[take]], [[onetrack]], [[render]] |
| Retrigger | [[offset]] |
| Retroactive capture | [[retro]] |
| Reverb | [[timefx]] |
| Rhythm library | [[rhythms]] |
| Sample playback | [[load]], [[playback]], [[zoom]] |
| Save and reopen | [[boot]], [[project]] |
| Scale | [[scale]], [[arp]] |
| Scenes | [[model]], [[manage]], [[chain]] |
| Scratch | [[repeat]] |
| Sends | [[signal]], [[mixer]] |
| Sequence | [[beat]], [[step]], [[offset]] |
| Settings | [[utility]], [[display]], [[audioprefs]] |
| Shortcuts | [[keys]] |
| Silence, diagnosis | [[silent]] |
| Slink | [[bundle]], [[slink]] |
| Solo | [[mute]] |
| Sound modes | [[sound]] |
| Spectrum and tuner | [[meter]] |
| Step keys | [[panel]], [[beat]], [[step]] |
| Stop | [[transport]] |
| Stretch | [[stretch]], [[edit]], [[audioprefs]] |
| Swing | [[tempo]], [[rolltime]], [[midifx]] |
| Sync | [[sync]], [[lan]] |
| Tempo | [[tempo]], [[stretch]] |
| Timing Correct | [[record]], [[tempo]] |
| Touch strip | [[strip]], [[repeat]], [[arp]] |
| Track types | [[types]] |
| Trance Gate | [[trance]] |
| Undo and redo | [[project]], [[keys]] |
| USB | [[install]], [[stick]], [[output]], [[storage]] |
| Velocity | [[setting]], [[keyboard]] |
| Wavetable | [[wave]] |
| Web Display | [[lan]] |
| Woggle | [[woggle]] |
| XY FX | [[xy]], [[marble]] |
| Zoom | [[zoom]] |
