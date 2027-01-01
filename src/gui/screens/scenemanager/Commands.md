# SCENE MANAGER: commands

Scenes, patterns and tracks are 0-based. `at` = scene × 16 + pattern. `track` −1 = all tracks. Each edit is one undo step. Copy updates the project clipboard and its visible source marker.

On the PATTERN tab, PASTE asks before replacing a non-default scene or pattern, including hidden steps and
automation. CANCEL is selected first. A different copy or a change to the selected scene invalidates the question.
An empty destination accepts the paste immediately. SHIFT + PASTE swaps the two slots.

- `scene.queue` a = scene, b = pattern: switch to it — queued to the switch boundary while playing, at once when stopped (SCN-021: the current one again cancels)
- `scene.ask` a = scene, b = pattern: the step keys' form of the question SCENE BPM = ASK puts (`scene.queue` asks by itself): true = the question is open and its answer makes the switch, false = nothing to ask, switch as usual.
- `scene.copy` a = scene: copy the scene to the clipboard
- `scene.paste` a = scene: paste the clipboard's scene onto it
- `scene.swap` a, b = scenes: exchange two scenes (SHIFT + PASTE)
- `scene.delete` a = scene: reset the scene and its patterns to defaults
- `pattern.copy` a = scene, b = pattern: copy the pattern
- `pattern.paste` a = scene, b = pattern: paste the clipboard's pattern onto it
- `pattern.swap` a = source `at`, b = destination `at`: exchange two patterns (SHIFT + PASTE)
- `pattern.delete` a = scene, b = pattern: reset the pattern
- `steps.copy` a = `at`, b = track, c = first step << 8 | step count: copy a step range (SEQ. tab)
- `steps.paste` a = `at`, b = track, c = first step: paste the copied range there (wraps at the pattern length if the range fits, otherwise in the edit grid)
- `steps.delete` a = `at`, b = track, c = first step << 8 | step count: clear a step range
- `track.copy` a = scene, b = track, c = 1 with its sequence: copy one or all tracks (TRACK tab)
- `track.paste` a = scene, b = track, c = 1 with its sequence: paste the copied track selection onto a destination of the same size
- `track.delete` a = scene, b = track, c = 1 with its sequence: reset one or all tracks to defaults
- `follow.set` a = `at`, b = the rule (−2 the scene's, −1 the pattern's, 0–15 a track's in the pattern), c = field << 8 | value: set one field of a FOLLOW ACTION (ported from tristantinus's SP-16 APP). Fields: 0 FOLLOW (0 OFF, 1 NEXT, 2 PREV, 3 FIRST, 4 LAST, 5 RANDOM, 6 OTHER, 7 GOTO, 8 STOP; a track has no STOP), 1 COUNT 1–64, 2 CHANCE 1–100 %, 3 GOTO 0–15, 4 COUNT IN (the scene's only: 0 PLAYS, 1 BARS). Turns of one field coalesce into one undo step; values are clamped

The view carries each scene's, pattern's and track's rule (`SceneSlot::follow`, `ScenePattern::follow` /
`trackFollow`, as `FollowRuleView`). The screen sends `follow.set` from two strips: SHIFT held on the PATTERN tab shows
`FOLLOW` (knobs 3–6 FOLLOW, COUNT, CHANCE, GOTO of the focused scene, or of the focused pattern once you push into the
patterns; the scene's COUNT runs 1–64 PLAYS, then on to 1–64 BARS, sending field 4 when it crosses), and the TRACK tab's
knobs 3–6 edit the chosen track's rule in the focused scene's pattern of the playing pattern's number ("--" until a track
is chosen).

Not a command: SCENE NAME is text, so the `"sceneManager"` view carries `setName(scene, name)`. Scene colour and scene
BPM are the scene.colour / scene.bpm parameters (scope = the scene's bits).
