import sys
from pathlib import Path
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_recovery import recovery


class RecoveryTest(unittest.TestCase):
    @staticmethod
    def row(ms, offered, sent, answered):
        return (ms * 1_000_000, offered, sent, answered, sent - answered, 0, 0, 0, 0)

    def test_measured_recovery_requires_two_samples(self):
        rows = [self.row(1, 8, 7, 4), self.row(2, 8, 8, 8), self.row(3, 8, 8, 8)]
        self.assertEqual(recovery(rows, 0, 2_000_000, 4_000_000, 0)["recoveryNs"], 1_000_000)
        self.assertEqual(recovery(rows[:-1], 0, 2_000_000, 4_000_000, 0)["status"], "censored")

    def test_sparse_no_excursion_is_unavailable(self):
        self.assertEqual(recovery([self.row(1, 8, 8, 8)], 0, 20_000_000, 30_000_000, 0)
                         ["status"], "unavailable")
