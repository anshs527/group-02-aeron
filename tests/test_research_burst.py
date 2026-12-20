from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_burst import exposure


class BurstTest(unittest.TestCase):
    def test_existing_fixture(self):
        result = exposure(200, 5000, 250, 20, 250, 1000)
        self.assertEqual(result["count"], 584)
        self.assertEqual(result["warmupCount"], 146)
        self.assertEqual(result["markersMsFromMeasurementStart"],
                         [[0, 20], [250, 270], [500, 520], [750, 770]])

    def test_clipped_partial_segments(self):
        result = exposure(100, 1000, 10, 3, 2, 10)
        self.assertEqual(result["warmupCount"], 2)
        self.assertEqual(result["count"], 4)
        self.assertEqual(result["markersMsFromMeasurementStart"], [[0, 1], [8, 10]])

    def test_reject_invalid_duration(self):
        with self.assertRaises(ValueError):
            exposure(200, 5000, 250, 250, 250, 1000)
