from pathlib import Path
import sys
import unittest
from unittest.mock import patch
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_campaign import create_plan, execute, pins
from research_manifest import begin, digest, finish


class CampaignTest(unittest.TestCase):
    environment = {
        "classification": "synthetic-test-only",
        "tools": {"taskset": True},
        "cpuTopology": {
            cpu: {"physical_package_id": {"value": "0"}, "core_id": {"value": core}}
            for cpu, core in ((2, "1"), (8, "1"), (10, "2"), (15, "3"))
        },
        "wallBudgetSeconds": 21600,
        "evidenceBudgetBytes": 1024**3,
    }

    def plan(self, **overrides):
        arguments = dict(rates=[500], seeds=[22, 23], candidate=("spin", 64), placement="inherit",
                         warmup=1000, measure=3000, order_seed=1219, wall_budget=500,
                         collection="resources")
        return create_plan(self.environment, **{**arguments, **overrides})

    def test_deterministic_fixed_workload(self):
        plan = self.plan()
        self.assertEqual(plan, self.plan())
        self.assertEqual(len(plan["trials"]), 4)
        for first, second in zip(plan["trials"][::2], plan["trials"][1::2]):
            self.assertEqual(first["spec"], second["spec"])
            self.assertNotEqual(first["label"], second["label"])

    def test_load_cells_interleave_rates_by_seed(self):
        plan = self.plan(rates=[500, 1000, 5000], candidate=None, wall_budget=500)
        for seed, cells in zip((22, 23), (plan["trials"][:3], plan["trials"][3:])):
            self.assertEqual({cell["seed"] for cell in cells}, {seed})
            self.assertEqual({cell["rate"] for cell in cells}, {500, 1000, 5000})

    def test_placement_without_smt_siblings(self):
        self.assertEqual(pins("all", self.environment), {"driver": 2, "exchange": 10, "trader": 15})
        with self.assertRaises(ValueError):
            self.plan(placement="all")
        with self.assertRaises(ValueError):
            self.plan(placement="all", candidate=("yield", 64), collection="minimal")

    def test_topology_pair_freezes_routes_and_settings(self):
        plan = self.plan(candidate=None, compare_transport=True)
        self.assertEqual({row["transport"] for row in plan["trials"]}, {"ipc", "udp-loopback"})
        self.assertTrue(all(row["settings"] == ["yield", 64] for row in plan["trials"]))
        with self.assertRaises(ValueError):
            self.plan(compare_transport=True)

    def test_invalid_budget_and_inputs(self):
        for override in (dict(wall_budget=100), dict(seeds=[22, 22]), dict(measure=0),
                         dict(candidate=("spin", 65)), dict(rates=[500, 500])):
            with self.subTest(override=override), self.assertRaises(ValueError):
                self.plan(**override)

    def test_checkpoints_reserve_disjoint_confirmation(self):
        plan = self.plan(checkpoint_seed=80, drift_percent=20, confirmation_seeds=[81, 82])
        self.assertEqual(plan["confirmationSeeds"], [81, 82])
        trial_rows = plan["trials"]
        self.assertEqual([row["label"] for row in trial_rows[::3]], ["checkpoint"] * 3)
        self.assertEqual(len({row["spec"] for row in trial_rows[::3]}), 1)
        with self.assertRaisesRegex(ValueError, "disjoint"):
            self.plan(confirmation_seeds=[22])

    def test_checkpoint_drift_halts_execution_and_resume(self):
        plan = self.plan(checkpoint_seed=80, drift_percent=20, wall_budget=500)
        calls = []

        def mock_run(output, cell, build, plan, recovery):
            calls.append(cell["cell"])
            root = output / (cell["cell"] + "-1")
            row = begin(root, dict(cell, campaignPlanSha256=digest(output / "plan.json")))
            (root / "fixture").write_text("test")
            p99 = 151 if cell["cell"].endswith("checkpoint-1") else 100
            finish(root, row, "complete", outcome={"scheduledResponseP99Ns": p99})
            return True

        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            with patch("research_campaign.run_record", side_effect=mock_run):
                self.assertEqual(execute(output, plan, output, False), 3)
                self.assertEqual(len(calls), 4)
                self.assertEqual(execute(output, plan, output, True), 3)
                self.assertEqual(len(calls), 4)
            self.assertIn('"observedP99Ns": 151', (output / "campaign-drift.json").read_text())
