import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from experiment import BASELINE, LATENCY_KEYS, SEEDS
from experiment_search import CONFIRM_SEEDS, GRID, search


class SearchTest(unittest.TestCase):
    def test_exhausted_budget_records_failed_trial(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            execute = Mock(return_value={"error": "insufficient throughput"})
            report = search(root, root, 1, execute)
            execute.assert_called_once_with(root, root / "candidate-1", GRID[0], SEEDS)
            self.assertEqual(report["selected"], BASELINE)
            self.assertEqual(report["remaining_grid"], GRID[1:])
            self.assertEqual(report["evaluated"][0]["decision"], "insufficient throughput")

    def test_rejected_confirmation_keeps_default(self):
        good = {"improved": True, "samples": {LATENCY_KEYS[0]: {"candidate": [10, 12, 11]}}}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            execute = Mock(side_effect=[good, {"improved": False}])
            report = search(root, root, 1, execute)
            self.assertEqual(report["selected"], BASELINE)
            self.assertEqual(execute.call_args.args[-1], CONFIRM_SEEDS)
            self.assertEqual(report["confirmation"]["result"], "latency improvement gate failed")

    def test_selects_best_passing_candidate_after_confirmation(self):
        def passing(latency):
            return {"improved": True,
                    "samples": {LATENCY_KEYS[0]: {"candidate": [latency] * 3}}}

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            execute = Mock(side_effect=[passing(20), passing(10), passing(11)])
            report = search(root, root, 2, execute)
            self.assertEqual(report["selected"], GRID[1])
            self.assertEqual(execute.call_args.args[-2:], (GRID[1], CONFIRM_SEEDS))

    def test_budget_is_bounded(self):
        with self.assertRaisesRegex(ValueError, "budget"):
            search(None, None, len(GRID) + 1)


if __name__ == "__main__":
    unittest.main()
