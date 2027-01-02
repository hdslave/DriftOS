# MIDI effects

On an external MIDI or plug-in track, open a MIDI FX slot and choose **SELECT FX**. Swipe to scroll. Tap a row to focus it, then tap the focused row to assign the effect. You can also turn the selector and push to confirm. The three slots run in order. Hold **SHIFT** for controls beyond the first six. **PATTERN OFF** plays the pattern dry. Recording a live key keeps the original key. On an external MIDI track, **FREEZE TO PATTERN** writes the result to steps.

The first eight IDs from tristantinus’s EMBER16 still select Gate, Velocity, Shift, Note Echo, Arp, Ratchet, Swing and Pitch. IDs 9–13 follow [EMBER16](https://github.com/spember16/ember16/tree/fb681824c1734f67bf81f6d23022cd9b2b51fe81).

| Effect | What to try |
| --- | --- |
| Harmonizer | Add up to three voices, set their level and keep or remove the original note. SCALE uses the project's master key. Without a key, intervals are semitones. |
| Quantizer | Snap pitch to a scale. Select a root and choose nearest, up or down. SCALE set to KEY follows the project and passes notes through if the project has no key. |
| Strum | Set the spacing in milliseconds. Pick up, down, alternating or random order and a velocity ramp. For predictable sorting, send the chord together. |
| Humanize | Vary attack time, velocity and length. Timing adds up to the selected number of milliseconds. |
| Chance | Combine a probability with EVERY to let the first note and every Nth note after it take a probability roll. |

The following controls are based on the [Yamaha RM1x Owner's Manual, pages 56–63](https://data.yamaha.com/files/download/other_assets/2/319182/RM1xE1.pdf#page=56). They use DriftOS's sequencer and note queues. They do not load Yamaha sequence files.

| Effect | What to try |
| --- | --- |
| Grid Groove | Choose STEP 1–16 and set pitch, clock, gate and velocity offsets. Select another step to edit it. The groove repeats each bar. |
| Unison | Set one to eight voices at the same pitch. Add an octave line and two semitone intervals. Some receivers combine repeated notes of the same pitch. |
| Play FX | Stretch the track's step spacing from 25% to 400%. The first enabled Play FX slot stretches the grid and note lengths. Later slots still apply their other controls. CLOCK moves the track by up to 480 clocks either way. GATE scales note duration and VEL OFFSET changes velocity. |
| MIDI Delay | Set clock spacing, first repeat level and repeat count. Feedback can vary velocity, pitch, gate and spacing. Turn FB NOTE past +24 to select random pitch. SHIFT shows FB CLOCK. |
| Arp | ALT 2 repeats the top and bottom notes. ORDER selects pitch sorting or the order in which keys were pressed. LATCH holds the chord. |

A quarter note lasts 480 clocks. Negative shifts need sequence data. Live input cannot play before a key is pressed. A step moved before the start of PLAY first sounds on the next pass. The combined advance across slots is capped at one quarter note. Dense stacks can exhaust the fixed queues, especially when the output of a harmonizer also feeds a long delay.

## MIDI XY

To control a synth, enable **NOTE/CC** under **UTILITY › MIDI › PROJECT SETTING (MIDI OUT)**. Check the output ports and the synth's receive channel. Then choose the pad you want to play.

| Pad | Setup | What changes |
|---|---|---|
| **EXTERNAL MIDI › TRACK MENU › MIDI XY** | Open the tile below the mixer. **SEND CH** is the same channel as **SELECT CH** on the track. | Controls the instrument directly. The assignments follow the track number across scenes. |
| **HOME › XY FX** | In MIDI OUT, set **XY MIDI CHANNEL** to 1–16. OFF is the default. Choose the XY controllers there. | Sends the shared effect's movement, including the strip in XY mode. A held effect can keep the touch switch on after you lift. |

Move right to increase X and up to increase Y. **REVERSE** flips X, Y or both. X and Y start at CC 85 and 86. For example, try CC 74 and 71 if your synth uses those numbers for cutoff and resonance. Choose OFF below CC 0 to disable either axis. The optional **TOUCH CC** sends 127 on touch and 0 on release. Give each control its own number. If two controls share a number, the touch switch takes priority, followed by X and then Y.

The pads send values from 0 to 127 to enabled MIDI outputs. While dragging, each axis sends at most about 100 updates per second, skipping repeats. A quick lift sends the last pending movement before the release. The project saves the mappings. Playing the pad does not write steps or automation.

### Choosing controllers

Tap a controller row on MIDI XY, or choose **CC NUMBER** on a numbered CC1 or CC2 card. Drag to scroll, or hold **SHIFT** and turn the selector to move ten entries at a time. Push to confirm. Touching a row focuses it and tapping the focused row confirms. Use the instrument guide for device-specific assignments.

MIDI XY offers OFF and CC 0–119. CC1 and CC2 retain the full 0–127 range, including channel mode messages. Check the receiver's guide before choosing bank select, data entry, RPN, NRPN or channel mode controls. CC3 and CC4 keep their extended controller settings.
