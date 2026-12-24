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
├── driftos/
└── sp16app/          EMBER16
Projects/  Samples/  Plugins/  Presets/        the user's files, shared by the programs
driftos-data/  sp16app-data/                   what each program saves for itself
PIONEER DJ SAMPLER/                            the unit's own software
```

The rules for all of it are in sp16plugins' [STICK.md](https://github.com/hdslave/sp16plugins/blob/main/STICK.md).

**A download never contains `apps/` or `Plugins/`.** When a folder is dragged onto a stick that has one of the same name,
Finder replaces the old folder with everything in it. So a program's ZIP brings `<id>-app/`, a plug-in's ZIP brings its
`.clap` and at most one folder, and the user drags them to the top of the stick. The launcher puts them away at the
next start, before the menu ([`src/place.c`](src/place.c)):

| At the top of the stick | Goes to | What it checks |
| --- | --- | --- |
| `<id>-app/` with a `package.txt` | `apps/<id>/` | Size and CRC-32 of every file in the list. The version before stays in use until the new one is whole. Then what its own list names is deleted, if unchanged. Files that the user added stay, in `apps/<id>-old/` |
| `<Name>.clap` and its folder with a `docs/` | `Plugins/` | That it is a whole plug-in for the SP-16. A file it replaces is kept in `Plugins/.replaced/`, one version back |

Every step is a rename. A stick that is pulled at any moment is put right by the next start, and
[a test](tests/test_place.py) pulls it before every single change.

`package.txt` has a line for each file, with tabs between: `file`, the CRC-32 as 8 hex digits, the size in bytes and the
path. The last line is `end`. `work` in place of `file` names a file that the program itself moves or changes.

## What starts

One program on the stick starts at once. Hold **MODE** for the menu. With more programs the menu opens at the one that ran
last and starts it after 8 seconds unless something is touched. After a program ends, the menu waits.
`bootmenu.conf` at the top of the stick can change that: `default=<id>`, `timeout=<seconds>` (0: no countdown) and
`show_official=0`.

A program that ends within 10 seconds with an error leaves a line in the menu. After three in a row the launcher starts
the unit's own software. What happened is in `bootmenu.log` on the stick.

## A program for this launcher

A folder in `apps/` with the program and an optional `app.ini`. Without `app.ini` the program is the one 32-bit ARM
executable in the folder, and its name, version and icon come from its app-info note
([`tools/gen/gen_app_info.py`](../tools/gen/gen_app_info.py)). `key=value` lines, `#` for a comment:

| Key | |
| --- | --- |
| `name`, `description` | shown in the menu |
| `exe` | the program's file in this folder. `official`: the unit's own software |
| `args`, `env` | arguments, and `VARIABLE=value`, one a line. `${STICK}` and `${APP_DIR}` are filled in |
| `data` | the folder at the top of the stick that becomes `/root/data`. Without it: `<id>-data`. `none`: no folder |
| `conf`, `prefix` | a file at the top of the stick whose `key=value` lines become variables with this prefix |
| `run_from` | `ram` (the default: the stick can go while it runs) or `stick` |
| `preload` | a library in this folder for `LD_PRELOAD` |
| `icon` | a square PNG in this folder. Without it: the icon of the app-info note, else the first letter |
| `animation` | what is on the screen while the program starts. See below |
| `hidden` | `1`: not in the menu |

EMBER16's `app.ini`, as its `tools/make_stick.sh` writes it, works as it is.

### The start animation

| `animation=` | |
| --- | --- |
| `icon` | the default, also for a program that says nothing: its icon and name with a loading bar |
| `vhs` | DriftOS's: the menu torn by a worn tape's tracking, then static |
| `none` | the screen stays as it is |
| `<file>.png` | a picture of the program's own, at most 800 x 480. With `animation_frames=N` the file holds N pictures of equal height below each other, shown 12 a second |

The bar shows real progress: how much of the program has been copied from the stick to RAM. Then it is full and says
"Starting", because no program tells how far its own start is.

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

`autoexec.txt` says which state of `boot/` the image was made from. `tools/stick-package.py` refuses to make a stick ZIP
with a missing or older one, so a release always has the launcher whose source is beside it.

To try an image: keep the stick's old `autoexec.bin` under another name on the computer, copy the new one to the top of the
stick, and copy the old one back to return.

## Credits and licenses

- **EMBER16's launcher**: `autoexec.sh`, `runner.sh`, `ctl.sh`, and in `src/` the search for programs and `app.ini`, the
  order of a start, the stop of the unit's software and the PNG reader. Copyright (C) 2026 the EMBER16 authors, AGPL-3.0.
- **The freesp16 boot menu** v1.3.0: the panel driver, the standby handoff and the app-info note. GPL-3.0-or-later
  ([license](../licenses/BOOTMENU-LICENSE.txt)).
- **DriftOS**: the display, the loading screen, the VHS animation, the filing of new programs and plug-ins, the look, the tests and the
  changes to the above. AGPL-3.0-only ([license](../LICENSE)).
- **Letters**: drawn from Inter, SIL OFL 1.1 ([license](../resources/fonts/INTER-LICENSE.txt)).
- **zlib**: `third_party/zlib`, zlib license.

Each file names what it comes from. The launcher as a whole is under AGPL-3.0.
