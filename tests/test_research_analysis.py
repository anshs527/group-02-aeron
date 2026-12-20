"""Synthetic-test-only analysis coverage."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_analysis import summarize
from research_figures import accounting_chart, chart


class AnalysisTest(unittest.TestCase):
    def row(self, label, value):
        return {"campaign": "synthetic-test-only", "rate": 500, "label": label, "seed": 22,
                "state": "complete", "scope": "synthetic-test-only", "evidence": label,
                "pairedCondition": True, "responses": 500, "rejected": 10, "planDigest": "123", "achievedAnswerRate": 500,
                **{f"response_{key}_ns": value for key in ("p50", "p95", "p99", "p999")},
                "service_p99_ns": 5, "sendLag_p99_ns": 1}

    def test_paired_delta_and_missing_run(self):
        baseline, candidate = self.row("baseline", 20), self.row("candidate", 15)
        summary = summarize([baseline, candidate, {"state": "failed"}])
        self.assertEqual(summary["pairs"][0]["deltaNs"], -5)
        self.assertEqual(summary["pairs"][0]["deltaFraction"], -0.25)
        self.assertEqual(summary["exclusions"], {"failed": 1})
        self.assertEqual(summarize([baseline])["cellsWithoutBothLabels"], 1)
        self.assertIsNone(summarize([dict(baseline, response_p99_ns=0), candidate])
                          ["pairs"][0]["deltaFraction"])
        with self.assertRaises(ValueError):
            summarize([baseline, dict(candidate, planDigest="124")])

    def test_no_observations_from_missing_trials(self):
        summary = summarize([{"state": "not-run"}])
        self.assertEqual(summary["conditions"], [])
        self.assertEqual(summary["pairs"], [])

    def test_svg_escapes_labels_and_retains_replicates(self):
        svg = chart("synthetic-test-only", "offered", "p99 < ns",
                    [(500, 8, "baseline"), (500, 8, "baseline")])
        self.assertIn("p99 &lt; ns", svg)
        self.assertEqual(svg.count("<title>baseline (500, 8)</title>"), 2)

    def test_accounting_figure_does_not_turn_missing_counters_into_zeros(self):
        rows = [
            {"rate": 500, "label": "baseline", "state": "complete",
             "responses": 500, "sendFailed": 0, "unsent": 0, "timedOut": 0},
            {"rate": 500, "label": "candidate", "state": "not-run"},
        ]
        svg = accounting_chart("synthetic-test-only", "synthetic-test-only", rows)
        self.assertIn('x="680" y="113">0</text>', svg)
        self.assertIn('x="680" y="140">—</text>', svg)
        self.assertIn('x="486" y="140">1</text>', svg)
