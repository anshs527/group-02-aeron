from pathlib import Path
import sys
import tempfile
from unittest.mock import patch
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_resources import host_environment, host_interval, interval, loopback_counters, process, scheduler_migrations


class ResourceTest(unittest.TestCase):
    def test_process_identity_and_reset(self):
        before = dict(pid=3, startTicks=1, cpuTicks=10, voluntarySwitches=5, involuntarySwitches=2)
        after = dict(before, cpuTicks=60, voluntarySwitches=6)
        self.assertEqual(interval(before, after, 10**9, 100)["cpuCores"], 0.5)
        self.assertIn("unavailable", interval(before, after, 0, 100))
        self.assertIn("unavailable", interval(before, dict(after, startTicks=2), 10**9, 100))
        self.assertIn("unavailable", interval(before, dict(after, cpuTicks=9), 10**9, 100))

    def test_host_environment_handles_unavailable_sensors(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / "pressure/memory"
            path.parent.mkdir()
            path.write_text("some avg10=0.00 total=17\nfull avg10=0.00 total=9\n")
            observed = host_environment(2, root, root)
            self.assertEqual(observed["memoryPressureTotalUs"]["value"], {"some": 17, "full": 9})
            self.assertIsNone(observed["thermalZone0MilliC"]["value"])
            thermal = root / "class/thermal/thermal_zone0/temp"
            thermal.parent.mkdir(parents=True)
            thermal.write_text("-273200\n")
            self.assertIsNone(host_environment(2, root, root)["thermalZone0MilliC"]["value"])
            with patch.object(Path, "read_text", side_effect=PermissionError):
                unreadable = host_environment(2, root, root)
            self.assertIsNone(unreadable["memoryPressureTotalUs"]["value"])
            self.assertIn("reason", unreadable["observedCpuFrequencyKHz"])

    def test_vanished_process_and_host_reset(self):
        with tempfile.TemporaryDirectory() as directory:
            self.assertIn("unavailable", process(5, Path(directory)))
        previous = {"aggregateCpuTicks": [1] * 8}
        self.assertIn("unavailable", host_interval(previous, {"aggregateCpuTicks": [0] * 8}))

    def test_scheduler_migration_counter_is_optional(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "sched"
            self.assertIsNone(scheduler_migrations(path)["value"])
            path.write_text("se.nr_migrations : 7\n")
            self.assertEqual(scheduler_migrations(path), {"value": 7})

    def test_loopback_counter_missing_is_not_zero(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            stats = root / "class/net/lo/statistics"
            stats.mkdir(parents=True)
            (stats / "rx_bytes").write_text("87\n")
            observed = loopback_counters(root)["counters"]
            self.assertEqual(observed["rx_bytes"], 87)
            self.assertIsNone(observed["tx_bytes"])
