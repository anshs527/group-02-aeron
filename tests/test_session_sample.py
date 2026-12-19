import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from session_sample import interval


class SampleTest(unittest.TestCase):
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
