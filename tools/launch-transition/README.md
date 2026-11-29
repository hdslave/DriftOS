# VHS launch transition

A renderer for launchers that start hdslaveOS-SP16, and the handoff that tells them when to lift it. The app itself does not
use the renderer; `tests/unit/app/test_launch_transition.cpp` checks it.

A compatible launcher captures its selected menu at 800 × 480. While the sampler starts, a rolling tracking band bends
the menu lettering, drags lines out of place and sheds white dropout streaks. After the first live frame and at least
0.90 seconds of tracking, the picture breaks into full static over 0.30 seconds. The static holds for 0.10 seconds and
fades over the live interface in 0.54 seconds.

## Using the renderer

Compile `vhs.c` with the C math library. Allocate one `Tape` on the heap and call `tape_record` with the captured RGBA8
pixels, bottom row first. Set `Tape.start` to the selection's monotonic start time. Each display refresh, call
`tape_frame_with_ready` with elapsed seconds, the latched ready time (or -1 while waiting) and an RGB565 destination,
top row first. The age-only `tape_frame` entry point uses the fast-boot sequence. Its stride is measured in pixels. The
functions do no file or display I/O.

## The first-frame handoff

A launcher can discover first-frame support from the app-info ELF note (`tools/gen/gen_app_info.py`). In a version 1
descriptor with a header of at least 132 bytes, the four bytes at offset 128 are `FRM1`. Use the descriptor's header
length to find the icon pixels: a launcher that reads only the first 128 bytes still finds the icon.

For each launch, pass a fresh absolute receipt path in `BOOTMENU_FRAME_READY`. Its parent directory must already exist
and be writable by the sampler. The sampler creates the file once, right after its UI loop has presented its first
frame (`src/app/FirstFrameReceipt.h`); nothing before that frame creates it. An unset, empty or relative path means
no receipt is wanted.

Keep the transition on an independent foreground surface while the app starts underneath. Pass `-1` as the ready time
to `tape_opacity` until the receipt appears. Latch its appearance time in seconds since selection, then use the returned
0–255 value as foreground opacity on each refresh. At zero, release the surface. Cancel the transition if the app exits
or its launch is interrupted.
