# DriftOS Setup

> **No longer built or released.** New releases have the stick ZIP only. To install or update DriftOS, follow
> [the steps in the README](../../README.md#run-on-the-sp-16). A copy of Setup you already have can
> still install or update a stick from the ZIP and checksum of 0.0.7 or earlier, and recover an update that was
> interrupted. It refuses later ZIPs, whose files are in `driftos-system`, before it writes anything. The rest of this page describes Setup as it was when it shipped.

DriftOS Setup installed or updated DriftOS on a FAT32 USB stick.
The packaged application runs without a separate Python installation.

When upgrading to 0.0.7 or later, download Setup from the release you plan to install.
Setup from 0.0.6-alpha rejects stick packages that include the bundled MIDI chord bank.

| Computer | Download | Open |
| --- | --- | --- |
| Mac (Apple Silicon or Intel) | `DriftOS-Setup-macOS-universal.zip` | Double-click ZIP, then DriftOS Setup.app |
| Windows (x64) | `DriftOS-Setup-Windows-x64.exe` | Double-click the executable |
| Linux (x64, Ubuntu 22.04-class or newer compatible desktop) | `DriftOS-Setup-Linux-x64.tar.gz` | Extract, then launch DriftOS Setup |

The guided window is identical across platforms. Setup from releases after 0.0.7 includes that version of
DriftOS and installs it without an internet connection. Online, it also offers newer releases.
The 0.0.7 Setup needs a connection, or [a downloaded ZIP](#install-a-downloaded-build).

## For new users

1. Back up your library and insert a FAT32 USB stick. Setup only offers mounted external USB/FAT32 volumes
   that it can identify. It never formats a disk.
2. Open DriftOS Setup, select the correct volume. Setup selects the version it includes, or the latest
   published release if that is newer; preview builds are labelled.
3. Select Review changes, then Install now or Update now after confirming. Setup verifies the included ZIP, or
   the official ZIP it downloads, against its SHA-256 file and writes individual files, not folders.
4. Once verification finishes, eject the stick normally. Start the SP-16 without
   the stick, wait for the stock home screen, then insert it and select DriftOS.

Check **UTILITY › INFORMATION › Version No.** on the sampler after launch. Leave the boot stick inserted
until shutdown completes.

## Install a downloaded build

Setup’s online list contains published versions. To try [a development build from Actions](https://github.com/hdslave/DriftOS/actions/workflows/ci.yml?query=branch%3Amain),
sign in to GitHub, open a successful run and download **stick-package** and the Setup artifact for
your computer from that run. Extract the outer archive on your computer. Keep the stick ZIP inside
it zipped. For an offline release install, download the same pair of files directly from the release.

1. Choose **Use a downloaded ZIP…** in Setup.
2. Select `driftos-<version>-stick.zip`, then `driftos-<version>.sha256` from that same build.
   For the 0.0.7 development build these are `driftos-0.0.7-stick.zip` and `driftos-0.0.7.sha256`.
3. Check the version and destination, then continue from **Review changes** above.

Setup reads which DriftOS is on the stick from the program itself. If the version you select is older, it says so
before the review and asks again before it writes. An older DriftOS can open newer projects read-only, or lose newer
settings when it saves. Development builds keep the number of the last release. If the stick has a different build
with the same number, Setup says that it cannot tell which one is newer.

Setup from a development run also includes that run's build. If a published release has the same version
number, Setup selects the published one and lists its own as **included with Setup**.

A local checksum verifies consistency. Use files from the official repository and keep each build’s
files together, since successive development builds can have the same filenames.

## Existing libraries and recovery

- Existing projects, audio samples, configuration and user presets are outside
  the release write allowlist. The default MIDI preset table is seeded only when
  absent; existing tables are preserved.
- Setup recognizes unchanged files and files installed by Setup from their
  receipt or matching hashes from existing official bundle documentation. Existing non-matching, untracked boot menus and bundled-file
  collisions are kept by default. Choose the replacement options only after
  reviewing the named files. Replaced files are backed up first.
- When a bundled plug-in has a new file name, Setup removes the old file and its
  documents once the new files are installed and verified. It only removes a file
  that is identical to a released version in the package's list, to what Setup
  installed, or to the plug-in that `PLUGINS.txt` on the stick identifies by its
  hash, and backs it up first. Any other file is kept, and so is an old file whose
  replacement was not installed. The review names the files it removes and keeps.
  An emptied documentation folder is removed too. Presets and samples are never
  touched.
- If an old file changes during the update, or the computer refuses to delete it,
  Setup keeps it, finishes the update and names the file on the last page. The next
  review offers to remove it again, unless it was changed.
- Each transaction keeps replaced and removed files both in the stick's
  .driftos-setup/transactions/ folder and in **DriftOS Backups** in your home
  folder. Recovery verifies the original hashes before restoring files. It
  refuses if a file that the update writes has been independently changed. An old
  file that the update only removes stays as it is if somebody changed it, and
  Setup names it. Only files created by the interrupted transaction and still
  matching that transaction may be removed.
- If a write fails, do not run the SP-16 with a partly updated stick. Reinsert it
  in your computer and choose **Recover update**, in the Setup version that
  started the update or a later one. Keep an independent
  backup of irreplaceable work. No installer can guarantee protection against
  physical drive failure, corrupted FAT metadata, or loss of power.
- Recovery logs and backups are retained rather than automatically deleted.

## Maintenance

Python 3.13, Tk, certifi for TLS roots, PyInstaller for distribution. The stdlib
core is separate from the window and volume detection. No runtime changes and
no duplicate package format. Current and future release ZIPs are the source of
truth; if the package layout changes, update the explicit path allowlist and
tests. The `RETIRED.tsv` of packages up to 0.0.7 is a copy of [tools/retired-plugins.tsv](../retired-plugins.tsv).
Build on the target platform:

    python -m pip install -r tools/driftos-setup/requirements-build.txt
    python tools/driftos-setup/test_setup.py -v
    python tools/driftos-setup/test_gui.py -v  # use xvfb-run -a on a headless Linux host
    python tools/driftos-setup/build.py  # Windows or Linux; native Mac if desired
    python tools/driftos-setup/build.py --universal-mac  # macOS; needs universal2 Python

Add `--stick-package FOLDER` to include the stick ZIP and `.sha256` in that folder, as CI does with the
**stick-package** from the same run. A build without it needs internet or a downloaded ZIP. `offline_check.py`
cuts a finished download's network and installs its included package into a temporary folder. On Windows it
adds a firewall rule for the test, which needs an administrator, and turns on the Windows firewall.

CI no longer builds the applications. It runs `test_setup.py` only.
For Linux the build smoke uses xvfb-run. macOS builds are not Developer ID
notarized; before promoting them as a frictionless public download, configure
Developer ID signing/notarization. Windows executables also need a publisher
certificate if SmartScreen trust is required. No security settings are changed.

Manual testing before public release: fresh and populated disposable FAT32
sticks on each platform; real USB disconnect and reconnect during a write;
failed checksum, insufficient space, and full recovery; boot the resulting
stick on a physical SP-16. Never test interruption on someone else's library.
