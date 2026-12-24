# Chord Mode

On a plug-in, MIDI or External Synth track, open **TRACK MENU → NOTE → CHORD MODE**. On a pitched sample, open **PLAYBACK → SET SCALE → CHORDS** with TIME STRETCH set to OFF. The MIDI scale screen has the same shortcut. The six usual NOTE controls still work outside the editor.

## Play while editing the instrument

On **TRACK MENU**, turn the selector to **NOTE** or tap the card once. The six knobs control **Chord Lock**, **Chord Set**, **Transpose**, **Invert**, **Voices** and **Strum**. Turn knob 2 to change sets or tap its readout to search. Turn knob 1 right or tap **Chord Lock** to switch it on. Move to **PLUGIN** to edit the instrument while playing its chord pads. The lock starts off and applies to this track in this scene for the current session.

For single notes, turn **Chord Lock** off and use **SCALE** pad mode. **TRACK MENU → SET SCALE** sets the pad range. Lower **ROOT NOTE** by 12 for an octave down, or turn **AREA** to shift the pad window by four scale degrees at a time. To lower a chord set by an octave, use **Transpose** at −12 on the NOTE strip.

## Write a chord

1. Select an empty step. Choose **ONE NOTE**, use **OCT −** if the keyboard starts at C5, and tap A4. The selected instrument previews MIDI note 57. DriftOS calls note 60 C5.
2. Choose **BUILD CHORD**, then tap C5 and E5. Tap a selected key to take it out. **OCT −** and **OCT +** move the keyboard window. The played notes stay in place.
3. Turn **Extend** to 9th. Tap **Played** to hear Am and **Result** to hear Am9. The marks below the keys show the output. The two pitch lists include notes outside the keyboard window.
4. Tap **Write**. The cursor advances one step. Turn **Transpose** to +2 for Bm9, then **Invert** to +1 for Bm9/D. Reset returns to the played pitches.
5. Tap a step, press its step key or turn the selector to choose a target. An empty step keeps the draft. A filled step loads its sounding notes and resets the pitch controls. The current page stays open. Tap **BUILD CHORD** to edit the selected notes. For automatic switching, turn on **MORE → AUTO BUILD**. This starts off each session and applies across tracks. **Replace** commits that edit. **Undo** reverses the last chord edit while it is still at the top of the project history.

