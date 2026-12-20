import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from session_sample import interval, positions


class SampleTest(unittest.TestCase):
    def test_positions_ignore_system_and_ipc_counters(self):
        output = ("system\t1\t1\t0\n"
                  "4\t2\t8\t10\t11\t64\taeron:ipc\n"
                  "2\t3\t8\t10\t11\t96\taeron:udp?endpoint=127.0.0.1:12345\n")
        with patch.object(Path, "read_text", return_value="/tmp/aeron"), \
             patch("session_sample.subprocess.check_output", return_value=output):
            self.assertEqual(positions(Path("/tmp/metrics")), [
                dict(kind=2, counter=3, registration="8", session="10", stream=11,
                     position=96, endpoint="127.0.0.1:12345"),
            ])

    def test_rates_and_reset(self):
        before = dict(cpu=[0] * 8, network=dict(rx_bytes=300), counters=dict(sent=2), monotonic=3)
        after = dict(cpu=[2, 0, 0, 7, 0, 0, 0, 1], network=dict(rx_bytes=100),
                     counters=dict(sent=6), monotonic=5)
        self.assertEqual(interval(None, before), {})
        self.assertEqual(interval(before, before), {})
        self.assertEqual(interval(before, after),
                         dict(cpuPct=30, stealPct=10, sentPerSecond=2))
        self.assertEqual(interval(after, before), {})


if __name__ == "__main__":
    unittest.main()
