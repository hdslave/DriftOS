# The launcher

`autoexec.bin` at the top of a stick: it finds the programs on the stick, shows a menu, draws the chosen program's own
start screen, starts it, puts the unit back when it ends and switches the unit off safely. It starts DriftOS, EMBER16 (on
the unit's own Linux or on Linux 6.12), other programs for the TORAIZ SP-16 and the unit's own software.

It is EMBER16's boot launcher ([spember16/ember16](https://github.com/spember16/ember16), `boot/`) with the parts of
DriftOS's former menu, a patched [freesp16 boot menu](https://github.com/freesp16/bootmenu), that EMBER16's lacks: icons,
programs that are a single file, a loading screen that waits for the first picture, settings on the screen, and a
power-off that unmounts the stick first. It is level with EMBER16's start menu of 2026-12-24
([labestiaroot/newkernel `8a6311e64b3e`](https://github.com/labestiaroot/newkernel/tree/8a6311e64b3ebc2527f31b215a373fdbfa312afb/bootmenu),
version 0.4.2) and keeps to its boot contract, draft 0.4. [Credits and licenses](#credits-and-licenses) are below.

## The stick

```text
autoexec.bin          this launcher
apps/                 every program, one folder each
├── driftos/          DriftOS
├── sp16app/          EMBER16
└── sp16app612/       EMBER16 on Linux 6.12
data/                 the programs' settings, one folder each. No update touches them
kernel/               Linux 6.12, for every program that brings it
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
| An older ZIP without the list | Programs in `apps/<id>/`, plug-ins, or `kernel/`. The launcher skips manuals, EMBER16's license texts and optional MIDI guides, and the other menu's files |
| A folder or ZIP of sounds | Goes to `PIONEER DJ SAMPLER/Samples/<name>/` after a yes on the screen. A name that is taken gets a number |

What is installed leaves `updates/`. What cannot be installed stays there, and the menu says why. A `package.txt` at the
top of the stick is a release that somebody unpacked there to set up a new stick, and is put away in the same way.

Everything is checked and unpacked first. Then a plan with every step is written to `data/bootmenu/update/plan.txt`, and
only then do names change. The plan has a mark for each step that is done. If the stick is pulled, the next start finishes
the plan from there, or begins again if nothing was done yet. A second copy, `data/bootmenu/plan.bak`, is there in case the
cut damages the first. FAT32 can be left with one file under two names in between.
[`twins.c`](src/install/twins.c) says how that is put right. [The tests](tests/test_updates.py) cut an install before every
single change, and on a real FAT32 stick a second time while the next start repairs it.

Only the menu installs. A program that is asked for with `ctl.sh run` or `bootmenu.next` starts without that, unless an
update was cut off: then the menu comes first and finishes it.

A stick that a program made read-only, as EMBER16's USB STOP does, is only opened for writing when there is something to
install, or when the next program starts. Linux makes a stick read-only itself when it finds an error on it. Then updates stop, the stick stays read-only, and
the menu asks to repair it on a computer. Only what a cut left half done is still finished.

DriftOS's settings from before `data/` (`driftos-data/`) move there once. EMBER16's stay in `sp16app-data/` where a
stick has that folder, because EMBER16's own launcher looks for them there. Manuals that DriftOS releases up to 0.0.7 put
on the stick are deleted by their content ([`manuals.h`](src/install/manuals.h)). Any other document stays.

A name in a ZIP that is not UTF-8 may not be possible on the unit's FAT32 driver. The ZIP is then refused as a whole.

## What starts

The menu always comes first, with the stick in at power-on as well as when it is plugged in later. It opens at the program
that ran last. That one starts after 8 seconds, unless something is touched or the menu has something to say, such as an
update that could not be installed. A stick with two programs or more waits until the first choice was made. After a program
ends, the menu waits.

**Settings**, the last row, says what starts by itself (the last one used, a program, or nothing), and when: after the unit
was switched on with the stick in, and after the stick was plugged in. It also shows the free room. It writes
`bootmenu.conf` at the top of the stick, and leaves the lines and comments in it that it does not know:

| Line | |
| --- | --- |
| `default=` | `last` (as without the line), `none`, or a program's id |
| `timeout=` | seconds after the stick was plugged in. `0`: the menu waits |
| `power_on_timeout=` | the same with the stick in at power-on. Without the line: `timeout` |
| `show_official=0` | leaves the unit's own software out of the list. BACK twice still starts it |

A program can leave `bootmenu.next` at the top of the stick: one line, `menu` or a program's id, for the next start only.

A program that ends within 10 seconds with an error leaves a line in the menu. After three in a row the launcher starts
the unit's own software. What happened is in `data/bootmenu/log.txt`.

With the stick in at power-on, the unit reads it before it has started its own software. The launcher keeps its files in
`/dev/bootmenu` then, because the unit has not put its `/tmp` in place yet, and waits until that software runs, as it would
otherwise come up over the menu. When the stick is pulled, the unit's own software starts, once.

The menu is touched where the unit's own software would be: it reads the calibration that was made in the unit's own
settings, or the factory's, or takes the usual numbers when there is none or it makes no sense.

## Beside EMBER16's start menu

A stick has one start menu, the `autoexec.bin` at its top, and either one starts the programs of the other. An update that
comes in through `updates/` never replaces a start menu with one that is not this launcher.

- `bootmenu.last` is what EMBER16's menu started last. The menu opens there, once, and then goes by `data/bootmenu/last`
  again.
- `bootmenu.stay`, which that menu leaves for its next start, is deleted, and so is `bootmenu.version`, because that number
  belongs to another `autoexec.bin`.
- EMBER16's menu does not know `animation=`, so DriftOS brings a `splash.png` for it.

EMBER16's menu can also be installed inside the unit. This launcher installs nothing there and starts nothing from there. With
the stick in at power-on, the stick's menu comes up and the one inside the unit stays away: a link in `/tmp/bootmenu`, where
that one looks for a session, is there before it looks, and goes with the session. With the stick plugged in later, that menu
has the session already, and the stick is only read for its programs.

## A program for this launcher

A folder in `apps/` with the program and an optional `app.ini`. The folder's name is the program's id: up to 32 of `a` to
`z`, `0` to `9`, `_` and `-`. Without `app.ini` the program is the file with the id for a name, and its name, version and
icon come from its app-info note ([`tools/gen/gen_app_info.py`](../tools/gen/gen_app_info.py)). `app.ini` has `key=value`
lines, `#` at the start of a line for a comment, and values of up to 255 bytes. A program with a longer one is not listed:

| Key | |
| --- | --- |
| `name`, `description`, `version` | shown in the menu |
| `exe` | the program's file in this folder, or a script that ends in `.sh`. `official`: the unit's own software |
| `args`, `env` | arguments, and `VARIABLE=value`, one a line. `${STICK}` and `${APP_DIR}` are filled in |
| `data` | the folder of the stick that becomes `/root/data`. Without it: `data/<id>`. `data/<id>` and the earlier `<id>-data` count as one place: the earlier folder is used for as long as it has settings. `none`: 16 MB in RAM, and nothing in it is kept; with `exe=official` it is the unit's own |
| `conf`, `prefix` | a file at the top of the stick whose `key=value` lines become variables with this prefix |
| `run_from` | `ram` (the default: the stick can go while it runs) or `stick` |
| `preload` | a library in this folder for `LD_PRELOAD` |
| `icon` | a square PNG in this folder. Without it: `icon.png`, else the icon of the app-info note, else the first letter |
| `splash` | a picture in this folder for the start. Without it: `splash.bmp` or `splash.png`. See below |
| `animation` | `vhs`: DriftOS's start animation. See below |
| `hidden` | `1`: not in the menu. Another program can still start it by its id |
| `kernel`, `image`, `cmdline` | `kernel=6.12`: the program brings [Linux 6.12](#linux-612) |

EMBER16's `app.ini`, as its `tools/make_stick.sh` writes it, works as it is.

### Its own start screen

Every program has a start screen of its own, with a loading bar over it. The launcher takes the first of these that it finds
in the program's folder, or the program's icon and name:

1. `animation.gif`, which moves
2. the picture that `splash=` names, or `splash.bmp`, or `splash.png`: up to 800 x 480 pixels, a
   BMP with 24 or 32 bits that is not compressed, or a PNG. EMBER16's start menu only shows one of exactly 800 x 480

So two programs that are the same one, like EMBER16 on both kinds of Linux, can look different while they start. The bar
shows real progress: how much of the program has been copied from the stick to RAM. Then it is full and says "Starting",
because no program tells how far its own start is.

For an animation of your own, put a file named `animation.gif` in the program's folder. That is all.

- At most 800 x 480 pixels and 4 MB. It is shown in the middle of a dark screen, `#101010`, and starts again at its end.
- The loading bar is drawn over it at the lower edge, from line 424. Keep that part quiet.
- 10 to 15 frames a second are enough. If the stick is too slow for more, the animation gets slower, not jumpy.
- To make one from a film of 800 x 480:

  ```sh
  ffmpeg -i film.mp4 -vf "fps=12,scale=800:480,split[a][b];[a]palettegen=max_colors=64[p];[b][p]paletteuse=dither=none" animation.gif
  ```

- To see it, open the file in a browser. The SP-16 plays the same frames at the same speed.

If the GIF or the picture is damaged or too large, the next one of the list is shown, and the log says why. A start never
fails because of it.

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
and `/root/data` (its data folder), `BOOTMENU_FRAME_READY`, `BOOTMENU_STANDBY_READY`, `BOOTMENU_STANDBY_KEEP_TIMER=2`, and
`BOOTMENU_POWER_ON=1` when the POWER switch was last seen on: a program that then finds it off was switched off while it
started. It runs in a process group of its own. What is left of that when the program has ended is ended too, because
`/root/data` is the unit's own again from then on. `/tmp/bootmenu/runner.caps` holds `release-log`: a program that unmounts the stick itself creates
`/tmp/bootmenu/release_log` and waits for `log_moved`, as EMBER16 does.

### Linux 6.12

A program with `kernel=6.12` runs on a Linux of its own, which the unit's own Linux loads from the stick. Nothing in the
unit is changed: the next start has the unit's Linux again. The stick needs `kernel/zImage-sp16-dtb` and
`kernel/kexec_ram.ko`, each with its `.sha256`. A program with a `zImage-sp16-dtb` and its `.sha256` in its own folder gets
that one, and `image=` names one with another name. `cmdline=` adds words for the kernel. All of them together may have 960
characters, because the kernel cuts off what is longer.

[`src/linux.c`](src/linux.c) checks both files, copies the image to RAM, mutes the outputs, writes the log out, makes the
stick and the internal storage read-only, switches the other processor cores and the network off, and loads the kernel. If a
step fails, it takes back what it did, and the menu says why. The new Linux finds its program with `sp16_app`,
`sp16_source`, `sp16_folder` and `sp16_splash`, as in the boot contract.

A program with a picture keeps it on the screen until its Linux draws the same one, when the kernel and `kexec_ram.ko` can do
that. An older `kexec_ram.ko` is not asked to, because it would refuse to load.

EMBER16's start menu inside the unit counts each power-on as a bad one until half a minute after the unit has come up, or
about a minute and a half when it did not see that, and stays away after three. So a start of Linux 6.12 waits until that
count is back at 0, or until two and a half minutes after power-on. POWER works meanwhile. The count itself is never written.

`k612.boots` at the top of the stick counts the starts that nobody chose by hand. Linux 6.12 sets it back to 0 when it has
come up. After three in a row that did not, the menu waits, so that a kernel that hangs cannot restart the unit for ever.

### Power-off

**POWER always switches the unit off**: in the menu, during an update, while a program starts, in a program, and when a
program crashes or hangs. Nothing that goes wrong on the way keeps the unit on or puts a question on the screen. It is
written to the log. Only POWER switched back on before the power has gone keeps the unit on, and the session goes on. A stick
that is pulled while the unit switches off does not keep it on either.

While a program runs it has the panel, and only it can read the switch. So a program looks at POWER from its first moment
(`BOOTMENU_POWER_ON`) and has a time limit of its own for a hang, as DriftOS does. The launcher looks again when the program
has loaded and when it has ended.

A program does not cut the power itself while the stick is mounted. It saves, writes a line to the file that
`BOOTMENU_STANDBY_READY` names and exits with status 76. The launcher then releases `/root/data`, ends what still uses the
stick, writes the last log lines, syncs, unmounts the stick, and only then asks the panel for standby. A stick that cannot be
unmounted is written out and left, which is how the unit's own software switches off.

| Line in the file | |
| --- | --- |
| `panel-power` | POWER was switched off. The program leaves its last panel frame of 128 bytes in `<file>.panel`. The launcher reads the switch again |
| `panel-software` | the program asked, with the same frame. The switch is not read |
| `keep-timer` | an earlier form, without a frame |
| empty, with a `<file>.power` | POWER was switched off, and the program could not hand its panel link over. `<file>.power` may say why, for the log |
| empty | the oldest form |

A receipt that is not complete does not count, but the switch does: whenever a program has ended, POWER off switches the unit
off. A program that wrote its receipt and then hangs is ended after 30 seconds, or after 5 when it said why.
[`StandbyHandoff.h`](../src/app/StandbyHandoff.h) is DriftOS's side.

## Test it on a PC

```sh
boot/tests/run.sh
```

That builds the launcher for this computer, with pictures in place of the display, and runs every test. The whole sessions
need Linux, root, busybox and mkfs.vfat. Each has a FAT32 stick of its own, and they run side by side. To look at a screen:
`BOOTMENU_FRAMES=<folder>` gets each picture as a file, and `BOOTMENU_KEYS` presses the keys (`src/main.c`).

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
  order of a start, the stop of the unit's software, the touch calibration, the start of Linux 6.12 and the PNG reader.
  Copyright (C) 2026 the EMBER16 authors, AGPL-3.0.
- **The freesp16 boot menu** v1.3.0: the panel driver, POWER, the standby handoff, the settings, the start with the stick in
  at power-on and the app-info note. GPL-3.0-or-later
  ([license](../licenses/BOOTMENU-LICENSE.txt)).
- **DriftOS**: the display, the loading screen and its animations, the updates, the look, the tests and the changes to
  the above. AGPL-3.0-only ([license](../LICENSE)).
- **Letters**: drawn from Inter, SIL OFL 1.1 ([license](../resources/fonts/INTER-LICENSE.txt)).
- **zlib**: `third_party/zlib`, zlib license.

Each file names what it comes from. The launcher as a whole is under AGPL-3.0.