The step sequencer keeps the pitches, velocity, length and strum together. They stay out of **AUTOMATION** and survive **CLEAR ALL MOTION**. **Write** and **Replace** give every note of the chord the same velocity and length. To set them note by note, use the [piano roll](quest/README.md#edit-notes-in-the-piano-roll).

The bar arrows select the edit page. **PLAY** uses the project transport. Under **MORE**, change the strike, length and advance. Choose +4 to write steps 1, 5, 9 and 13. **Copy notes** and **Paste notes** transfer a voicing and strum between tracks. **Set track default** sets what triggers without their own notes play. Its lowest note can be at most B9 (119). An explicit step carries every note slot including the empty ones, so a later default cannot add extra notes.

Follow the [Am9 walkthrough in Quest](quest/README.md#chord-mode) or [hear both strum directions in the web manual](quest/index.html#strum-demo).

## Six knobs on Build Chord and Chord Pads

| Control | What it does |
|---|---|
| Transpose | Moves the output together by up to 24 semitones in either direction. |
| Extend | Adds tones relative to the detected or selected root. A single note can become a fifth, major, minor or suspended chord. Set a different root under More. |
| Invert | Moves the bottom note up an octave or the top note down, up to seven times. |
| Spread | Chooses Played, Open, Drop 2 or Wide. |
| Voices | Auto keeps the source. Choose 2–8 to retain the outside voices when thinning or add octave doubles when expanding. |
| Strum | Off plays together. Positive goes low to high, negative high to low. The time from first to last attack is 5–200 ms in 5 ms increments. |

The order is extension, voice count, inversion, spread, transpose, then strum. The editor recomputes the result from the played notes on every turn. It rejects out-of-range notes and extensions that exceed eight voices.

## Chord pads and user sets

Choose **CHORD PADS**, tap the set name and search by name, category or chord. Pad 1 is bottom left. The hardware pads select the matching chord while this grid is open. **Keep** followed by a slot in the upper two rows (9–16) keeps a voicing and its strum for this session. Recalling it starts with neutral pitch controls. Tap an occupied slot again to confirm replacement. Switch between **KEPT** and **ALL 16** on a 16-pad set. **Original** clears the six adjustments. **More → Transpose on keys** moves the chosen shape to the tapped root.

On a plug-in track, hold a pad or a key on the screen to sustain the audition. A new chord replaces the previous one. Releasing the previous pad leaves the new chord playing. A quick touchscreen tap plays a timed preview. The **Length** control sets the length written to the step.

DriftOS has 12 built-in sets. The stick package adds all 272 pad sets from
[Reverie 0.4.4-sp16.29](https://github.com/hdslave/hdslave-Reverie-Synth/releases/tag/sp16-v0.4.4-sp16.29)
in three categories, **Reverie Original** (46), **Reverie Factory** (208) and **Reverie Mood** (18).
Each matches Reverie’s 16-pad layout. The two progression banks use the default Neo Soul voicing
in C at octave 0, including the lifted pads 9–16. Mood uses transpose 0.

| Set | Pad layout |
|---|---|
| First light | Eight seventh chords in C major. |
| G major, A minor, C Dorian, F# Phrygian, D Lydian, C Mixolydian, E Locrian | Triads on 1–8 and the matching seventh chords on 9–16. Each half ends on the octave. |
| Velvet, Afterglow, Suspended, Turnaround | Eight voicings each for soul, house, ambient and blues. Pads 9–16 are free for kept chords. |

To add a set, create `Chords` beside `System` in the active library. On the stick the file goes at `data/driftos/Chords/User.tsv` (`driftos-data/driftos/Chords/User.tsv` up to 0.0.7). Save it as UTF-8 with LF or CRLF line endings before launching DriftOS. The first line is `DriftOS Chords 1`. Each following line has a name, a category and exactly eight or sixteen pad fields separated by tabs. Each pad field has a symbol, root pitch class (0–11, C = 0, −1 for automatic) and 1–8 distinct MIDI pitches (0–127). Use ASCII punctuation. An empty symbol requests automatic naming.

```text
DriftOS Chords 1
Example	Studio	C|0|48,52,55	Dm|2|50,53,57	Em|4|52,55,59	F|5|53,57,60	G|7|55,59,62	Am|9|57,60,64	Bdim|11|59,62,65	C|0|60,64,67
```

Turn the selector or drag the list or scrollbar to scroll through the sets. Hold **SHIFT** and turn the selector to jump between categories. Search by set name, category or chord. The bundled Reverie bank is `apps/driftos/Chords/MIDI.tsv`, uses the same format and is replaced by every update. A `MIDI.tsv` of your own beside `User.tsv` takes its place. Each file accepts up to 512 sets and 1 MiB. Malformed rows are skipped. Identical rows in both files are shown once. The project stores the resulting pitches and timing. It can play the steps without the bank. A stock project has four note fields a step, so the SP-16's own software plays the first four notes. SAVE AS PACKAGE keeps the other notes, STRUM and SAMPLE CHORD inside the `.tpkg`, and DriftOS restores them from there.

## Instrument limits

- Plug-ins decide their own polyphony. Velocity sensitivity continues to control the instrument's strike. MIDI and external instruments use the track's existing channel, port and profile.
- The AS-1 profile has **Root**, **Bass** and **Arp** under More. Arp gives each note a separate gate and uses a 120 ms sweep when no strum has been chosen. Copy before changing tracks to keep the full chord.
- Pitched samples use the existing sample region, amp envelope and effects. Notes are relative to C5 and the track tune, within ±24 semitones. All voices share the track envelope and retrigger together. A written sample chord holds its envelope through the selected strum and step length. Releasing an audition cancels unplayed voices. A short sample or envelope can still end early.
- Incoming MIDI keys retain independent note-on and note-off behavior. Live recording on note tracks can capture up to eight pitches per step. THRU and frozen tracks cannot receive chord edits.
