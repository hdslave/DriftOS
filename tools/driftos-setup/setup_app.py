"""DriftOS Setup: native window using only Python's standard library."""
from __future__ import annotations

from pathlib import Path
import sys
import queue
import threading
import tkinter as tk
from tkinter import ttk, messagebox, filedialog

import drives
import setup_core as core


class App:
    def __init__(self, window, smoke=False):
        self.w = window
        self.w.title("DriftOS Setup")
        self.w.geometry("650x625")
        self.w.minsize(590, 560)
        self.q = queue.Queue()
        self.disks = []
        self.pending = False
        self.package = None
        self.reviewed = None
        self.status = tk.StringVar(value="Connect a FAT32 USB stick to get started.")
        self.boot = tk.BooleanVar(value=False)
        self.collision = tk.BooleanVar(value=False)
        self.drive_value = tk.StringVar()
        self.version_value = tk.StringVar()
        self.backup = Path.home() / "DriftOS Backups"

        frame = ttk.Frame(window, padding=24)
        frame.pack(fill="both", expand=True)
        ttk.Label(frame, text="DriftOS Setup", font=("TkDefaultFont", 24, "bold")).pack(anchor="w")
        ttk.Label(frame, text="Install or update DriftOS on your SP-16 USB stick. Your library stays yours.",
                  wraplength=560).pack(anchor="w", pady=(4, 20))

        ttk.Label(frame, text="1   Choose your USB stick", font=("TkDefaultFont", 13, "bold")).pack(anchor="w")
        row = ttk.Frame(frame)
        row.pack(fill="x", pady=(5, 12))
        self.disk_box = ttk.Combobox(row, textvariable=self.drive_value, state="readonly")
        self.disk_box.pack(side="left", expand=True, fill="x")
        self.refresh_btn = ttk.Button(row, text="Refresh", command=self.refresh)
        self.refresh_btn.pack(side="left", padx=(8, 0))
        self.disk_box.bind("<<ComboboxSelected>>", lambda _: self.describe())
        self.drive_hint = ttk.Label(frame, text="")
        self.drive_hint.pack(anchor="w", pady=(0, 15))

        ttk.Label(frame, text="2   Choose a release", font=("TkDefaultFont", 13, "bold")).pack(anchor="w")
        row = ttk.Frame(frame)
        row.pack(fill="x", pady=(5, 8))
        self.version_box = ttk.Combobox(row, textvariable=self.version_value, state="readonly")
        self.version_box.pack(side="left", expand=True, fill="x")
        self.version_box.bind("<<ComboboxSelected>>", lambda _: self.clear_package())
        self.online_btn = ttk.Button(row, text="Get releases", command=self.get_releases)
        self.online_btn.pack(side="left", padx=(8, 0))
        self.local_btn = ttk.Button(row, text="Use local ZIP…", command=self.local_package)
        self.local_btn.pack(side="left", padx=(8, 0))
        ttk.Label(frame, text="Existing boot menus and untracked plug-ins are kept by default.",
                  wraplength=560).pack(anchor="w")
        self.boot_cb = ttk.Checkbutton(frame, text="Replace an existing, unrecognized boot menu (backed up first)",
                                       variable=self.boot, command=self.invalidate_review)
        self.boot_cb.pack(anchor="w")
        self.collision_cb = ttk.Checkbutton(frame, text="Replace conflicting untracked release files (backed up first)",
                                            variable=self.collision, command=self.invalidate_review)
        self.collision_cb.pack(anchor="w", pady=(0, 12))
        ttk.Label(frame, text=f"Computer backups: {self.backup}", wraplength=560).pack(anchor="w")
        review_frame = ttk.Frame(frame)
        review_frame.pack(fill="both", expand=True, pady=(12, 8))
        self.preview = tk.Text(review_frame, height=8, wrap="word", state="disabled")
        scroll = ttk.Scrollbar(review_frame, orient="vertical", command=self.preview.yview)
        self.preview.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.preview.pack(side="left", fill="both", expand=True)
        self.progress = ttk.Progressbar(frame, mode="indeterminate")
        self.progress.pack(fill="x", pady=(5, 5))
        ttk.Label(frame, textvariable=self.status, wraplength=560).pack(anchor="w")
        row = ttk.Frame(frame)
        row.pack(fill="x", pady=(10, 0))
        self.apply_btn = ttk.Button(row, text="Apply reviewed changes", command=self.apply, state="disabled")
        self.apply_btn.pack(side="right")
        self.install_btn = ttk.Button(row, text="Review", command=self.review)
        self.install_btn.pack(side="right", padx=(0, 8))
        self.recover_btn = ttk.Button(row, text="Recover interrupted update", command=self.recover)
        self.recover_btn.pack(side="left")
        self.widgets = [self.disk_box, self.refresh_btn, self.version_box, self.online_btn, self.local_btn,
                        self.boot_cb, self.collision_cb, self.install_btn, self.recover_btn, self.apply_btn]
        self.w.protocol("WM_DELETE_WINDOW", self.close)
        self.w.after(80, self.poll)
        if not smoke:
            self.refresh()
            self.get_releases()

    def close(self):
        if self.pending:
            messagebox.showinfo("Working", "Wait for the current operation to finish. Do not unplug the stick.")
        else:
            self.w.destroy()

    def display(self, text):
        self.preview.configure(state="normal")
        self.preview.delete("1.0", "end")
        self.preview.insert("1.0", text)
        self.preview.configure(state="disabled")

    def busy(self, enabled):
        self.pending = enabled
        for widget in self.widgets:
            widget.configure(state="disabled" if enabled else ("readonly" if isinstance(widget, ttk.Combobox) else "normal"))
        if not enabled and self.reviewed is None:
            self.apply_btn.configure(state="disabled")
        if enabled:
            self.progress.start(12)
        else:
            self.progress.stop()

    def work(self, func, done, description):
        if self.pending:
            return
        self.busy(True)
        self.status.set(description)
        def worker():
            try:
                self.q.put(("done", done, func()))
            except Exception as e:
                self.q.put(("error", None, str(e)))
        threading.Thread(target=worker, daemon=True).start()

    def report(self, msg):
        self.q.put(("progress", None, msg))

    def poll(self):
        try:
            while True:
                kind, cb, value = self.q.get_nowait()
                if kind == "progress":
                    self.status.set(value)
                else:
                    self.busy(False)
                    if kind == "error":
                        self.status.set("Stopped safely. If an update was interrupted, use Recover.")
                        messagebox.showerror("DriftOS Setup", value)
                    else:
                        cb(value)
        except queue.Empty:
            pass
        self.w.after(80, self.poll)

    def refresh(self):
        try:
            self.disks = drives.list_drives()
            self.disk_box.configure(values=[f"{d.label}   ({d.root})" for d in self.disks])
            self.disk_box.current(0) if len(self.disks) == 1 else self.drive_value.set("")
            self.describe()
        except Exception as e:
            self.status.set(str(e))

    def selected(self):
        i = self.disk_box.current()
        if i < 0 or i >= len(self.disks):
            raise core.Refused("Select a FAT32 USB stick.")
        return self.disks[i]

    def invalidate_review(self):
        self.reviewed = None
        self.apply_btn.configure(state="disabled")
        self.display("")

    def describe(self):
        self.invalidate_review()
        try:
            d = self.selected()
            if core.target(d.root, core.META + "/pending.json").exists():
                desc = "Interrupted update detected. Recover before installing."
            elif (d.root / "driftos").exists():
                desc = "Existing DriftOS installation detected."
            elif (d.root / "hdslaveos-sp16").exists():
                desc = "Legacy hdslaveOS-SP16 detected. Its files will remain intact."
            else:
                desc = "New installation. Existing files are not erased."
        except Exception:
            desc = "Only mounted external FAT32 USB drives are shown. Never format a stick with your music."
        self.drive_hint.configure(text=desc)
        self.display("")

    def clear_package(self):
        self.package = None
        self.invalidate_review()

    def get_releases(self):
        self.invalidate_review()
        def done(tags):
            self.package = None
            self.version_box.configure(values=tags)
            if tags:
                self.version_box.current(0)
                self.status.set("Select your USB stick, then review the installation.")
            else:
                self.status.set("No published stick packages found. You can use a local ZIP.")
        self.work(core.releases, done, "Checking official GitHub releases…")

    def local_package(self):
        name = filedialog.askopenfilename(title="Select official DriftOS stick ZIP", filetypes=[("ZIP", "*.zip")])
        if not name:
            return
        checks = filedialog.askopenfilename(title="Select its matching SHA-256 file", filetypes=[("Checksums", "*.sha256")])
        if not checks:
            return
        self.invalidate_review()
        def done(p):
            self.package = p
            self.version_value.set("Local: " + p.version)
            self.status.set("Local ZIP matches the selected checksum. Use release files from the official GitHub page.")
        def read():
            with Path(name).open("rb") as z, Path(checks).open("rb") as c:
                return core.Package.read(z.read(core.MAX_BYTES + 1), c.read(100_001), Path(name).name)
        self.work(read, done, "Checking local package…")

    def review(self):
        self.invalidate_review()
        try:
            d = self.selected()
            tag = self.version_value.get()
            existing = self.package
            replace, boot = self.collision.get(), self.boot.get()
        except Exception as e:
            messagebox.showerror("DriftOS Setup", str(e))
            return
        def prepare():
            p = existing or core.download(tag)
            drives.confirm(d)
            return p, core.plan(d.root, p, replace, boot)
        def done(result):
            p, plan = result
            self.package = p
            text = (f"Release: {p.version}\nUSB: {d.root}\n"
                    f"New or changed files: {len(plan.changes)} • Already current: {len(plan.same)}\n"
                    f"Preserved files: {len(plan.keep) + len(plan.conflicts)}\n"
                    "No folders will be replaced or formatted. All overwritten files are backed up.\n")
            for change in plan.changes:
                if change["old"] is not None:
                    text += "\nReplace (back up): " + change["name"]
            for name in plan.keep + plan.conflicts:
                text += "\nKeep: " + name
            if plan.conflicts:
                text += "\n\nSome untracked bundled files differ. Keep them by default or explicitly enable replacement."
            self.display(text)
            if not plan.changes:
                self.status.set("No files need changing. Existing conflicting files were kept.")
                return
            self.reviewed = (d, p, plan)
            self.apply_btn.configure(state="normal")
            self.status.set("Review the list, then apply changes when you are ready.")
        self.work(prepare, done, "Verifying release and reviewing the USB stick…")

    def apply(self):
        if self.reviewed is None:
            return
        d, p, plan = self.reviewed
        verb = "Update" if (d.root / "driftos").exists() else "Install"
        if messagebox.askyesno("Confirm " + verb,
                               f"{verb} DriftOS {p.version} on {d.label} ({d.root})?\n\n"
                               "All overwritten files are backed up. No folders are replaced."):
            self.reviewed = None
            self.work(lambda: core.install(d.root, p, plan, self.backup,
                                           lambda: drives.confirm(d), self.report),
                      self.complete, "Backing up files. Do not unplug your USB stick.")

    def complete(self, backup):
        self.status.set("Installation verified. Safely eject the USB stick before removing it.")
        self.describe()
        self.display(f"Success!\n\nBackup saved to:\n{backup}\n\n"
                     "Safely eject the stick. Start the SP-16 without it, wait for the stock home screen, then insert it and select DriftOS.")

    def recover(self):
        self.invalidate_review()
        try:
            d = self.selected()
            if not core.target(d.root, core.META + "/pending.json").exists():
                raise core.Refused("No interrupted installation was detected.")
        except Exception as e:
            messagebox.showerror("Recovery", str(e))
            return
        if messagebox.askyesno("Recovery", "Restore files from before the interrupted update? "
                               "Changed user files will not be overwritten."):
            def done(_):
                self.describe()
                self.status.set("Recovery complete. The previous files have been restored.")
            self.work(lambda: core.recover(d.root, lambda: drives.confirm(d), self.report), done, "Recovering…")


if __name__ == "__main__":
    window = tk.Tk()
    if "--smoke-test" in sys.argv:
        window.withdraw()
        App(window, smoke=True)
        window.update_idletasks()
        window.destroy()
    else:
        App(window).w.mainloop()
