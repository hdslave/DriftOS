# VHS launch transition

A renderer for launchers that start DriftOS, and the handoff that tells them when to lift it.
`tests/unit/app/test_launch_transition.cpp` checks the renderer.

A compatible launcher captures its selected menu at 800 × 480. While the sampler starts, a rolling tracking band bends
the menu lettering, drags lines out of place and sheds white dropout streaks. After the first live frame and at least
0.90 seconds of tracking, the picture breaks into full static over 0.30 seconds. The static holds for 0.10 seconds and
fades over the live interface in 0.54 seconds.

## Install the prebuilt boot menu

The stick package installs it: `scripts/stick-package.sh` puts the prebuilt menu's `autoexec.bin` at the root of
the stick ZIP, so unzipping that ZIP on a FAT32 stick is the whole installation. The transition needs no setting. The
menu checks for the first-frame flag and the DriftOS name and ID (`io.github.hdslave.driftos`) in the app-info note.
It also plays the transition for the supported hdslaveOS-SP16 and hdslaveOS-16 builds. The stick packager checks
that the DriftOS build and the menu match.

To change only the boot menu on an existing stick, download `driftos-vhs-bootmenu.zip`, back up the stick's existing
`autoexec.bin`, then copy the ZIP's `autoexec.bin` to the root of the stick. The release also carries the
corresponding `driftos-vhs-bootmenu-source.tar.gz`.
[DriftOS VHS boot menu release](https://github.com/hdslave/DriftOS/releases/tag/bootmenu-v1.3.0-driftos-vhs-panel-v2)

[The pin](../bundled-bootmenu.tsv) names the published release that holds both files, their SHA-256 digests, the
digest of `autoexec.bin` and the app the menu was built for. The packager downloads the two files, checks all three
digests, writes `BOOTMENU.txt` with the source link into the stick ZIP's documentation, and copies both files beside
the stick ZIP in the build's package folder. Sampler releases leave them out and link to the boot menu's release. To update the menu, publish the new ZIP and its source archive in a
release of this repository, then change every field of the pin together.

## Build the VHS boot menu

From the root of a DriftOS checkout, apply the [VHS patch](bootmenu-v1.3.0.patch) to a fresh checkout of
boot menu v1.3.0 (`6c3b07151277bc3523e49edaa56e7eab9c28fe69`). The launcher checks for any remaining mounts of the
boot filesystem by device number before and after unmount. It also recognizes older hdslaveOS-SP16 USB data and
settings when launching DriftOS. See the [USB upgrade instructions](../../README.md#upgrade-an-hdslaveos-sp16-stick).

```sh
git clone --depth 1 --branch v1.3.0 https://github.com/freesp16/bootmenu.git ../bootmenu-vhs
git -C ../bootmenu-vhs apply "$PWD/tools/launch-transition/bootmenu-v1.3.0.patch"
cp tools/launch-transition/vhs.c tools/launch-transition/vhs.h ../bootmenu-vhs/src/
(cd ../bootmenu-vhs && BM_VERSION=1.3.0-driftos-vhs-panel-v2 tools/build.sh)
```

Follow the [boot-menu build instructions](https://github.com/freesp16/bootmenu/tree/v1.3.0#building) to create
`out/autoexec.bin` from the compiled menu. Back up the stick's existing `autoexec.bin` before replacing it.

## The SP-16 standby handoff

The stick package pairs DriftOS with VHS boot menu `1.3.0-driftos-vhs-panel-v2`. Update both `driftos` and
`autoexec.bin` together for the panel handoff below. Older launchers use their original muted shutdown path.
To check the installed menu version, look for `start v1.3.0-driftos-vhs-panel-v2` in `bootmenu.log`.

With app data on the stick, the patched SP-16 launcher sets `BOOTMENU_STANDBY_KEEP_TIMER=2` and supplies a fresh
receipt path in RAM. During manual shutdown DriftOS checks the project, plug-in and preference writes and checks
POWER again before quitting. It writes `panel-power` to the receipt and saves the last panel frame beside it as
`ready.panel`. Software requests use `panel-software`. The panel driver keeps repeating the frame while the sampler
closes its devices. A failed panel handoff prevents exit status 76.

The launcher requires the receipt and status 76. It releases the storage binds, joins the log writer, copies the
last log lines, syncs and checks the mount again. It unmounts the stick normally, waits for a final sync and checks
that no mount of the same device remains. A busy bind stays on the cleanup list and blocks another app from
starting over it. Only stick removal permits lazy cleanup. When apps use private mount namespaces, the launcher
also checks for a surviving helper with its own mount of the stick.

The menu verifies the running timer, word size, byte order, frame length, interval and saved frame.
For POWER it discards the first reply, then requires a new, valid reply with the input still low. It preserves the
lamp and HardMute state, sets standby and updates the CRC. An invalid or missing reading never authorizes standby.

A release during save keeps DriftOS open. A release after unmount sends no standby frame. The launcher attempts
to remount the same FAT32 device with its previous options and restart the app from its saved session. If identity
or mount checks fail it leaves the unit powered on. Software requests skip only the key check. An empty receipt
retains compatibility with older apps. A `keep-timer` receipt uses the earlier muted timer handoff. DriftOS
refuses unknown protocol versions. Each nonempty marker must be exactly one newline-terminated line.

To test the menu with generated packets on a Linux host after applying the patch, run

```sh
cc -std=gnu99 -Wall -Wextra -Werror -I../bootmenu-vhs/src tools/launch-transition/test-standby.c -o build/test-standby
build/test-standby
sh tools/launch-transition/test-standby-launcher.sh ../bootmenu-vhs/image/launcher.sh
```

To exercise the sampler side with Deck and a simulated SP-16, build the unit executable, then run
`EMU_STANDBY=panel EMU_DISPLAY=fb scripts/emu-smoke.sh /path/to/djs1000-emulator`. The probe holds POWER
through the save and checks the receipt, lamps and flags before the launcher takes over. The default smoke
test covers the older launcher.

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
