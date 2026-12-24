# The launcher

`autoexec.bin` at the top of a stick: it finds the programs on the stick, shows a menu when there is more than one,
draws the start animation that the program chose, starts the program and puts the unit back when it ends. It starts
DriftOS, EMBER16, other programs for the TORAIZ SP-16 and the unit's own software.

It is EMBER16's boot launcher ([spember16/ember16](https://github.com/spember16/ember16), `boot/`) with the parts of
DriftOS's former menu, a patched [freesp16 boot menu](https://github.com/freesp16/bootmenu), that EMBER16's lacks: icons,
programs that are a single file, a loading screen that waits for the first picture, and a power-off that unmounts the
stick first. [Credits and licenses](#credits-and-licenses) are below.

## The stick

```text
autoexec.bin          this launcher
apps/                 every program, one folder each
├── driftos/          DriftOS
└── sp16app/          EMBER16
data/                 the programs' settings, one folder each. No update touches them
kernel/               kept free for EMBER16's shared Linux 6.12
Plugins/              plug-ins, for every program
updates/              put new files here
PIONEER DJ SAMPLER/   the user's projects, samples, scenes, renders and MIDI files. The launcher only adds sample packs
```

The rules for all of it are in sp16plugins' [STICK.md](https://github.com/hdslave/sp16plugins/blob/main/STICK.md).

The launcher's own files are in `data/bootmenu/`: `log.txt` with what happened, `replaced/` with what the last update
replaced (at the path it had: `replaced/apps/driftos/`), `plugins.txt` with the plug-ins that programs brought, and `update/`
while it installs something.

## Updates

Before the menu, the launcher installs what is in `updates/` ([`src/install/`](src/install)):

| In `updates/` | |
| --- | --- |
| A ZIP with a `package.txt`, or the folder that Safari made of it | Programs go to `apps/<id>/`, their plug-ins to `Plugins/`, Linux 6.12 to `kernel/`. [The release ZIP](../docs/release-zip.md) says what such a ZIP is and what is checked |
| An older ZIP without the list | Programs in `apps/<id>/`, like EMBER16's stick ZIP, plug-ins, or `kernel/`. Manuals are left out |
| A folder or ZIP of sounds | Goes to `PIONEER DJ SAMPLER/Samples/<name>/` after a yes on the screen. A name that is taken gets a number |

What is installed leaves `updates/`. What cannot be installed stays there, and the menu says why. A `package.txt` at the
top of the stick is a release that somebody unpacked there to set up a new stick, and is put away in the same way.

Everything is checked and unpacked first. Then a plan with every step is written to `data/bootmenu/update/plan.txt`, and
only then do names change. The plan has a mark for each step that is done. If the stick is pulled, the next start finishes
the plan from there, or begins again if nothing was done yet. A second copy, `data/bootmenu/plan.bak`, is there in case the
cut damages the first. FAT32 can be left with one file under two names in between.
[`twins.c`](src/install/twins.c) says how that is put right. [The tests](tests/test_updates.py) cut an install before every
single change, and on a real FAT32 stick a second time while the next start repairs it.

A stick that a program made read-only, as EMBER16's USB STOP does, is only opened for writing when there is something to
install.

DriftOS's settings from before `data/` (`driftos-data/`) move there once. EMBER16's stay in `sp16app-data/` where a
stick has that folder, because EMBER16's own launcher looks for them there. Manuals that DriftOS releases up to 0.0.7 put
on the stick are deleted by their content ([`manuals.h`](src/install/manuals.h)). Any other document stays.

A name in a ZIP that is not UTF-8 may not be possible on the unit's FAT32 driver. The ZIP is then refused as a whole.

## What starts

One program on the stick starts at once. Hold **MODE** for the menu. With more programs the menu opens at the one that ran
last and starts it after 8 seconds unless something is touched. After a program ends, the menu waits.
`bootmenu.conf` at the top of the stick can change that: `default=<id>`, `timeout=<seconds>` (0: no countdown) and
`show_official=0`.

A program that ends within 10 seconds with an error leaves a line in the menu. After three in a row the launcher starts
the unit's own software. What happened is in `data/bootmenu/log.txt`.

## A program for this launcher

A folder in `apps/` with the program and an optional `app.ini`. Without `app.ini` the program is the one 32-bit ARM
executable in the folder, and its name, version and icon come from its app-info note
([`tools/gen/gen_app_info.py`](../tools/gen/gen_app_info.py)). `key=value` lines, `#` for a comment:

| Key | |
| --- | --- |
| `name`, `description` | shown in the menu |
| `exe` | the program's file in this folder. `official`: the unit's own software |
| `args`, `env` | arguments, and `VARIABLE=value`, one a line. `${STICK}` and `${APP_DIR}` are filled in |
| `data` | the folder of the stick that becomes `/root/data`. Without it: `data/<id>`, or `<id>-data` where a stick has that. `none`: no folder |
| `conf`, `prefix` | a file at the top of the stick whose `key=value` lines become variables with this prefix |
| `run_from` | `ram` (the default: the stick can go while it runs) or `stick` |
| `preload` | a library in this folder for `LD_PRELOAD` |
| `icon` | a square PNG in this folder. Without it: `icon.png`, else the icon of the app-info note, else the first letter |
| `animation` | `vhs`: DriftOS's start animation. See below |
| `hidden` | `1`: not in the menu |
| `kernel` | anything but `stock`: the program needs a Linux of its own. The menu lists it, but this launcher cannot start it yet |

EMBER16's `app.ini`, as its `tools/make_stick.sh` writes it, works as it is.

### The start animation

The launcher shows a program's icon and name with a loading bar while it starts. The bar shows real progress: how much of
the program has been copied from the stick to RAM. Then it is full and says "Starting", because no program tells how far
its own start is.

For an animation of your own, put a file named `animation.gif` in the program's folder. That is all.

- At most 800 x 480 pixels and 4 MB. It is shown in the middle of a dark screen, `#101010`, and starts again at its end.
- The loading bar is drawn over it at the lower edge, from line 424. Keep that part quiet.
- 10 to 15 frames a second are enough. If the stick is too slow for more, the animation gets slower, not jumpy.
- To make one from a film of 800 x 480:

  ```sh
  ffmpeg -i film.mp4 -vf "fps=12,scale=800:480,split[a][b];[a]palettegen=max_colors=64[p];[b][p]paletteuse=dither=none" animation.gif
  ```

- To see it, open the file in a browser. The SP-16 plays the same frames at the same speed.

If the GIF is missing, damaged or too large, the icon and the bar are shown, and the log says why. A start never fails
because of it.

DriftOS has `animation=vhs` in its `app.ini`: the menu torn by a worn tape's tracking, then static. An animation in the
launcher itself is one file in [`src/animation`](src/animation) with four functions. `animation.h` describes them.

### The first picture

A program that says when its first picture is up keeps the animation on the screen until then. It sets the four bytes
at offset 128 of its app-info note, `FRM1`, in a version 1 descriptor with a header of at least 132 bytes. Then it
gets a path in `BOOTMENU_FRAME_READY` and creates that file once, after its first complete frame
([`FirstFrameReceipt.h`](../src/app/FirstFrameReceipt.h)). Without the flag the animation ends when the program starts.
The animation is drawn on the overlay `/dev/fb1`, above a program that draws on `/dev/fb0`.

### What a program gets

`BOOTMENU_STICK` (the top of the stick), `BOOTMENU_APP_DIR` (its folder), `BOOTMENU_APP_ID`, `BOOTMENU_UNIT=sp16`, `HOME`
and `/root/data` (its data folder), `BOOTMENU_FRAME_READY`, `BOOTMENU_STANDBY_READY` and
`BOOTMENU_STANDBY_KEEP_TIMER=2`. `/tmp/bootmenu/runner.caps` holds `release-log`: a program that unmounts the stick
itself creates `/tmp/bootmenu/release_log` and waits for `log_moved`, as EMBER16 does.

### Power-off

A program does not cut the power itself while the stick is mounted. It saves, checks what it wrote, writes a line to the
file that `BOOTMENU_STANDBY_READY` names and exits with status 76. The launcher then releases `/root/data`, writes the
last log lines, syncs, unmounts the stick, checks that no mount of it is left, and only then asks the panel for standby.

| Line in the file | |
| --- | --- |
| `panel-power` | the POWER switch was held. The program leaves its last panel frame of 128 bytes in `<file>.panel`. The launcher reads the switch again and does nothing if it was let go |
| `panel-software` | the program asked, with the same frame. The switch is not read |
| `keep-timer` | an earlier form, without a frame |
| empty | the oldest form |

If the stick cannot be unmounted, or the frame or the reading of the switch is not valid, the unit stays on. If the switch was let go
after the unmount, the launcher mounts the same stick again and starts the program.
[`StandbyHandoff.h`](../src/app/StandbyHandoff.h) is DriftOS's side.

## Test it on a PC

```sh
boot/tests/run.sh
```

That builds the launcher for this computer, with pictures in place of the display, and runs every test. The whole sessions
need Linux and root. To look at a screen: `BOOTMENU_FRAMES=<folder>` gets each picture as a file.

## Build autoexec.bin

The SP-16 only takes an image that is encrypted with its own key. This repository does not have the key, so that step is
done by hand, once for each change of the launcher:

1. Get `launcher.iso`. Each run of the CI's "unit build + stick package" job has it as an artifact. To make it here:

   ```sh
   docker run --rm -v "$PWD":/w -w /w sp16-toolchain:v2-gcc13 sh boot/build.sh unit build/launcher/bootmenu
   sh toolchain/check-glibc.sh build/launcher/bootmenu
   boot/build.sh iso build/launcher/launcher.iso build/launcher/bootmenu
   ```

2. Encrypt it. Only Python 3 is needed. The first line of the key file is the key:

   ```sh
   python3 boot/encrypt.py launcher.iso KEYFILE
   ```

3. Commit `boot/autoexec.bin` and `boot/autoexec.txt`. Never commit the key.

When the launcher changes, raise `LAUNCHER_VERSION` in `src/boot.h`: a launcher only lets itself be replaced by one with
the same number or a higher one.

`autoexec.txt` says which state of `boot/` the image was made from. `tools/stick-package.py` refuses to make a stick ZIP
with a missing or older one, so a release always has the launcher whose source is beside it.

To try an image: keep the stick's old `autoexec.bin` under another name on the computer, copy the new one to the top of the
stick, and copy the old one back to return.

## Credits and licenses

- **EMBER16's launcher**: `autoexec.sh`, `runner.sh`, `ctl.sh`, and in `src/` the search for programs and `app.ini`, the
  order of a start, the stop of the unit's software and the PNG reader. Copyright (C) 2026 the EMBER16 authors, AGPL-3.0.
- **The freesp16 boot menu** v1.3.0: the panel driver, the standby handoff and the app-info note. GPL-3.0-or-later
  ([license](../licenses/BOOTMENU-LICENSE.txt)).
- **DriftOS**: the display, the loading screen and its animations, the updates, the look, the tests and the changes to
  the above. AGPL-3.0-only ([license](../LICENSE)).
- **Letters**: drawn from Inter, SIL OFL 1.1 ([license](../resources/fonts/INTER-LICENSE.txt)).
- **zlib**: `third_party/zlib`, zlib license.

Each file names what it comes from. The launcher as a whole is under AGPL-3.0.
