"""Regression tests for paired edits, version checks and the PR scope filter."""
import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from check_audio_sync import LOCK, SECTIONS, audio_changes, boundaries, review, revision, routing, transfer, verify


class AudioPair(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.source, self.peer = [Path(temp.name).resolve() / app for app in ("os", "mix")]
        for root in self.source, self.peer:
            (root / "src/engine/mod").mkdir(parents=True)
            (root / "src/engine/mod/Lfo.cpp").write_bytes(b"old")
        self.lfo = "src/engine/mod/Lfo.cpp"
        self.new = "src/engine/mod/Pressure.h"
        self.git("init", "-q")
        self.commit()

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid", *args],
                       check=True, cwd=self.source, capture_output=True)

    def commit(self):
        self.git("add", ".")
        self.git("commit", "-qm", "test")

    def test_edits_and_additions_go_both_ways(self):
        (self.source / self.lfo).write_bytes(b"new")
        (self.source / self.new).write_bytes(b"pressure")
        for write in (False, True):
            count = transfer(self.source, self.peer, "HEAD", [self.lfo, self.new], write)
            self.assertEqual(count, 2)
            self.assertEqual((self.peer / self.lfo).read_bytes(), b"new" if write else b"old")
            self.assertEqual((self.peer / self.new).exists(), write)
        self.assertEqual(transfer(self.source, self.peer, "HEAD", [self.lfo, self.new], True), 0)

    def test_no_partial_copy_over_independent_edit(self):
        (self.source / self.lfo).write_bytes(b"new")
        (self.source / self.new).write_bytes(b"pressure")
        (self.peer / self.new).write_bytes(b"local")
        with self.assertRaises(ValueError):
            transfer(self.source, self.peer, "HEAD", [self.lfo, self.new], True)
        self.assertEqual((self.peer / self.lfo).read_bytes(), b"old")
        self.assertEqual((self.peer / self.new).read_bytes(), b"local")

    def test_refuses_deletions_and_symlinks(self):
        (self.source / self.lfo).unlink()
        for linked in (False, True):
            if linked:
                (self.source / self.lfo).symlink_to(self.peer / self.lfo)
            with self.assertRaises(ValueError):
                transfer(self.source, self.peer, "HEAD", [self.lfo], True)
            self.assertEqual((self.peer / self.lfo).read_bytes(), b"old")

    def test_each_build_can_identify_its_audio_offline(self):
        left = {"deck": b"same", "strips": b"16", "sampler": b"only"}
        right = {"deck": b"same", "strips": b"4"}
        left[LOCK] = right[LOCK] = json.dumps(boundaries(left, right)).encode()
        first = revision("DriftOS", left, {})
        self.assertEqual(first, revision("DriftMix", right, {}))
        right["deck"] = b"changed"
        self.assertNotEqual(first, revision("DriftMix", right, {}))
        right["strips"] = b"other"
        with self.assertRaises(ValueError):
            revision("DriftMix", right, {})

    def test_review_is_specific_to_both_versions(self):
        left, right = {"mixer": b"16", "clock": b"internal"}, {"mixer": b"4"}
        accepted = boundaries(left, right)
        self.assertFalse(verify(left, right, accepted))
        right["mixer"] = b"8"
        right["clock"] = b"external"
        left["new"] = b"new"
        self.assertEqual(len(verify(left, right, accepted)), 3)
        with self.assertRaises(ValueError):
            review((), (left, right), accepted, ["new"])

    def test_host_review_cannot_mask_modulation_changes(self):
        left = {path: start + b"\n{\n    process();\n}" for path, start in SECTIONS}
        for path in left:
            right = dict(left)
            right[path] = left[path].replace(b"process", b"other")
            self.assertFalse(verify(left, right, boundaries(left, right)))
            self.assertEqual(len(list(routing(left, right))), 1)

    def test_scope_checks_additions_moves_and_deletions(self):
        (self.source / "readme").write_bytes(b"ok")
        self.commit()
        self.assertFalse(audio_changes(self.source, "HEAD^"))
        (self.source / self.new).write_bytes(b"new")
        self.commit()
        self.assertTrue(audio_changes(self.source, "HEAD^"))
        (self.source / self.new).rename(self.source / "outside")
        self.commit()
        self.assertTrue(audio_changes(self.source, "HEAD^"))
        (self.source / self.lfo).unlink()
        self.commit()
        self.assertTrue(audio_changes(self.source, "HEAD^"))


if __name__ == "__main__":
    unittest.main()
