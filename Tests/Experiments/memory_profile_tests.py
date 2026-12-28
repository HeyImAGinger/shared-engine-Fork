"""Offline checks for memory profile rotation, trends and post-close comparisons."""

import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "Tools" / "Trial"))
from analyze_memory_profile import groups, read_run, report, trend  # noqa: E402


def sample(time, private, stable=30, pending=0, action="none", applied=0):
    return (f"[single-window] memory_sample uptime_s={time} accounts=2 minimized=0 "
            f"private_mb={private} stable_s={stable} pending={pending} closing=0 starting=0 "
            f"action={action} applied={applied} private_ws_mb=-1.00 slot1=1,2,3,4,5,6\n")


class MemoryProfileTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "memory.log"

    def test_latest_run_rotation_and_partial_line(self):
        self.path.with_suffix(".log.old").write_text(
            sample(5, 800) + "[single-window] memory_start interval_s=15\n" + sample(15, 100))
        self.path.write_text(sample(30, 200) + sample(45, 300).rstrip())
        rows = read_run(self.path)
        self.assertEqual([r["private_mb"] for r in rows], [100, 200])
        self.assertNotIn("private_ws_mb", rows[1])
        self.path.write_text("[single-window] memory_start interval_s=15\n")
        self.assertEqual(read_run(self.path), [])

    def test_comparable_samples_and_slope(self):
        self.path.write_text(sample(0, 40, stable=0) + sample(15, 80, pending=1) +
                             "".join(sample(30 + i * 60, 100 + i) for i in range(10)) +
                             sample(630, 400).replace("minimized=0", "minimized=1") +
                             sample(645, 500).replace("accounts=2", "accounts=1"))
        rows = read_run(self.path)
        grouped = groups(rows, 0)
        self.assertEqual(len(grouped), 3)
        self.assertEqual(len(grouped[2, 0]), 10)
        self.assertEqual(trend(grouped[2, 0], "private_mb"), (102, 107, 60))
        self.assertIsNone(trend(groups(rows, 90)[2, 0], "private_mb"))
        self.assertIsNone(trend(rows, "private_ws_mb"))

    def test_close_comparisons_ignore_failed_and_interrupted_cleanups(self):
        text = sample(10, 100, 0, action="close_unload") + sample(40, 100)
        text += sample(50, 100, 0, action="close_unload", applied=1)
        text += sample(65, 100, 0).replace("starting=0", "starting=1") + sample(95, 100)
        for i in range(20):
            t = 100 + i * 100
            text += sample(t, 200, 0, action="close_unload", applied=1)
            text += sample(t + 3, 200, 0, action="trim", applied=1)
            text += sample(t + 33, 99, pending=1)
            text += sample(t + 48, 100 + i) + sample(t + 63, 101 + i)
        self.path.write_text(text)
        summary = report(read_run(self.path), 0)
        self.assertIn("20 retour", summary)
        self.assertIn("+14.7 %", summary)
        self.assertIn("alerte", summary)

    def test_unfinished_unload_is_not_a_plateau(self):
        self.path.write_text(sample(1, 200, 0, action="close_unload", applied=1) +
                             sample(45, 180).replace("pending=0", "pending=0 unloading=1"))
        rows = read_run(self.path)
        self.assertNotIn("retour(s)", report(rows, 0))
        self.assertFalse(groups(rows, 0))

    def test_owner_generation_and_bursts(self):
        first = "".join(sample(i * 15, 150).replace("1,2,3,4,5,6", f"1,{i},3,4,5,6")
                        for i in range(10))
        second = "".join(sample(i * 15, 160).replace("1,2,3,4,5,6", "2,50,3,4,5,6")
                         for i in range(10, 20))
        self.path.write_text(first + second + sample(300, 240).replace("slot1=", "burst=1 probe_us=15 slot1="))
        summary = report(read_run(self.path), 0)
        self.assertIn("slot1.1 (10 points) — tasks +5", summary)
        self.assertIn("slot1.2 (10 points) — tasks +0", summary)
        self.assertIn("p95 15", summary)
        self.assertIn("private_mb +80.0", summary)

    def test_historical_formats_and_unavailable_process(self):
        self.path.write_text("[single-window] perf_heartbeat uptime_s=300 accounts=2 private_mb=100\n"
                             "[single-window] perf_heartbeat uptime_s=600 accounts=2 private_mb=-1\n")
        self.assertEqual(len(read_run(self.path)), 1)
        csv_path = self.path.with_suffix(".csv")
        csv_path.write_text("uptime_s,accounts,private_mb\n300,2,100\n600,2,200\n300,2,123\n")
        self.assertEqual([r["private_mb"] for r in read_run(csv_path)], [123])


if __name__ == "__main__":
    unittest.main()
