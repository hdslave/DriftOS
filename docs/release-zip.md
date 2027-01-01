# The release ZIP

One ZIP sets up a new stick and updates one in use. This page is for whoever makes a program, a plug-in or a sample pack
for the SP-16, and for whoever writes a start menu that installs them.

- **New stick:** the user unpacks the ZIP on a computer and drags everything in it onto an empty FAT32 stick. The ZIP
  needs an `autoexec.bin` for this. Without one it only updates a stick that has a start menu.
- **Stick in use:** the user puts the ZIP, unopened, in the folder `updates`. The start menu installs it at the next start
  and deletes it.

Nobody has to unpack anything onto a stick in use. There, Finder's "Replace" swaps a whole folder for the new one, and the
user's own plug-ins would go with the old one.

## What is in it

A program with plug-ins:

```text
driftos-0.0.8.zip
├── package.txt        what this is, and a list of its files
├── autoexec.bin       the start menu. Optional
├── app/               the program. Goes to apps/<id>/
├── kernel/            Linux 6.12, if the program needs it. Goes to kernel/. Optional
└── plugins/           only .clap files. Go to Plugins/. Optional
```

A ZIP with several programs has `apps/<id>/` for each instead of `app/`: EMBER16 for the unit's own Linux and for Linux 6.12
can be one ZIP with `apps/sp16app/`, `apps/sp16app612/` and `kernel/`. Everything in a program's folder arrives as it is,
its `app.ini` and its start screen (`splash.png`, `splash.bmp` or `animation.gif`) too.

A plug-in, with a folder only if it needs data files of its own:

```text
Kerf-0.7.0.zip
├── package.txt
├── Kerf.clap          goes to Plugins/
├── Kerf/              goes beside Kerf.clap, which is in Plugins/ unless the user moved it. Optional
└── LICENSES.txt       stays in the ZIP
```

The folder may have another name. A ZIP with several plug-ins needs a folder with each one's name, so that the menu knows
what belongs together.

A sample pack:

```text
Dusty-Drums.zip
├── package.txt
└── samples/           goes to PIONEER DJ SAMPLER/Samples/<name>/, after a yes on the screen
```

Linux 6.12, which all programs that need it share:

```text
linux-6.12.zip
├── package.txt
└── kernel/
    ├── zImage-sp16-dtb           the kernel with its device tree
    ├── zImage-sp16-dtb.sha256    its SHA-256, as sha256sum writes it
    ├── kexec_ram.ko              the module that starts it
    ├── kexec_ram.ko.sha256
    └── COPYING                   licences and notes go along. Optional
```

The four files are one set: a ZIP brings all of them or none, and each `.sha256` has to fit its file.

Texts (`.txt`, `.md`, `.pdf`, `.html`) may be at the top of any ZIP. They are not installed. Manuals are not for the
stick: offer them as a download of their own, as `driftos-<version>-docs.zip` is. Put the licences that have to go with a
program in one file, `app/LICENSES.txt`. A ZIP with `package.txt` must leave out `data/`, `updates/` and `PIONEER DJ SAMPLER/`.

## package.txt

```text
# The menu skips lines like this one and empty lines.
type=app
id=driftos
name=DriftOS
version=0.0.8
launcher=driftos 5
file 9c3c2e39c1255cc98c0a7d1d68e28e1f256db572fb943c5845081cb4cd0d1894 276626 app/LICENSES.txt
file 3b2652a4b1da62c08d5fe34d5ee43896a2cab378e51b4bf9de8abbadc0259f85 9126040 app/driftos
file 914b525bd5b77ae63faccf4f78ffcea28e5b23943f37e5edd8e247c731831d49 747520 autoexec.bin
file f614c9feb555444b700dd55e10309689e9a8b9ad81c78cc44f3af4fd25509434 239068 plugins/Anvil.clap
old 0d43acbe3ca390975ffb3977e172fbd174f3584327208e3f0bbe4b3d3ba32884 plugins/Anvil.clap
end
```

