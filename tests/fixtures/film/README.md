`small.film`: eight synthetic 64 × 48 pictures (moving texture, noise, flat black and white) and three views, packed by
`tools/gen/gen_film.py` with `--still 2 --quality 20:2,3 --view-quality 2 --group 4`. `small.yuv`: the same eleven as
`ffmpeg` decodes them, planar 4:2:0. `tests/unit/gui/test_film.cpp` compares the two decoders.
