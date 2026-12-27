# Archived boot film

`driftos-boot.film` holds the silent car sequence from VHS static to the user's own HOME. Artwork by hdslave, under
the project's licence. The SP-16 skips the film even if an earlier installation left the file and BOOT FILM enabled.
The stick ZIP and Linux AppDir omit the film. The launcher's VHS transition is separate.

## Preview and restore

- On a desktop, run a build in an 800 × 480 window with `resources=/path/to/DriftOS/resources boot_film=1`.
  If a previous preference disabled playback, switch **UTILITY › DISPLAY › BOOT FILM** on and restart the preview.
- The player, decoder, mixer and encoder remain in `src/gui/film/` and `tools/gen/gen_film.py`. The
  `[film]` and `[boot-film]` tests exercise playback using the source resources.
- To revisit SP-16 playback, see the integration at `4778e8461`. Restore the unit setting in `src/app/Settings.cpp`, the
  boot stick lookup in `src/app/Bootstrap.cpp` and `app/film/driftos-boot.film` in `tools/stick-package.py` together.
  Check the handoff from the launcher, the first control input and playback during project loading on the unit.

| Pictures | Rate | Size | Encoding |
| --- | --- | --- | --- |
| 199, HOME showing from picture 154 | 30 a second | 800 × 480 | `--still 5 --quality 14:12,7:46,5:110,2 --view-quality 2.5` |
