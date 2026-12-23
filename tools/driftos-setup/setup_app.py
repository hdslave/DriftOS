"""DriftOS Setup: one guided, native desktop flow on each platform."""
from __future__ import annotations

from pathlib import Path
import sys
import queue
import threading
import tkinter as tk
from tkinter import ttk, messagebox, filedialog

import drives
import setup_core as core

OLDER = "An older DriftOS can open newer projects read-only, or lose newer settings when it saves."
OTHER_BUILD = "The stick has a different build with the same number. Setup cannot tell which one is newer."


class App:
    def __init__(self, window, smoke=False):
        self.w = window
        self.w.title("DriftOS Setup")
        self.w.geometry("820x590")
        self.w.minsize(760, 550)
        self.fit_id = None
        self.q = queue.Queue()
        self.worker_thread = None
        self.poll_id = None
        self.start_id = None
        self.disks = []
        self.pending = False
        self.package = None
        self.included = None
        self.reviewed = None
        self.status = tk.StringVar(value="Connect your USB stick to begin.")
        self.boot = tk.BooleanVar(value=False)
        self.collision = tk.BooleanVar(value=False)
        self.drive_value = tk.StringVar()
        self.version_value = tk.StringVar()
        self.release_hint = tk.StringVar(value="Looking for the latest published release…")
        self.backup = Path.home() / "DriftOS Backups"
        self.result_warning = False
        self.interrupted = False
        self.page = 0
        self.stage_text = tk.StringVar()
        self.heading = tk.StringVar()
        self.subtitle = tk.StringVar()

        # Quiet, editorial layout: a dark navigation rail, light paper and one
        # saturated action colour. Text and keyboard focus remain native Tk.
        self.bg, self.paper, self.line = "#edf1f0", "#ffffff", "#cdd8d5"
        self.ink, self.muted, self.accent = "#172a2a", "#526561", "#126e62"
        rail, rail_text = "#142c30", "#afcbca"
        window.configure(background=self.bg)
        style = ttk.Style(window)
        style.theme_use("clam")
        style.configure("TFrame", background=self.bg)
        style.configure("Paper.TFrame", background=self.paper)
        style.configure("TLabel", background=self.bg, foreground=self.ink, font=("TkDefaultFont", 11))
        style.configure("Title.TLabel", foreground=self.ink, font=("TkDefaultFont", 26, "bold"))
        style.configure("Eyebrow.TLabel", foreground=self.accent, font=("TkDefaultFont", 10, "bold"))
        style.configure("Muted.TLabel", foreground=self.muted)
        style.configure("Paper.TLabel", background=self.paper, foreground=self.ink)
        style.configure("PaperHint.TLabel", background=self.paper, foreground=self.muted)
        style.configure("PaperHeading.TLabel", background=self.paper, foreground=self.ink, font=("TkDefaultFont", 13, "bold"))
        style.configure("TButton", background=self.paper, foreground=self.ink, bordercolor=self.line,
                        lightcolor=self.line, darkcolor=self.line, padding=(10, 7), focuscolor=self.accent)
        style.map("TButton", background=[("active", "#e0eae7"), ("disabled", self.bg)], foreground=[("disabled", "#82908d")])
        style.configure("Primary.TButton", background=self.accent, foreground="white", bordercolor=self.accent,
                        lightcolor=self.accent, darkcolor=self.accent, padding=(16, 10), font=("TkDefaultFont", 11, "bold"), focuscolor="#bae9e2")
        style.map("Primary.TButton", background=[("active", "#0d574e"), ("disabled", "#c5d4cf")], foreground=[("disabled", "#526561")])
        style.configure("TCombobox", fieldbackground=self.paper, background=self.paper, foreground=self.ink,
                        arrowcolor=self.accent, padding=6, bordercolor=self.line, lightcolor=self.line, darkcolor=self.line)
        style.map("TCombobox", fieldbackground=[("readonly", self.paper)], foreground=[("readonly", self.ink)])
        window.option_add("*TCombobox*Listbox.background", self.paper)
        window.option_add("*TCombobox*Listbox.foreground", self.ink)
        window.option_add("*TCombobox*Listbox.selectBackground", self.accent)
        window.option_add("*TCombobox*Listbox.selectForeground", "white")
        style.configure("TCheckbutton", background=self.bg, foreground=self.ink, focuscolor=self.accent)
        style.map("TCheckbutton", background=[("active", self.bg)], foreground=[("disabled", self.muted)])
        style.configure("Vertical.TScrollbar", background=self.line, troughcolor=self.paper, bordercolor=self.paper,
                        lightcolor=self.line, darkcolor=self.line, arrowcolor=self.muted)
        style.configure("Horizontal.TProgressbar", background=self.accent, troughcolor="#dfe9e6", bordercolor=self.bg,
                        lightcolor=self.accent, darkcolor=self.accent, thickness=4)

        sidebar = tk.Frame(window, bg=rail, width=184, padx=22, pady=26)
        sidebar.pack(side="left", fill="y")
        sidebar.pack_propagate(False)
        logo = tk.Canvas(sidebar, width=54, height=54, bg=rail, highlightthickness=0)
        logo.pack(anchor="w", pady=(0, 14))
        logo.create_rectangle(2, 2, 52, 52, fill="#a9e3d6", outline="")
        logo.create_polygon(13, 13, 29, 13, 42, 25, 42, 30, 29, 41, 13, 41, fill=rail, outline="")
        logo.create_polygon(21, 20, 27, 20, 34, 27, 27, 34, 21, 34, fill="#a9e3d6", outline="")
        tk.Label(sidebar, text="DriftOS", fg="white", bg=rail, font=("TkDefaultFont", 21, "bold")).pack(anchor="w")
        tk.Label(sidebar, text="SP-16  /  SETUP", fg=rail_text, bg=rail, font=("TkDefaultFont", 9, "bold")).pack(anchor="w", pady=(4, 38))
        self.steps = []
        for title in ("Choose USB", "Review changes", "Ready to play"):
            label = tk.Label(sidebar, text=title, fg=rail_text, bg=rail, anchor="w", font=("TkDefaultFont", 11), pady=9)
            label.pack(fill="x")
            self.steps.append(label)

        main = ttk.Frame(window, padding=(26, 24, 26, 20))
        main.pack(side="left", fill="both", expand=True)
        ttk.Label(main, textvariable=self.stage_text, style="Eyebrow.TLabel").pack(anchor="w")
        ttk.Label(main, textvariable=self.heading, style="Title.TLabel").pack(anchor="w", pady=(4, 5))
        ttk.Label(main, textvariable=self.subtitle, style="Muted.TLabel", wraplength=490).pack(anchor="w", pady=(0, 18))

        # Reserve the footer first so the primary action never falls offscreen.
        footer = ttk.Frame(main)
        footer.pack(side="bottom", fill="x")
        self.progress = ttk.Progressbar(footer, mode="determinate", maximum=100, value=0)
        self.progress.pack(fill="x", pady=(8, 6))
        ttk.Label(footer, textvariable=self.status, style="Muted.TLabel", wraplength=480).pack(anchor="w", pady=(0, 10))
        actions = ttk.Frame(footer)
        actions.pack(fill="x")
        self.back_btn = ttk.Button(actions, text="Back", command=self.back)
        self.recover_btn = ttk.Button(actions, text="Recover update", command=self.recover)
        self.install_btn = ttk.Button(actions, text="Review changes  →", style="Primary.TButton", command=self.review)
        self.apply_btn = ttk.Button(actions, text="Install now", style="Primary.TButton", command=self.apply)
        self.finish_btn = ttk.Button(actions, text="Done", style="Primary.TButton", command=self.close)
        self.again_btn = ttk.Button(actions, text="Start over", command=self.back)
        self.content = ttk.Frame(main)
        self.content.pack(fill="both", expand=True)
        # Only the visible page participates in geometry negotiation. Using
        # place() made the page's natural height invisible to the root, so
        # larger Linux font metrics could silently clip the options row.
        self.pages = [ttk.Frame(self.content) for _ in range(3)]

        first = self.pages[0]
        disk_card = ttk.Frame(first, style="Paper.TFrame", padding=(16, 12))
        disk_card.pack(fill="x", pady=(0, 10))
        ttk.Label(disk_card, text="USB stick", style="PaperHeading.TLabel").pack(anchor="w")
        row = ttk.Frame(disk_card, style="Paper.TFrame")
        row.pack(fill="x", pady=(7, 5))
        self.disk_box = ttk.Combobox(row, textvariable=self.drive_value, state="readonly", width=16)
        self.disk_box.pack(side="left", expand=True, fill="x")
        self.refresh_btn = ttk.Button(row, text="Find USB", command=self.refresh)
        self.refresh_btn.pack(side="left", padx=(8, 0))
        self.disk_box.bind("<<ComboboxSelected>>", lambda _: self.describe())
        self.drive_hint = ttk.Label(disk_card, text="Insert a FAT32 USB stick and choose it here.", style="PaperHint.TLabel", wraplength=450)
        self.drive_hint.pack(anchor="w")

        release = ttk.Frame(first, style="Paper.TFrame", padding=(16, 12))
        release.pack(fill="x", pady=(0, 10))
        ttk.Label(release, text="DriftOS release", style="PaperHeading.TLabel").pack(anchor="w")
        row = ttk.Frame(release, style="Paper.TFrame")
        row.pack(fill="x", pady=(7, 4))
        self.version_box = ttk.Combobox(row, textvariable=self.version_value, state="readonly", width=16)
        self.version_box.pack(side="left", expand=True, fill="x")
        self.version_box.bind("<<ComboboxSelected>>", lambda _: self.clear_package())
        self.online_btn = ttk.Button(row, text="Refresh", command=self.get_releases)
        self.online_btn.pack(side="left", padx=(8, 0))
        ttk.Label(release, textvariable=self.release_hint, style="PaperHint.TLabel", wraplength=450).pack(anchor="w")
        opts = ttk.Frame(first)
        opts.pack(fill="x")
        self.advanced_btn = ttk.Button(opts, text="Other options…", command=self.toggle_advanced)
        self.advanced_btn.pack(side="left")
        self.local_btn = ttk.Button(opts, text="Use a downloaded ZIP…", command=self.local_package)
        self.local_btn.pack(side="right")

        second = self.pages[1]
        self.review_summary = ttk.Label(second, text="", style="PaperHeading.TLabel", padding=(12, 10), wraplength=470)
        self.review_summary.pack(fill="x", pady=(0, 8))
        self.review_notice = ttk.Label(second, text="", style="Muted.TLabel", wraplength=480)
        self.review_notice.pack(anchor="w", pady=(0, 10))
        box = ttk.Frame(second, style="Paper.TFrame", padding=2)
        box.pack(fill="both", expand=True)
        self.preview = tk.Text(box, width=1, height=5, wrap="word", state="disabled", background=self.paper,
                               foreground=self.ink, selectbackground="#c5e5dd", relief="flat", padx=12, pady=10,
                               highlightthickness=0, font=("TkDefaultFont", 11))
        scroll = ttk.Scrollbar(box, orient="vertical", command=self.preview.yview)
        self.preview.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.preview.pack(side="left", fill="both", expand=True)

        third = self.pages[2]
        result = ttk.Frame(third, style="Paper.TFrame", padding=20)
        result.pack(fill="both", expand=True)
        self.result_head = ttk.Label(result, text="", style="PaperHeading.TLabel", wraplength=450)
        self.result_head.pack(anchor="w", pady=(0, 12))
        self.result_body = ttk.Label(result, text="", style="Paper.TLabel", justify="left", wraplength=450)
        self.result_body.pack(anchor="w", pady=(0, 14))
        self.backup_label = ttk.Label(result, text="", style="PaperHint.TLabel", wraplength=450, justify="left")
        self.backup_label.pack(anchor="w")

        self.widgets = [self.back_btn, self.again_btn, self.finish_btn, self.disk_box, self.refresh_btn,
                        self.version_box, self.online_btn, self.local_btn, self.advanced_btn, self.install_btn,
                        self.recover_btn, self.apply_btn]
        self.show_page(0)
        self.status.trace_add("write", self.schedule_fit)
        self.release_hint.trace_add("write", self.schedule_fit)
        self.w.protocol("WM_DELETE_WINDOW", self.close)
        self.poll_id = self.w.after(80, self.poll)
        if not smoke:
            self.start_id = self.w.after(50, self.start)

    def start(self):
        self.start_id = None
        self.refresh(then=self.get_releases)

    def show_page(self, page):
        self.page = page
        for panel in self.pages:
            panel.pack_forget()
        self.pages[page].pack(fill="both", expand=True)
        titles = (("Welcome to DriftOS", "Choose the USB stick you use with your SP-16. Setup selects the newest version it can install."),
                  ("Review your changes", "Check the destination and what will change before anything is written."),
                  ("Ready for your SP-16", "You can now close Setup and safely eject the USB stick."))
        self.heading.set(titles[page][0])
        self.subtitle.set(titles[page][1])
        self.stage_text.set(f"STEP {page + 1} OF 3")
        for i, label in enumerate(self.steps):
            label.configure(text=f"{'✓' if i < page else str(i + 1).zfill(2)}  {('Choose USB', 'Review changes', 'Ready to play')[i]}",
                            fg="#ffffff" if i == page else "#afcbca", font=("TkDefaultFont", 11, "bold" if i == page else "normal"))
        for widget in (self.back_btn, self.recover_btn, self.install_btn, self.apply_btn, self.finish_btn, self.again_btn):
            widget.pack_forget()
        if page == 0:
            if self.interrupted:
                self.recover_btn.pack(side="right")
            else:
                self.install_btn.pack(side="right")
        elif page == 1:
            self.back_btn.pack(side="left")
            self.apply_btn.pack(side="right")
        else:
            self.again_btn.pack(side="left")
            self.finish_btn.pack(side="right")
        self.update_actions()
        self.schedule_fit()

    def schedule_fit(self, *_):
        if self.fit_id is None:
            self.fit_id = self.w.after_idle(self.fit_minimum)

    def fit_minimum(self):
        self.fit_id = None
        # Pack now propagates the visible page's natural size. Allow one
        # additional line of status text and preserve space for the footer.
        self.w.update_idletasks()
        minimum_w = max(760, self.w.winfo_reqwidth())
        minimum_h = max(550, self.w.winfo_reqheight() + 24)
        self.w.minsize(minimum_w, minimum_h)
        width, height = self.w.winfo_width(), self.w.winfo_height()
        if width <= 1 or height <= 1:
            width, height = 820, 590
        if width < minimum_w or height < minimum_h:
            self.w.geometry(f"{max(width, minimum_w)}x{max(height, minimum_h)}")

    def update_actions(self):
        if self.pending:
            return
        valid = bool(self.disks and self.disk_box.current() >= 0 and self.version_value.get() and not self.interrupted)
        self.install_btn.configure(state="normal" if valid else "disabled")
        self.apply_btn.configure(state="normal" if self.reviewed is not None else "disabled")
        self.recover_btn.configure(state="normal" if self.interrupted else "disabled")

    def back(self):
        self.reviewed = None
        self.show_page(0)
        self.describe()

    def toggle_advanced(self):
        dialog = tk.Toplevel(self.w)
        dialog.title("DriftOS Setup · Options")
        dialog.transient(self.w)
        dialog.resizable(False, False)
        frame = ttk.Frame(dialog, padding=22)
        frame.pack(fill="both", expand=True)
        ttk.Label(frame, text="Advanced options", style="Eyebrow.TLabel").pack(anchor="w")
        ttk.Label(frame, text="Leave these off unless you intentionally want to replace custom files.\nAll overwritten files are backed up first.", wraplength=420).pack(anchor="w", pady=12)
        ttk.Checkbutton(frame, text="Replace an unrecognized boot menu", variable=self.boot, command=self.invalidate_review).pack(anchor="w")
        ttk.Checkbutton(frame, text="Replace conflicting untracked release files", variable=self.collision, command=self.invalidate_review).pack(anchor="w", pady=8)
        def close_options():
            self.advanced_btn.configure(text="Other options… (changed)" if self.boot.get() or self.collision.get() else "Other options…")
            dialog.destroy()
        ttk.Button(frame, text="Done", style="Primary.TButton", command=close_options).pack(anchor="e", pady=(12, 0))
        dialog.protocol("WM_DELETE_WINDOW", close_options)
        dialog.grab_set()
        return dialog

    def close(self):
        if self.pending:
            messagebox.showinfo("Working", "Wait for the current operation to finish. Do not unplug the stick.", parent=self.w)
        else:
            for callback in (self.poll_id, self.start_id, self.fit_id):
                if callback is not None:
                    self.w.after_cancel(callback)
            self.poll_id = self.start_id = self.fit_id = None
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
        if enabled:
            self.progress.configure(mode="indeterminate")
            self.progress.start(12)
        else:
            self.progress.stop()
            self.progress.configure(mode="determinate", value=0)
            self.update_actions()

    def work(self, func, done, description, on_error=None):
        if self.pending:
            return
        self.busy(True)
        self.status.set(description)
        results = self.q
        def worker():
            try:
                results.put(("done", done, func()))
            except Exception as e:
                results.put(("error", on_error, str(e)))
        self.worker_thread = threading.Thread(target=worker, daemon=True)
        self.worker_thread.start()

    def report(self, msg):
        self.q.put(("progress", None, msg))

    def poll(self):
        try:
            while True:
                kind, cb, value = self.q.get_nowait()
                if kind == "progress":
                    # Long internal filenames should not make the footer resize.
                    self.status.set("Working on your USB stick. Please keep it connected.")
                else:
                    # The worker has queued its final message. Join before releasing
                    # UI objects or starting another worker; Tk belongs to this thread.
                    if self.worker_thread is not None:
                        self.worker_thread.join()
                        self.worker_thread = None
                    self.busy(False)
                    if kind == "error":
                        if cb:
                            cb(value)
                        else:
                            self.describe()
                            self.show_page(0)
                            self.status.set("Operation stopped. Reconnect the stick if necessary.")
                            messagebox.showerror("DriftOS Setup", value, parent=self.w)
                    else:
                        cb(value)
        except queue.Empty:
            pass
        self.poll_id = self.w.after(80, self.poll)

    def refresh(self, then=None):
        self.invalidate_review()
        self.disks = []
        self.disk_box.configure(values=[])
        self.drive_value.set("")
        def done(disks):
            self.disks = disks
            self.disk_box.configure(values=[f"{d.label}  ({d.root})" for d in disks])
            if len(disks) == 1:
                self.disk_box.current(0)
            self.describe()
            if then:
                then()
        def failed(msg):
            self.describe()
            self.status.set("Could not find USB sticks. Reconnect the stick and choose Find USB.")
            if then:
                then()
        self.work(drives.list_drives, done, "Looking for USB sticks…", failed)

    def selected(self):
        i = self.disk_box.current()
        if i < 0 or i >= len(self.disks):
            raise core.Refused("Choose a FAT32 USB stick first.")
        return self.disks[i]

    def invalidate_review(self):
        self.reviewed = None
        self.update_actions()

    def describe(self):
        self.invalidate_review()
        self.interrupted = False
        try:
            d = self.selected()
            if core.target(d.root, core.META + "/pending.json").exists():
                self.interrupted = True
                desc = "An earlier update was interrupted. Recover it before continuing."
            elif (d.root / "driftos").exists():
                installed = self.installed_version(d)
                version = self.chosen_version()
                if version and core.older(version, installed):
                    desc = (f"DriftOS {installed} is on this stick. The selected {version} is older. "
                            "To stay up to date, keep the stick as it is.")
                else:
                    desc = f"DriftOS {installed or ''}".rstrip() + " detected. Your existing music and settings will stay in place."
            elif (d.root / "hdslaveos-sp16").exists():
                desc = "An older hdslaveOS-SP16 installation was found. Its files are kept."
            else:
                desc = "Ready for a new installation. Your own files will not be erased."
        except Exception:
            desc = "Choose a USB stick." if self.disks else "No compatible stick found. Insert a FAT32 USB stick and choose Find USB."
        self.drive_hint.configure(text=desc)
        self.status.set("Nothing is written until you confirm." if self.disks else "Setup never formats a drive.")
        if self.page == 0:
            self.show_page(0)

    def installed_version(self, d):
        try:
            return core.program_version(core.target(d.root, "driftos"))
        except core.Refused:  # Such as DRIFTOS. The review names the problem.
            return None

    def included_label(self):
        return f"{self.included.version} (included with Setup)" if self.included else ""

    def chosen_version(self):
        """The version of the package or published release that is selected, or an empty string."""
        return self.package.version if self.package else self.version_value.get().removeprefix("v")

    def clear_package(self):
        self.package = None
        if self.included and self.version_value.get() == self.included_label():
            self.use_included("Included with Setup. No internet connection is needed.")
        else:
            self.release_hint.set("Selected official release will be checked before installation.")
        self.describe()

    def use_included(self, hint):
        self.package = self.included
        self.version_value.set(self.included_label())
        self.release_hint.set(hint)

    def get_releases(self):
        self.invalidate_review()
        def check():
            # The included package goes through the same checks as a download. Setup can still go online without it.
            included, problem = self.included, ""
            if included is None:
                try:
                    included = core.included()
                except Exception:
                    problem = "The DriftOS files included with this copy of Setup are damaged. "
            try:
                return included, problem, core.releases(included)
            except Exception:
                return included, problem, None
        def done(result):
            self.included, problem, tags = result
            if tags is None:
                failed(problem)
                return
            self.package = None
            self.version_value.set("")
            self.version_box.configure(values=[self.included_label(), *tags] if self.included else tags)
            # A published copy of the same version replaces a different included one, such as a development build.
            latest = core.latest(tags) if tags else None
            if self.included and (not tags or core.version_key(latest) < core.version_key(self.included.version)):
                self.use_included("Included with Setup, and nothing newer is published.")
            elif tags:
                self.version_value.set(latest)
                self.release_hint.set(problem + "Latest published release selected." + (" This is a preview build." if "-" in latest else ""))
            else:
                self.release_hint.set(problem + "No compatible release found. You can use a downloaded ZIP.")
            self.describe()
        def failed(problem):
            local = self.version_value.get().startswith("Local: ")
            if self.included and not local:
                self.version_box.configure(values=[self.included_label()])
                self.use_included("Could not contact GitHub. Setup will install the included version.")
            else:
                self.release_hint.set(problem + "Could not contact GitHub. Try Refresh or use a downloaded ZIP.")
            self.describe()
            self.status.set("Your USB stick has not been changed.")
        self.work(check, done, "Checking for the latest release…")

    def local_package(self):
        name = filedialog.askopenfilename(title="Select official DriftOS stick ZIP", filetypes=[("ZIP", "*.zip")], parent=self.w)
        if not name:
            return
        checks = filedialog.askopenfilename(title="Select its matching SHA-256 file", filetypes=[("Checksums", "*.sha256")], parent=self.w)
        if not checks:
            return
        self.invalidate_review()
        def done(p):
            self.package = p
            self.version_value.set("Local: " + p.version)
            self.release_hint.set("Local ZIP matches its checksum. Only use files from official releases.")
            self.describe()
        def read():
            with Path(name).open("rb") as z, Path(checks).open("rb") as c:
                return core.Package.read(z.read(core.MAX_BYTES + 1), c.read(100_001), Path(name).name)
        self.work(read, done, "Checking the downloaded package…")

    def review(self):
        self.invalidate_review()
        try:
            d = self.selected()
            tag = self.version_value.get()
            existing = self.package
            replace, boot = self.collision.get(), self.boot.get()
        except Exception as e:
            messagebox.showerror("DriftOS Setup", str(e), parent=self.w)
            return
        def prepare():
            p = existing or core.download(tag)
            drives.confirm(d)
            return p, core.plan(d.root, p, replace, boot)
        def done(result):
            p, plan = result
            self.package = p
            self.result_warning = bool(plan.conflicts or "autoexec.bin" in plan.keep)
            verb = "Update" if (d.root / "driftos").exists() else "Install"
            summary = f"{verb} DriftOS {p.version} on {d.label}"
            notice = "Your projects, samples and settings are not replaced. Changed release files are backed up."
            if self.result_warning:
                notice = "Some existing files need attention. Read the notes below before continuing."
            if plan.downgrade:
                summary = f"Replace DriftOS {plan.installed} with the older {p.version} on {d.label}"
                notice = f"{OLDER} {notice}"
            elif plan.other_build:
                verb = "Replace"
                summary = f"Replace DriftOS {p.version} with another build of it on {d.label}"
                notice = f"{OTHER_BUILD} {notice}"
            self.review_summary.configure(text=summary)
            self.review_notice.configure(text=notice)
            new = sum(c["old"] is None for c in plan.changes)
            removed = sum(c["new"] is None for c in plan.changes)
            text = (f"Destination: {d.root}\n\n{new} new files  ·  {len(plan.changes)-new-removed} replacements  ·  {len(plan.same)} already current\n"
                    f"{len(plan.keep) + len(plan.conflicts) + len(plan.superseded)} existing release paths kept\n")
            if removed:
                text += f"Old files to remove: {removed}. Each has a new name in this release.\n"
            if "autoexec.bin" in plan.keep:
                text += "\nNOTE: The existing boot menu is kept. Check it supports DriftOS before booting.\n"
            if plan.conflicts:
                text += "\nNOTE: Conflicting untracked files are kept. Review these before booting.\n"
            if plan.superseded:
                text += ("\nNOTE: Old files are kept if Setup does not recognize them or their replacement is not "
                         "installed.\n")
            for change in plan.changes:
                if change["new"] is None:
                    text += f"\nBack up & remove: {change['name']} (replaced by {plan.replaced_by[change['name']]})"
                elif change["old"] is not None:
                    text += "\nBack up & replace: " + change["name"]
            for name in plan.keep + plan.conflicts:
                text += "\nKeep: " + name
            for name in plan.superseded:
                text += f"\nKeep: {name} (replaced by {plan.replaced_by[name]})"
            self.display(text)
            if not plan.changes and not self.result_warning:
                self.result_head.configure(text="✓  You’re already up to date")
                self.result_body.configure(text="Your USB stick already contains this release. Nothing needed to be written. Safely eject it before removing it."
                                           + "".join(f"\n\nOld file kept: {name} (replaced by {plan.replaced_by[name]})"
                                                     for name in plan.superseded))
                self.backup_label.configure(text="")
                self.status.set("No changes required.")
                self.show_page(2)
                return
            if not plan.changes:
                self.status.set("No changes planned. Existing conflicts or boot menu kept.")
            else:
                self.reviewed = (d, p, plan)
                self.status.set("Nothing has been written yet.")
            self.apply_btn.configure(text="Install older version" if plan.downgrade else verb + " now")
            self.show_page(1)
        self.work(prepare, done, "Checking the release and your USB stick…")

    def apply(self):
        if self.reviewed is None:
            return
        d, p, plan = self.reviewed
        verb = "Update" if (d.root / "driftos").exists() else "Install"
        question, options = f"{verb} DriftOS {p.version} on {d.label} ({d.root})?", {}
        if plan.downgrade:
            verb, options = "older version", {"icon": "warning", "default": "no"}
            question = f"Replace DriftOS {plan.installed} with the older {p.version} on {d.label} ({d.root})?\n\n{OLDER}"
        elif plan.other_build:
            verb, options = "another build", {"icon": "warning"}
            question = f"Replace DriftOS {p.version} on {d.label} ({d.root}) with another build of it?\n\n{OTHER_BUILD}"
        if messagebox.askyesno("Confirm " + verb, question + "\n\nAll overwritten and removed files are backed up. No folders are replaced.",
                               parent=self.w, **options):
            self.reviewed = None
            self.work(lambda: core.install(d.root, p, plan, self.backup,
                                           lambda: drives.confirm(d), self.report),
                      lambda done: self.complete(plan, done), "Backing up files. Do not unplug your USB stick.")

    def complete(self, plan, done):
        self.status.set("Files verified. " + ("Some old files are still on the stick." if done.kept else
                                              "No further action is needed in Setup."))
        self.result_head.configure(text="✓  Files successfully verified" if not self.result_warning else "Files verified · check existing files")
        self.result_body.configure(text=("Some existing release files or the boot menu were kept. Check compatibility before booting." if self.result_warning else
                                         "1.  Safely eject the USB stick from your computer.\n\n2.  Start your SP-16 without the stick and wait for the stock home screen.\n\n3.  Insert the USB stick and select DriftOS."))
        if done.kept:
            text = "\n\nThese old files changed during the update or could not be removed:\n"
            for name in done.kept:
                text += f"{name} (replaced by {plan.replaced_by[name]})\n"
            text += "The new files are installed. Choose Start over to try again, or delete the old files yourself."
            self.result_body.configure(text=self.result_body.cget("text") + text)
        self.backup_label.configure(text=f"Backup on your computer:\n{done.backup}")
        self.show_page(2)

    def recover(self):
        self.invalidate_review()
        try:
            d = self.selected()
            if not core.target(d.root, core.META + "/pending.json").exists():
                raise core.Refused("No interrupted installation was detected.")
        except Exception as e:
            messagebox.showerror("Recovery", str(e), parent=self.w)
            return
        if messagebox.askyesno("Recovery", "Restore files from before the interrupted update? Changed user files will not be overwritten.", parent=self.w):
            def done(left):
                self.describe()
                self.status.set("Recovery complete. The previous files have been restored."
                                + (" Changed files were kept: " + ", ".join(left) if left else ""))
            self.work(lambda: core.recover(d.root, lambda: drives.confirm(d), self.report), done, "Recovering previous files…")


if __name__ == "__main__":
    if "--offline-test" in sys.argv:
        import offline_test
        sys.exit(offline_test.run(Path(sys.argv[sys.argv.index("--offline-test") + 1])))
    window = tk.Tk()
    if "--smoke-test" in sys.argv:
        window.withdraw()
        App(window, smoke=True)
        window.update_idletasks()
        if sys.platform == "win32":
            drives.list_drives()
        window.destroy()
    else:
        App(window).w.mainloop()
