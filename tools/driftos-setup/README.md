# DriftOS Setup

One desktop installer codebase, with three downloads. No Python installation is
needed by users of the packaged application. The sampler and boot menu are unchanged.

| Computer | Download | Open |
| --- | --- | --- |
| Mac (Apple Silicon or Intel) | `DriftOS-Setup-macOS-universal.zip` | Double-click ZIP, then DriftOS Setup.app |
| Windows (x64) | `DriftOS-Setup-Windows-x64.exe` | Double-click the executable |
| Linux (x64, Ubuntu 22.04-class or newer compatible desktop) | `DriftOS-Setup-Linux-x64.tar.gz` | Extract, then launch DriftOS Setup |

The guided window is identical across platforms. An internet connection is needed
to check for releases; the local ZIP option works offline.

## For new users

1. Insert a FAT32 USB stick. Setup only offers mounted external USB/FAT32 volumes
   that it can identify. It never formats a disk.
2. Open DriftOS Setup, select the correct volume. The latest published release
   is selected automatically; preview builds are labelled.
3. Select Review changes, then Install now or Update now after confirming. Setup downloads the official ZIP
   and SHA-256 file, verifies it, and writes individual files, not folders.
4. Once verification finishes, eject the stick normally. Start the SP-16 without
   the stick, wait for the stock home screen, then insert it and select DriftOS.

If you already downloaded the ZIP and matching .sha256 from the official GitHub
release, you can use the offline option. A local checksum verifies consistency
but does not authenticate the origin of files downloaded elsewhere.

## Existing libraries and recovery

- Existing projects, audio samples, configuration and user presets are outside
  the release write allowlist. The default MIDI preset table is seeded only when
  absent; existing tables are preserved.
- Setup recognizes unchanged files and files installed by Setup from their
  receipt or matching hashes from existing official bundle documentation. Existing non-matching, untracked boot menus and bundled-file
  collisions are kept by default. Choose the replacement options only after
  reviewing the named files. Replaced files are backed up first.
- Each transaction keeps replaced files both in the stick's
  .driftos-setup/transactions/ folder and in **DriftOS Backups** in your home
  folder. Recovery verifies the original hashes before restoring files. It
  refuses if a file has been independently changed. Only files created by the
  interrupted transaction and still matching that transaction may be removed.
- If a write fails, do not run the SP-16 with a partly updated stick. Reinsert it
  in your computer and choose **Recover update**. Keep an independent
  backup of irreplaceable work. No installer can guarantee protection against
  physical drive failure, corrupted FAT metadata, or loss of power.
- Recovery logs and backups are retained rather than automatically deleted.

## Maintenance

Python 3.13, Tk, certifi for TLS roots, PyInstaller for distribution. The stdlib
core is separate from the window and volume detection. No runtime changes and
no duplicate package format. Current and future release ZIPs are the source of
truth; if the package layout changes, update the explicit path allowlist and
tests. Build on the target platform:

    python -m pip install -r tools/driftos-setup/requirements-build.txt
    python tools/driftos-setup/test_setup.py -v
    python tools/driftos-setup/test_gui.py -v  # use xvfb-run -a on a headless Linux host
    python tools/driftos-setup/build.py  # Windows or Linux; native Mac if desired
    python tools/driftos-setup/build.py --universal-mac  # macOS; needs universal2 Python

Every tagged release includes all three Setup downloads and `driftos-setup.sha256`; CI blocks the draft if a build or smoke test fails. Main, release and manual CI builds run the native matrix, window workflow tests and packaged GUI smoke test. The Mac download contains both CPU slices and the exact same artifact is launched on a separate Intel runner.
For Linux the build smoke uses xvfb-run. macOS builds are not Developer ID
notarized; before promoting them as a frictionless public download, configure
Developer ID signing/notarization. Windows executables also need a publisher
certificate if SmartScreen trust is required. No security settings are changed.

Manual testing before public release: fresh and populated disposable FAT32
sticks on each platform; real USB disconnect and reconnect during a write;
failed checksum, insufficient space, and full recovery; boot the resulting
stick on a physical SP-16. Never test interruption on someone else's library.
