# Boot film preview

`driftos-boot.film` holds the silent car sequence from VHS static to the user's own HOME. Artwork by hdslave, under
the project's licence. The SP-16 skips it by default, including with an old `boot_film=1` and BOOT FILM enabled.
The stick ZIP and Linux AppDir omit the film. The launcher's VHS transition is separate.

## Preview

- On a desktop, run a build in an 800 × 480 window with `resources=/path/to/DriftOS/resources boot_film=1`.
  If a previous preference disabled playback, switch **UTILITY › DISPLAY › BOOT FILM** on and restart the preview.
- The player, decoder, mixer and encoder remain in `src/gui/film/` and `tools/gen/gen_film.py`. The
  `[film]` and `[boot-film]` tests exercise playback using the source resources.
- An SP-16 test build accepts `boot_film=preview` with the file supplied separately as
  `apps/driftos/film/driftos-boot.film`. Leave `animation=vhs` in the launcher entry. The first presented picture
  starts the handoff. The player adds 20 pictures of static when the launcher requests a first-frame receipt.
- A worker buffers the compressed streams together (12 MiB limit) before the first picture. If the file is missing
  or the player misses its startup deadline, the sampler goes to HOME. The end log counts the film's own pictures
  separately from the extra static, so a slow interface scan under the launcher can be distinguished from lost motion.
  Check the fade, first control, POWER, live HOME and playback while resuming a project on the unit.
- The film's two threads have a role of their own, `film`: on the SP-16 they run ahead of the workers that load a
  project's samples at the same moment, and behind the interface. `thread_map=film:0+2@10` puts them back level with the
  workers, for a comparison without a new build.

| Pictures | Rate | Size | Encoding |
| --- | --- | --- | --- |
| 199, HOME showing from picture 154 | 30 a second | 800 × 480 | `--still 5 --quality 14:12,7:46,5:110,2 --view-quality 2.5` |
