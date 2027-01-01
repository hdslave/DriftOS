# MIDI performance and sample search

## MIDI effects

On an external MIDI or plug-in track, open a MIDI FX slot and choose **SELECT FX**. The three slots run in order. Hold **SHIFT** for controls beyond the first six. **PATTERN OFF** plays the pattern dry. Recording a live key keeps the original key. On an external MIDI track, **FREEZE TO PATTERN** writes the result to steps.

The first eight IDs still select Gate, Velocity, Shift, Note Echo, Arp, Ratchet, Swing and Pitch. IDs 9–13 follow [EMBER16](https://github.com/spember16/ember16/tree/fb681824c1734f67bf81f6d23022cd9b2b51fe81).

| Effect | What to try |
| --- | --- |
| Harmonizer | Add up to three voices, set their level and keep or remove the original note. SCALE uses the project's master key. Without a key, intervals are semitones. |
| Quantizer | Snap pitch to a scale. Select a root and choose nearest, up or down. KEY follows the project and passes notes through if the project has no key. |
| Strum | Set the spacing in milliseconds. Pick up, down, alternating or random order and a velocity ramp. For predictable sorting, send the chord together. |
| Humanize | Vary attack time, velocity and length. Timing adds up to the selected number of milliseconds. |
| Chance | Combine a probability with EVERY to let the first note and every Nth note after it take a probability roll. |

The following controls are based on the [Yamaha RM1x Owner's Manual, pages 56–63](https://data.yamaha.com/files/download/other_assets/2/319182/RM1xE1.pdf#page=56). They use DriftOS's sequencer and note queues. They do not load Yamaha sequence files.

| Effect | What to try |
| --- | --- |
| Grid Groove | Choose STEP 1–16 and set pitch, clock, gate and velocity offsets. Select another step to edit it. The groove repeats each bar. |
| Unison | Set one to eight voices at the same pitch. Add an octave line and two semitone intervals. Some receivers combine repeated notes of the same pitch. |
| Play FX | Stretch the track's step spacing from 25% to 400%. The first enabled Play FX slot controls the grid. CLOCK moves the track by up to 480 clocks either way. GATE scales note duration and VEL OFFSET changes velocity. |
| MIDI Delay | Set clock spacing, first repeat level and repeat count. Feedback can vary velocity, pitch, gate and spacing. Turn FB NOTE past +24 to select random pitch. SHIFT shows FB CLOCK. |
| Arp | ALT 2 repeats the top and bottom notes. ORDER selects pitch sorting or the order in which keys were pressed. LATCH holds the chord. |

A quarter note lasts 480 clocks. Negative shifts need sequence data. Live input cannot play before a key is pressed. A step moved before the start of PLAY first sounds on the next pass. The combined advance across slots is capped at one quarter note. Dense stacks can exhaust the fixed queues, especially when the output of a harmonizer also feeds a long delay.

## XY MIDI

In **UTILITY › MIDI › PROJECT SETTING (MIDI OUT)** enable NOTE/CC and choose **XY MIDI CHANNEL**. OFF is the default. Map **XY X CC**, **XY Y CC** and **XY TOUCH CC** to separate controllers on the receiving instrument. X and Y start at CC 85 and 86. Select OFF below zero to disable an axis. **XY REVERSE** flips X, Y or both.

The shared XY FX pad and its strip send 7-bit values to the enabled unit output ports. Touch sends 127 when engaged and 0 on release. Reassigning the gate releases the old controller. Motion is limited to about 100 updates per second and consecutive duplicate values are skipped. Choose CC numbers the receiver assigns to parameters. Avoid bank selection, data entry and RPN/NRPN controls unless the receiver specifically calls for them.

## Plug-in output

Open **UTILITY › MIDI › PROJECT SETTING (MIDI OUT) › PLUGIN MIDI**. The track number on each row identifies the **source**. Both destinations default to OFF. Use plug-ins that generate CLAP notes or MIDI 1.0 note messages. Rescan plug-ins after upgrading if a generator was missing.

1. Put the generator on track 1. Set **T1 NOTE THRU** to **TRACK 2** to play a second instrument, or **MIDI 3** to send to external channel 3. External output follows the project's NOTE/CC switch and port routing.
2. Set **T1 CAPTURE** to **TRACK 2**. Press REC and run the transport. Generated pitches and velocities enter the pattern through the normal recorder. A note track records the held length. One-shot sample tracks have no LENGTH.
3. For multichannel output choose **BY CHANNEL** instead. Channel 1 records to track 1, channel 2 to track 2 and so on. Check the destination tracks before recording. Turn off REC to finish.

Thru and Capture operate independently. Monitoring is delayed one render block and recording compensates for that delay. Feedback loops are suppressed. CLAP's do-not-record flag applies to capture. The host merges note output ports on an instrument and handles up to 128 generated events per block. Overflow and wildcard chokes release the source's held notes. This route carries notes from track instruments. Insert effects, arbitrary controller streams, SysEx and MIDI 2.0 are outside its scope.

## Sample search

Use **BROWSE › SAMPLE ACTIONS › TOGGLE FAVORITE** or hold **SHIFT** and press the selector on a file. Favorites and the 64 most recent successful sample loads are saved in machine settings by library path. Disconnected locations remain bookmarked. Reconnect the volume to see those samples again.

**FILTER TYPE** opens FOLDER, TEXT, FAVORITES, RECENT, DRUMS, BASS, LOOPS, VOCALS and the project matches. **MATCH PROJECT BPM** uses a window of three BPM on either side. **MATCH BPM + KEY** also requires the project's master key. **BACK** returns to the previous folder view.

In TEXT, a plain phrase still matches a filename substring. Combine fields with spaces to narrow results before the result limit is applied.

| Search | Finds |
| --- | --- |
| `kind:drums kick` | Drum sounds containing “kick” |
| `kind:loop bpm:117-123 key:Am` | Loops in the tempo range with an Am token in the filename |
| `location:usb pack:jazz snare` | Snare files in Jazz folders on a location containing “usb” |
| `bpm:92` | Files with a matching stock sidecar tempo or a matching number in their name |

Groups are inferred from file and folder names. A stock tempo sidecar takes precedence over filename numbers. Keys use the spelling in the filename, so “Dbm” and “C#m” are different search terms. These filters do not analyze the audio.

## EMBER16 projects

DriftOS reads the five additional MIDI effects, saved pattern mute and solo masks, XY MIDI output, Note Thru and version 1 or 2 pitch, volume, pan and send motion. When editing a package with those settings, the writer updates their existing properties and preserves the original motion version and unrecognized motion lanes. Check the migration report for unsupported data.

Note Thru is one setting per track number across scenes. If EMBER16 saved conflicting destinations, the current scene wins when it has an explicit setting. Capture destinations are saved in the native DriftOS project. Bank extensions, steps beyond 128, unsupported modulation and motion targets, and unavailable plug-ins still need attention. Keep an original copy when exchanging projects.
