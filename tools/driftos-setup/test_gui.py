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
from test_setup import package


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
        self.window.geometry('760x550')
        self.window.update()
        def visible(widget):
            self.assertTrue(widget.winfo_ismapped())
            self.assertGreater(widget.winfo_height(), 10)
            self.assertLessEqual(widget.winfo_rooty() + widget.winfo_height(), self.window.winfo_rooty() + self.window.winfo_height())
        for widget in (self.app.disk_box, self.app.version_box, self.app.install_btn, self.app.advanced_btn, self.app.local_btn):
            visible(widget)
        dialog = self.app.toggle_advanced()
        self.window.update()
        self.assertTrue(dialog.winfo_ismapped())
        dialog.destroy()
        self.ready()
        for widget in (self.app.preview, self.app.apply_btn, self.app.back_btn):
            visible(widget)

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
