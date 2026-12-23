"""`--offline-test FOLDER`: install the included package into an empty folder with the network off.

FOLDER stands in for the USB stick, so the packaged application runs its real window, checks and
file writes without a drive. The test fails if GitHub answers. offline_check.py cuts the network and
runs it on each platform's finished download."""
from __future__ import annotations

from pathlib import Path
import time
import tkinter as tk
import traceback

import drives
import setup_core as core
import setup_app

SAVED = "Projects/keep.prj"


def install(folder: Path) -> str:
    if any(folder.iterdir()):
        raise RuntimeError("The offline test needs an empty folder.")
    (folder / SAVED).parent.mkdir()
    (folder / SAVED).write_bytes(b"existing project")
    errors = []
    # The process ends after this test, so these replacements are never undone.
    drives.list_drives = lambda: [drives.Drive(folder, "offline-test", "TEST")]
    setup_app.messagebox.askyesno = lambda *_, **__: True
    setup_app.messagebox.showerror = lambda _title, text, **_: errors.append(text)
    window = tk.Tk()
    app = setup_app.App(window, smoke=True)
    app.backup = folder.with_name(folder.name + "-backup")

    def settle():
        stop = time.monotonic() + 120
        window.update()
        while app.pending:
            if time.monotonic() > stop:
                raise RuntimeError("Timed out: " + app.status.get())
            window.update()
            time.sleep(.02)
        if errors:
            raise RuntimeError(errors[0])

    app.start()
    settle()
    if "Could not contact GitHub" not in app.release_hint.get():
        raise RuntimeError("The network is on: " + app.release_hint.get())
    if app.included is None or app.package is not app.included:
        raise RuntimeError("Setup did not select an included package.")
    app.install_btn.invoke()
    settle()
    app.apply_btn.invoke()
    settle()
    if app.page != 2:
        raise RuntimeError("The install did not finish: " + app.status.get())
    package = app.included
    app.close()
    for name, content in package.files.items():
        if (folder / name).read_bytes() != content:
            raise RuntimeError("Installed file differs: " + name)
    if (folder / SAVED).read_bytes() != b"existing project":
        raise RuntimeError("An existing project changed.")
    return f"Installed DriftOS {package.version} offline: {len(package.files)} files, stick ZIP {package.digest}"


def run(folder: Path) -> int:
    # A windowed application has no console on Windows, so the result also goes beside the folder.
    try:
        code, text = 0, install(folder.resolve())
    except Exception:
        code, text = 1, traceback.format_exc()
    folder.with_name(folder.name + "-result.txt").write_text(text + "\n", encoding="utf-8")
    return code
