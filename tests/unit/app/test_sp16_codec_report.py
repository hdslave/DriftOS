#!/usr/bin/env python3
"""Check the log reader against appended, incomplete and older audio runs."""
import contextlib
import io
from pathlib import Path
import runpy
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
report = runpy.run_path(str(ROOT / "tests/bench/bench_sp16_codec.py"))["report"]
LAUNCH = "INFO app: DriftOS 0.0.3 on Linux: imx6\n"
START = "INFO audio: Internal (MAIN, PHONES): 44100 Hz, 64 frames x 2, in 4 out 12\n"
READY = "INFO audio: period ready to write: n=21 p99_us=20 p999_us=30 max_us=42\n"
QUEUE = ("INFO audio: MAIN queue: buffer_frames=128 samples=20 min_frames=0 empty=1 near_empty=2 "
         "query_errors=4 start_frames=128 starts=1\n")
STOP = "INFO audio: stopped after 21 periods, 0 xruns\n"
HELPER = "INFO dsp: helper active (alternating): forks=6 rendered_tracks=4 reclaimed_tracks=2 sleeps=1 idle_wakes=0\n"


class CodecReportTests(unittest.TestCase):
    def summary(self, data, all_runs=False):
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "audio.log"
            path.write_text(data)
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                report(path, all_runs)
            return output.getvalue()

    def test_mixed_launches_and_helper_after_stop(self):
        baseline = START + "INFO audio: diagnostic render: engine, helper off\n" + READY + QUEUE + STOP
        trial = START + "INFO audio: diagnostic render: engine, helper started\n" + READY + QUEUE + STOP + HELPER
        log = LAUNCH + baseline + LAUNCH + trial + LAUNCH + START
        last = self.summary(log)
        self.assertIn("rendered_tracks=4", last)
        self.assertNotIn("helper off", last)
        all_runs = self.summary(log, True)
        self.assertEqual(all_runs.count("helper active (alternating)"), 1)
        self.assertEqual(all_runs.count("15.00% of successful probes"), 2)
        self.assertIn("helper off", all_runs)
        self.assertNotIn("(run 3)", all_runs)

    def test_missing_logs_do_not_imply_single_core_or_queue_health(self):
        old_queue = QUEUE.replace("samples=20", "samples=0").replace("empty=1 near_empty=2", "empty=0 near_empty=0")
        text = self.summary(START + READY + old_queue + STOP + LAUNCH + HELPER)
        self.assertIn("Helper mode unreported", text)
        self.assertIn("no successful probes", text)
        self.assertNotIn("alternating", text)

    def test_mixed_diagnostics_and_devices(self):
        desktop = START.replace("Internal (MAIN, PHONES)", "Desktop")
        log = START + STOP + START + READY + QUEUE + STOP + desktop + READY + QUEUE + STOP
        self.assertIn("(run 1): completed run needs audio_diagnostics=1", self.summary(log, True))
        with self.assertRaisesRegex(ValueError, "needs audio_diagnostics"):
            self.summary(START + STOP)
        with self.assertRaisesRegex(ValueError, "no completed internal-audio run"):
            self.summary(desktop + READY + QUEUE + STOP)


if __name__ == "__main__":
    unittest.main()
