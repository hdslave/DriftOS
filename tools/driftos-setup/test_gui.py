"""Exercise the real Tk entry points with an isolated fake USB volume."""
from pathlib import Path
import gc
import tempfile
import time
import tkinter as tk
import unittest
from unittest.mock import patch

import drives
import setup_core as core
from setup_app import App
from test_setup import NEW, NEW_DOCS, OLD, OLD_DOCS, package, renamed, undeletable


class GuiTests(unittest.TestCase):
    def setUp(self):
        gc.collect()  # Collect previous Tk interpreter objects on the main thread.
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / 'stick'
        self.root.mkdir()
        self.saved = self.root / 'Projects' / 'song.prj'
        self.saved.parent.mkdir()
        self.saved.write_bytes(b'precious project')
        self.d = drives.Drive(self.root, 'fixture', 'TEST USB')
        self.p = package()
        self.window = tk.Tk()
        self.app = App(self.window, smoke=True)
        self.app.backup = Path(self.tmp.name) / 'backup'
        self.window.update()
        self.patches = [patch('drives.list_drives', return_value=[self.d]),
                        patch('setup_core.download', return_value=self.p),
                        patch('setup_core.releases', return_value=['v0.0.6-alpha']),
                        patch('setup_app.messagebox.askyesno', return_value=True),
                        patch('setup_app.messagebox.showerror')]
        for p in self.patches:
            p.start()

    def tearDown(self):
        if self.app.pending:
            self.wait_for_work()
        self.app.close()
        for p in reversed(self.patches):
            p.stop()
        self.tmp.cleanup()
        self.patches.clear()
        self.app = None
        self.window = None
        gc.collect()

    def wait_for_work(self):
        stop = time.monotonic() + 10
        while self.app.pending and time.monotonic() < stop:
            self.window.update()
            time.sleep(.02)
        self.assertFalse(self.app.pending, 'worker timed out')
        self.window.update()

    def ready(self):
        self.app.refresh_btn.invoke()
        self.wait_for_work()
        self.app.online_btn.invoke()
        self.wait_for_work()
        self.app.install_btn.invoke()
        self.wait_for_work()
        self.assertIsNotNone(self.app.reviewed)
        self.assertEqual(str(self.app.apply_btn.cget('state')), 'normal')
        self.assertFalse((self.root / 'driftos').exists())

    def test_review_confirm_install_and_noop(self):
        self.ready()
        self.app.apply_btn.invoke()
        self.wait_for_work()
        self.assertEqual(self.saved.read_bytes(), b'precious project')
        self.assertEqual((self.root / 'driftos').read_bytes(), self.p.files['driftos'])
        self.assertIn('verified', self.app.status.get())
        self.app.again_btn.invoke()
        self.app.install_btn.invoke()
        self.wait_for_work()
        self.assertIsNone(self.app.reviewed)
        self.assertEqual(str(self.app.apply_btn.cget('state')), 'disabled')
        self.assertIn('No changes required', self.app.status.get())

    def test_review_names_the_old_files_it_removes_and_keeps(self):
        for name, content in ((OLD, b'released 1'), (OLD_DOCS[1], b'my notes')):
            (self.root / name).parent.mkdir(parents=True)
            (self.root / name).write_bytes(content)
        self.p = renamed()
        with patch('setup_core.download', return_value=self.p):
            self.ready()
        text = self.app.preview.get('1.0', 'end')
        self.assertIn('Old files to remove: 1', text)
        self.assertIn(f'Back up & remove: {OLD} (replaced by {NEW})', text)
        self.assertIn(f'Keep: {OLD_DOCS[1]} (replaced by {NEW_DOCS[1]})', text)
        self.assertIn('kept if Setup does not recognize them or their replacement is not installed', text)
        self.assertTrue((self.root / OLD).exists())
        self.app.apply_btn.invoke()
        self.wait_for_work()
        self.assertFalse((self.root / OLD).exists())
        self.assertEqual((self.root / OLD_DOCS[1]).read_bytes(), b'my notes')
        self.app.again_btn.invoke()
        self.app.install_btn.invoke()
        self.wait_for_work()
        self.assertIn('No changes required', self.app.status.get())
        self.assertIn(f'Old file kept: {OLD_DOCS[1]}', self.app.result_body.cget('text'))

    def test_result_names_the_old_files_that_could_not_be_removed(self):
        for name, content in ((OLD, b'released 1'), (OLD_DOCS[1], b'readme')):
            (self.root / name).parent.mkdir(parents=True)
            (self.root / name).write_bytes(content)
        self.p = renamed()
        with patch('setup_core.download', return_value=self.p):
            self.ready()
        with undeletable(self.root / OLD):
            self.app.apply_btn.invoke()
            self.wait_for_work()
        self.assertEqual((self.app.page, self.app.interrupted), (2, False))
        self.assertIn('Files verified. Some old files are still on the stick.', self.app.status.get())
        body = self.app.result_body.cget('text')
        self.assertIn('Safely eject', body)
        self.assertIn(f'could not be removed:\n{OLD} (replaced by {NEW})\nThe new files are installed.', body)
        self.assertNotIn(OLD_DOCS[1], body)
        self.assertEqual((self.root / OLD).read_bytes(), b'released 1')
        self.assertFalse((self.root / OLD_DOCS[1]).exists())
        # The next review offers the file again.
        self.app.again_btn.invoke()
        self.app.install_btn.invoke()
        self.wait_for_work()
        self.assertIn(f'Back up & remove: {OLD}', self.app.preview.get('1.0', 'end'))
        self.app.apply_btn.invoke()
        self.wait_for_work()
        self.assertFalse((self.root / OLD).exists())
        self.assertIn('No further action', self.app.status.get())
        self.assertNotIn(OLD, self.app.result_body.cget('text'))

    def test_recovery_names_an_old_file_that_somebody_changed(self):
        (self.root / OLD).parent.mkdir()
        (self.root / OLD).write_bytes(b'released 1')
        self.p = renamed()
        with patch('setup_core.download', return_value=self.p):
            self.ready()
        with patch('setup_core.remove_old_file', side_effect=core.Refused('drive removed')):
            self.app.apply_btn.invoke()
            self.wait_for_work()
        self.assertTrue(self.app.interrupted)
        (self.root / OLD).write_bytes(b'edited just now')
        self.app.recover_btn.invoke()
        self.wait_for_work()
        self.assertIn(f'Recovery complete. The previous files have been restored. Changed files were kept: {OLD}',
                      self.app.status.get())
        self.assertEqual((self.root / OLD).read_bytes(), b'edited just now')
        self.assertFalse((self.root / NEW).exists())

    def test_refresh_invalidates_review_and_errors_clear_selection(self):
        self.ready()
        self.app.back_btn.invoke()
        with patch('drives.list_drives', side_effect=OSError('disconnected')):
            self.app.refresh_btn.invoke()
            self.wait_for_work()
        self.assertIsNone(self.app.reviewed)
        self.assertEqual(self.app.disks, [])
        self.assertEqual(str(self.app.apply_btn.cget('state')), 'disabled')

    def test_cancel_confirmation_does_not_write(self):
        self.ready()
        with patch('setup_app.messagebox.askyesno', return_value=False):
            self.app.apply_btn.invoke()
        self.assertFalse((self.root / 'driftos').exists())
        self.assertEqual(self.saved.read_bytes(), b'precious project')

    def test_interrupted_install_recovery(self):
        self.ready()
        original = core.install
        def interrupted(root, p, plan, backup, check, progress):
            def stop(msg):
                if 'driftos-data/' in msg:
                    raise OSError('simulated loss of connection')
            return original(root, p, plan, backup, check, stop)
        with patch('setup_core.install', side_effect=interrupted):
            self.app.apply_btn.invoke()
            self.wait_for_work()
        self.assertTrue((self.root / core.META / 'pending.json').exists())
        self.app.recover_btn.invoke()
        self.wait_for_work()
        self.assertFalse((self.root / 'driftos').exists())
        self.assertEqual(self.saved.read_bytes(), b'precious project')
        self.assertIn('Recovery complete', self.app.status.get())

    def test_layout_at_minimum_size(self):
        def resize_to_minimum():
            self.window.update()
            width, height = self.window.minsize()
            self.window.geometry(f"{width}x{height}")
            self.window.update()
            self.assertGreaterEqual(self.window.winfo_width(), width)
            self.assertGreaterEqual(self.window.winfo_height(), height)

        def visible(name):
            widget = getattr(self.app, name)
            self.assertTrue(widget.winfo_ismapped(), f"{name} is not mapped")
            self.assertGreater(widget.winfo_height(), 10, f"{name} is too short")
            self.assertGreater(widget.winfo_width(), 10, f"{name} is too narrow")
            self.assertGreaterEqual(widget.winfo_rooty(), self.window.winfo_rooty(), name)
            self.assertGreaterEqual(widget.winfo_rootx(), self.window.winfo_rootx(), name)
            self.assertLessEqual(widget.winfo_rooty() + widget.winfo_height(), self.window.winfo_rooty() + self.window.winfo_height(), name)
            self.assertLessEqual(widget.winfo_rootx() + widget.winfo_width(), self.window.winfo_rootx() + self.window.winfo_width(), name)

        resize_to_minimum()
        for name in ("disk_box", "version_box", "install_btn", "advanced_btn", "local_btn", "refresh_btn", "online_btn"):
            visible(name)
        dialog = self.app.toggle_advanced()
        self.window.update()
        self.assertTrue(dialog.winfo_ismapped())
        dialog.destroy()
        self.ready()
        resize_to_minimum()
        for name in ("preview", "apply_btn", "back_btn"):
            visible(name)
        self.assertFalse(self.app.disk_box.winfo_ismapped())
        self.app.apply_btn.invoke()
        self.wait_for_work()
        resize_to_minimum()
        for name in ("result_head", "result_body", "finish_btn", "again_btn"):
            visible(name)

    def test_layout_adapts_to_larger_font_metrics(self):
        from tkinter import ttk
        self.window.update()
        _, old_height = self.window.minsize()
        ttk.Style(self.window).configure("PaperHint.TLabel", font=("TkDefaultFont", 20))
        self.app.drive_hint.configure(text="Choose the USB stick you use for the SP-16. Keep a separate backup of your library.")
        self.app.release_hint.set("The release server could not be reached. Try refreshing or select a downloaded ZIP to continue offline.")
        self.window.update()
        width, height = self.window.minsize()
        self.assertGreater(height, old_height)
        self.window.geometry(f"{width}x{height}")
        self.window.update()
        for widget in (self.app.disk_box, self.app.version_box, self.app.local_btn, self.app.install_btn):
            self.assertTrue(widget.winfo_ismapped(), str(widget))
            self.assertGreater(widget.winfo_height(), 10, str(widget))
            self.assertLessEqual(widget.winfo_rooty() + widget.winfo_height(), self.window.winfo_rooty() + self.window.winfo_height(), str(widget))

    def test_empty_drive_and_network_failure(self):
        with patch('drives.list_drives', return_value=[]):
            self.app.refresh_btn.invoke()
            self.wait_for_work()
        self.assertEqual(str(self.app.install_btn.cget('state')), 'disabled')
        self.assertIn('No compatible stick', self.app.drive_hint.cget('text'))
        with patch('setup_core.releases', side_effect=OSError('offline')):
            self.app.online_btn.invoke()
            self.wait_for_work()
        self.assertIn('Could not contact GitHub', self.app.release_hint.get())
        self.assertFalse((self.root / 'driftos').exists())

    def test_multiple_drives_require_selection(self):
        other = drives.Drive(self.root / 'other', 'fixture2', 'OTHER USB')
        with patch('drives.list_drives', return_value=[self.d, other]):
            self.app.refresh_btn.invoke()
            self.wait_for_work()
        self.app.online_btn.invoke()
        self.wait_for_work()
        self.assertEqual(str(self.app.install_btn.cget('state')), 'disabled')
        self.app.disk_box.current(0)
        self.app.disk_box.event_generate('<<ComboboxSelected>>')
        self.window.update()
        self.assertEqual(str(self.app.install_btn.cget('state')), 'normal')
        self.assertFalse((self.root / 'driftos').exists())


if __name__ == '__main__':
    unittest.main()