| Line | |
| --- | --- |
| `type=` | `app`, `plugin`, `samples` or `kernel`. Before the first `file` line |
| `id=` | needed with `app/`: the folder in `apps/` and in `data/`. `a-z 0-9 _ -`, at most 32. Not `bootmenu` or `presets` |
| `name=`, `version=` | what the menu shows, at most 63 and 24 bytes in UTF-8. The rest is cut off |
| `launcher=` | needed with an `autoexec.bin`: whose start menu it is and a whole number that grows with each change of it |
| `file <sha256> <bytes> <path>` | one for every file except `package.txt`. The path goes to the end of the line and may have spaces |
| `old <sha256> <path>` | after a program's plug-in: the same plug-in as an earlier release of the program had it, under its name then |
| `end` | the last line, so that a list that was cut off is noticed |

UTF-8, `/` in paths, and any keys a menu does not know are skipped. A path has at most 200 bytes. No part of it starts with
a dot, starts or ends with a space, ends with a dot, or has one of `\ : * ? " < > |`. Two paths that differ only in capitals
are one file on a stick, so a ZIP with both is refused. The ZIP itself is an ordinary one, stored or deflated, with no
password and no ZIP64. It may have one folder around everything.

**The `old` lines matter for a program that brings plug-ins.** A menu replaces a plug-in in `Plugins/` only if it is one
that an earlier release brought, and these lines are how it knows. Without them the plug-in counts as the user's own, and
stays at its old version. DriftOS's come from [`tools/shipped-plugins.tsv`](../tools/shipped-plugins.tsv).

[`tools/stick-package.py`](../tools/stick-package.py) writes DriftOS's. The least a script needs, in a folder with the
files as they go into the ZIP:

```sh
{ printf 'type=plugin\nname=Kerf\nversion=0.7.0\n'
  find . -type f ! -name package.txt ! -name '.*' | sed 's|^\./||' | LC_ALL=C sort | while IFS= read -r f; do
    echo "file $(sha256sum < "$f" | cut -c1-64) $(wc -c < "$f" | tr -d ' ') $f"; done
  echo end; } > package.txt
```

On a Mac, `shasum -a 256` stands for `sha256sum`.

## What a start menu does with it

DriftOS's is in [`boot/src/install`](https://github.com/PimpMySP16/sp16-bootloader/tree/main/src/install), about 3,700 lines of C with nothing but zlib. AGPL-3.0, so
EMBER16 can take it as it is. Any menu that follows these rules works with the same ZIPs:

1. **Check everything first.** Every file on the list is there with its size and SHA-256, nothing else is there, the
   program and plug-ins are whole and built for this unit, and there is room. If not, nothing on the stick changes, the
   ZIP stays, and the menu says why.
2. **Unpack beside the old version**, then swap by renaming. A stick that is pulled at any moment starts the old version
   or the new one, also when it is pulled again while the menu finishes the update. The ZIP goes last, and only if it is
   still the one that was installed.
3. **Replace all of `apps/<id>/`**, and only that. Files that the user added there move along, and so does a file of the old
   version that the user changed and the new version does not have. `data/` is never touched. **`kernel/` is replaced in the
   same way**, as one set.
4. **Replace a plug-in** only if it is the program's own from before (`old`), or a copy that was cut off. One that the user
   deleted stays deleted. A plug-in's own ZIP replaces every copy.
5. **Keep your own menu.** `autoexec.bin` is replaced only by one with the same `launcher=` name and the same or a higher
   number. So DriftOS's ZIP leaves EMBER16's menu alone, and EMBER16's leaves DriftOS's.
6. **Ask before samples**, never replace a sound, and write nothing else in `PIONEER DJ SAMPLER/`.
7. **Take an unpacked ZIP too.** Safari unpacks what it downloads, so the folder counts like the ZIP. Skip `__MACOSX`,
   `.DS_Store` and `._` files.
8. **On a new stick** the same files are at the top: `package.txt` there means that the menu sorts them into their places
   in the same way. A text of the user's own stays, whatever its name.
9. **Keep what was replaced** until the next update, here in `data/bootmenu/replaced/`, with the path that it had on the
   stick. A file that the user changed and the new version brings again is there too.

ZIPs from before this page work as well, without the checks that a list allows: programs in `apps/<id>/`, as EMBER16's stick
ZIP has them, plug-ins at the top, in `Plugins/` or in `Plugins/<Folder>/`, or `kernel/`. Their manuals are left out.
For an app without a list, the launcher also skips documents in `LICENSES/` and EMBER16's optional CSV files,
`README-GUIDES.txt` and `LICENSE-midi.guide.txt` under `PIONEER DJ SAMPLER/MIDI/Guides/`. Existing guides stay as they are.
