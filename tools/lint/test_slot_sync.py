"""Regression checks for the effect slot comparison. No network or second checkout needed."""
import subprocess
import tempfile
import unittest
from pathlib import Path

from check_slot_sync import REQUIRED, differences, slot_changes, snapshot


class SlotChangeScope(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.git("init", "-q")
        self.edit("src/fx/effects/Example.cpp")
        self.commit()

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, stderr=subprocess.PIPE)

    def edit(self, path):
        file = self.root / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(path)

    def commit(self):
        self.git("add", "-A")
        self.git("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                 "commit", "--no-gpg-sign", "-qm", "Test")

    def test_unrelated_merge(self):
        self.edit("docs/guide.md")
        self.edit("src/gui/Window.cpp")
        self.commit()
        self.assertFalse(slot_changes(self.root, "HEAD^"))

    def test_shared_paths(self):
        for path in ("src/fx/New.cpp", "src/dsp/Filter.h", "src/base/simd/Vec.h",
                     "tests/unit/fx/test.cpp", "tests/bench/bench_fx.cpp", ".github/workflows/slot-sync.yml"):
            with self.subTest(path=path):
                self.edit(path)
                self.commit()
                self.assertTrue(slot_changes(self.root, "HEAD^"))

    def test_move_out_of_scope_followed_by_unrelated_edit(self):
        (self.root / "src/fx/effects/Example.cpp").rename(self.root / "old.cpp")
        self.commit()
        self.edit("README.md")
        self.commit()
        self.assertTrue(slot_changes(self.root, "HEAD^^"))

    def test_missing_base_fails_closed(self):
        with self.assertRaises(subprocess.CalledProcessError):
            slot_changes(self.root, "missing-base")


class SlotSync(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.os = Path(temp.name).resolve() / "DriftOS"
        self.mix = self.os.parent / "DriftMix"
        for root, source, count, label in ((self.os, "kTracks", 16, "TRACK"), (self.mix, "kDecks", 4, "DECK")):
            for path in REQUIRED | {"tests/unit/fx/test.cpp", "src/fx/effects/Test.cpp", "src/dsp/Test.h",
                                    "src/dsp/Test.cpp", "src/base/simd/Vec.h"}:
                file = root / path
                file.parent.mkdir(parents=True, exist_ok=True)
                file.touch()
            (root / "src/base/Limits.h").write_text(
                "kTracks = 16; kEngineRate = 44100; kBlockFrames = 64; kKnobs = 6; kEffectPage = 12;\n"
                "kEffectKnobs = 42; kEffectTelemetry = 8; kInsertsPerTrack = 6;\n"
                + ("kDecks = 4;\n" if root == self.mix else ""))
            (root / "src/fx/effects/Test.cpp").write_text('#include "dsp/Test.h"\n')
            (root / "src/dsp/Test.cpp").write_text('#include "base/simd/Vec.h"\n')
            (root / "src/fx/effects/Ducker.cpp").write_text(
                f"value > base::{source} - 1 ? base::{source} - 1 : value\n")
            labels = ", ".join(f'"{label} {i}"' for i in range(1, count + 1))
            (root / "src/fx/knobs/ducker.cpp").write_text("kTrackLabels[] = {" + labels + "};\n")

    def compare(self):
        return list(differences(snapshot(self.os, "DriftOS"), snapshot(self.mix, "DriftMix")))

    def test_paired_change_and_app_specific_sources(self):
        self.assertEqual(self.compare(), [])
        for root in (self.os, self.mix):
            with (root / "src/fx/effects/Ducker.cpp").open("a") as file:
                file.write("new_kernel();\n")
        self.assertEqual(self.compare(), [])

    def test_one_sided_changes(self):
        for path in ("src/fx/effects/Test.cpp", "src/fx/effects/Ducker.cpp", "src/dsp/Test.cpp",
                     "src/base/simd/Vec.h", "src/dsp/kernels/strip_kernels.h", "tests/unit/fx/test.cpp",
                     "tests/bench/bench_fx.cpp", "tools/lint/check_slot_sync.py"):
            with self.subTest(path=path):
                file = self.mix / path
                original = file.read_bytes()
                file.write_bytes(original + b"new_kernel();\n")
                self.assertEqual(self.compare(), [f"Different: {path}"])
                file.write_bytes(original)

    def test_added_and_deleted_files(self):
        (self.os / "src/fx/effects/New.cpp").touch()
        (self.os / "src/base/simd/Vec.h").unlink()
        with self.assertRaisesRegex(ValueError, "DriftOS.*Vec.h"):
            self.compare()
        (self.os / "src/base/simd/Vec.h").touch()
        (self.mix / "src/dsp/kernels/new.h").touch()
        self.assertEqual(self.compare(), ["Only in DriftMix: src/dsp/kernels/new.h",
                                          "Only in DriftOS: src/fx/effects/New.cpp"])

    def test_dimensions(self):
        limits = self.os / "src/base/Limits.h"
        limits.write_text(limits.read_text().replace("64", "128"))
        self.assertEqual(self.compare(), ["Different: src/base/Limits.h"])

    def test_wrong_source_label(self):
        labels = self.mix / "src/fx/knobs/ducker.cpp"
        labels.write_text(labels.read_text().replace("DECK 4", "DECK 3"))
        with self.assertRaisesRegex(ValueError, "DriftMix.*ordered DECK labels"):
            self.compare()

    def test_wrong_source_range_is_not_an_exception(self):
        path = "src/fx/effects/Ducker.cpp"
        (self.mix / path).write_bytes((self.os / path).read_bytes())
        with self.assertRaisesRegex(ValueError, "DriftMix.*kDecks"):
            self.compare()


if __name__ == "__main__":
    unittest.main()
