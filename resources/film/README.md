# The boot film

`driftos-boot.film` plays when DriftOS starts on the SP-16: six and a half seconds from VHS static to HOME, silent. Artwork by
hdslave, under the project's licence. **UTILITY › DISPLAY › BOOT FILM** switches it off, and any press or touch ends it.

- The release ZIP has it as `app/film/driftos-boot.film`, so it is beside the program in `apps/driftos/`, on the stick or
  in the SP-16. DriftOS looks for it there, whichever start menu started it.
- Under DriftOS's launcher, whose own static fades over to the first picture, the film's static lasts until that is gone.
  Any other start menu goes straight to the film.
- `src/gui/film/` plays it. `Player.h` says how, `Film.h` describes the file and `Mixer.h` how the splash bends the
  user's own HOME.
- `tools/gen/gen_film.py` packs it from finished pictures with `ffmpeg`. A build only copies the file.
- On a computer, start DriftOS with `boot_film=1` in an 800 × 480 window to see it.

| Pictures | Rate | Size | Encoding |
| --- | --- | --- | --- |
| 199, HOME showing from picture 154 | 30 a second | 800 × 480 | `--still 5 --quality 14:12,7:46,5:110,2 --view-quality 2.5` |
