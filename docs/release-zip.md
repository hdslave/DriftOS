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
└── plugins/           only .clap files. Go to Plugins/. Optional
```

A plug-in, with `<Name>/` only if it needs data files of its own:

```text
Kerf-0.7.0.zip
├── package.txt
├── Kerf.clap          goes to Plugins/
├── Kerf/              goes to Plugins/Kerf/. Optional
└── LICENSES.txt       stays in the ZIP
```

A sample pack:

```text
Dusty-Drums.zip
├── package.txt
└── samples/           goes to PIONEER DJ SAMPLER/Samples/<name>/, after a yes on the screen
```

Texts (`.txt`, `.md`, `.pdf`, `.html`) may be at the top of any ZIP. They are not installed. Manuals are not for the
stick: offer them as a download of their own, as `driftos-<version>-docs.zip` is. Put the licences that have to go with a
program in one file, `app/LICENSES.txt`. No ZIP may hold `data/`, `updates/`, `kernel/` or `PIONEER DJ SAMPLER/`.

## package.txt

```text
# The menu skips lines like this one and empty lines.
type=app
id=driftos
name=DriftOS
version=0.0.8
launcher=driftos 1
file 9c3c2e39c1255cc98c0a7d1d68e28e1f256db572fb943c5845081cb4cd0d1894 276626 app/LICENSES.txt
file 3b2652a4b1da62c08d5fe34d5ee43896a2cab378e51b4bf9de8abbadc0259f85 9126040 app/driftos
file 5f70bf18a086007016e948b04aed3b82103a36bea41755b6cddfaf10ace3c6ef 610304 autoexec.bin
file f614c9feb555444b700dd55e10309689e9a8b9ad81c78cc44f3af4fd25509434 239068 plugins/Anvil.clap
old 0d43acbe3ca390975ffb3977e172fbd174f3584327208e3f0bbe4b3d3ba32884 plugins/Anvil.clap
end
```

| Line | |
| --- | --- |
| `type=` | `app`, `plugin` or `samples`. Before the first `file` line |
| `id=` | needed for `app`: the folder in `apps/` and in `data/`. `a-z 0-9 _ -`, at most 32. Not `bootmenu` or `presets` |
| `name=`, `version=` | what the menu shows, at most 63 and 24 characters |
| `launcher=` | needed with an `autoexec.bin`: whose start menu it is and a whole number that grows with each change of it |
| `file <sha256> <bytes> <path>` | one for every file except `package.txt`. The path goes to the end of the line and may have spaces |
| `old <sha256> <path>` | after a program's plug-in: the same plug-in as an earlier release of the program had it, under its name then |
| `end` | the last line, so that a list that was cut off is noticed |

UTF-8, `/` in paths, and any keys a menu does not know are skipped. A path has at most 200 characters. No part of it starts
with a dot, starts or ends with a space, ends with a dot, or has one of `\ : * ? " < > |`. The ZIP itself is an ordinary
one, stored or deflated, with no password and no ZIP64. It may have one folder around everything.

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

DriftOS's is in [`boot/src/install`](../boot/src/install), about 2,500 lines of C with nothing but zlib. AGPL-3.0, so
EMBER16 can take it as it is. Any menu that follows these rules works with the same ZIPs:

1. **Check everything first.** Every file on the list is there with its size and SHA-256, nothing else is there, the
   program and plug-ins are whole and built for this unit, and there is room. If not, nothing on the stick changes, the
   ZIP stays, and the menu says why.
2. **Unpack beside the old version**, then swap by renaming. A stick that is pulled at any moment starts the old version
   or the new one. The ZIP goes last.
3. **Replace all of `apps/<id>/`**, and only that. Files that the user added there move along. `data/` is never touched.
4. **Replace a plug-in** only if it is the program's own from before (`old`). One that the user deleted stays deleted. A
   plug-in's own ZIP replaces every copy.
5. **Keep your own menu.** `autoexec.bin` is replaced only by one with the same `launcher=` name and the same or a higher
   number. So DriftOS's ZIP leaves EMBER16's menu alone, and EMBER16's leaves DriftOS's.
6. **Ask before samples**, never replace a sound, and write nothing else in `PIONEER DJ SAMPLER/`.
7. **Take an unpacked ZIP too.** Safari unpacks what it downloads, so the folder counts like the ZIP. Skip `__MACOSX`,
   `.DS_Store` and `._` files.
8. **On a new stick** the same files are at the top: `package.txt` there means that the menu sorts them into their places
   in the same way.

ZIPs from before this page work as well, without the checks that a list allows: one program in `apps/<id>/` with an
`app.ini`, as EMBER16's stick ZIP has it, or plug-ins at the top or in `Plugins/`. Their manuals are left out.
