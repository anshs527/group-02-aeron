import json
import re
import sys
import tempfile
import unittest
from fractions import Fraction
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.dont_write_bytecode = True
from optimizer import diagnosis
from optimizer import rules
from optimizer import experiment
from optimizer.experiment import ALLOWED, BASELINE, DEFAULT_EXPECTED, expectations


def control():
    return {"latency.service.all.p50": 2000, "latency.service.all.p99": 10000}


def case(**changes):
    data = {
        "latency.service.all.p50": 2000, "latency.service.all.p99": 10000,
        "latency.sendLag.p99": 5000, "measurement.sent": 2000,
        "measurement.lateSends": 0, "measurement.sendFailed": 0, "measurement.unsent": 0,
        "measurement.timedOut": 0, "offeredRate": 500, "achievedAnswerRate": 500,
        "spec.lateThresholdUs": 1000, "client.idle": "yield", "client.drainCap": 64,
        "counter.backpressure.workload_trader": 0, "counter.backpressure.local_exchange": 0,
    }
    data.update(changes)
    return data


T = rules.THRESHOLDS
BLOCKED = {"latency.service.all.p50": int(T["bp.serviceP50Ratio"] * 2000),
           "counter.backpressure.workload_trader": 1}
LATE = {"measurement.lateSends": int(T["gen.lateSendFraction"] * 2000),
        "latency.sendLag.p99": T["gen.sendLagP99LateThresholds"] * 1_000_000}
STARVED = {"client.drainCap": T["drain.maxDrainCap"],
           "latency.service.all.p99": int(T["drain.serviceP99Ratio"] * 10000),
           "counter.backpressure.local_exchange": 1}


def classify(data, spin=None):
    return rules.classify(data, control(), spin or control())


class AllowlistTest(unittest.TestCase):
    def test_trader_parser_enforces_the_same_values(self):
        source = (ROOT / "cpp/tools/local_trading/options.hpp").read_text()
        idle = re.search(r'value != "(\w+)" && value != "(\w+)"', source).groups()
        self.assertEqual(set(idle), set(ALLOWED["idle"]))
        low, high = re.search(r"drain_cap < (\d+) \|\| result\.drain_cap > (\d+)",
                              source).groups()
        self.assertEqual((int(low), int(high)), ALLOWED["drainCap"])

    def test_runner_argparse_unchanged(self):
        def parse(argv):
            with mock.patch.object(sys, "argv", ["experiment.py", "--output", "o", "--dry-run",
                                                 *argv]):
                with mock.patch("builtins.print"):
                    return experiment.main()
        self.assertEqual(parse(["--idle-strategy", "spin", "--drain-cap", "1"]), 0)
        self.assertEqual(parse(["--idle-strategy", "yield", "--drain-cap", "64"]), 0)
        for bad in (["--idle-strategy", "wait", "--drain-cap", "1"],
                    ["--idle-strategy", "spin", "--drain-cap", "0"],
                    ["--idle-strategy", "spin", "--drain-cap", "65"]):
            with mock.patch("sys.stderr"), self.assertRaises(SystemExit):
                parse(bad)

    def test_proposal_validation(self):
        self.assertEqual(diagnosis.validate_proposal(("yield", 1), ("yield", 64)), ("yield", 64))
        for bad, message in ((("wait", 64), "idle"), (("yield", 0), "drainCap"),
                             (("yield", 65), "drainCap"), (("yield", True), "drainCap"),
                             (("yield", "8"), "drainCap"), (("yield", 1), "does not change"),
                             (("yield",), "exactly")):
            with self.assertRaisesRegex(ValueError, message):
                diagnosis.validate_proposal(("yield", 1), bad)

    def test_burst_workload_cannot_be_compared(self):
        burst = (ROOT / "tests/fixtures/diagnosis/training/backpressure.spec").read_text()
        with self.assertRaisesRegex(ValueError, "steady"):
            diagnosis.validate_proposal(BASELINE, ("spin", 64), burst)


class ExpectationsTest(unittest.TestCase):
    def test_baseline_spec_derives_the_default_gate(self):
        spec = (ROOT / "configs/baseline.spec").read_text()
        self.assertEqual(expectations(spec), DEFAULT_EXPECTED)

    def test_fractional_count_rejected(self):
        with self.assertRaisesRegex(ValueError, "whole number"):
            expectations("profile=steady\nrate=3\nmeasureMs=1\n")


class RuleTest(unittest.TestCase):
    def test_healthy(self):
        result = classify(case())
        self.assertEqual(result["label"], "no-bottleneck")
        self.assertEqual(result["rulesFired"], [])
        self.assertTrue(all("cited" in entry for entry in result["evidence"]))

    def test_unhealthy_without_rule_is_inconclusive(self):
        result = classify(case(**{"measurement.timedOut": 1}))
        self.assertEqual(result["label"], "inconclusive")
        self.assertIn("healthy gates fail", result["reason"])

    def test_missing_key_is_inconclusive(self):
        data = case()
        del data["counter.backpressure.local_exchange"]
        result = classify(data)
        self.assertEqual(result["label"], "inconclusive")
        self.assertIn("counter.backpressure.local_exchange", result["reason"])

    def test_backpressure_threshold_boundary(self):
        self.assertEqual(classify(case(**BLOCKED))["rule"], "R-BP")
        below = BLOCKED | {"latency.service.all.p50": BLOCKED["latency.service.all.p50"] - 1}
        self.assertIsNone(classify(case(**below))["rule"])
        no_pressure = BLOCKED | {"counter.backpressure.workload_trader": 0}
        self.assertIsNone(classify(case(**no_pressure))["rule"])

    def test_backpressure_outranks_generator_lateness(self):
        result = classify(case(**BLOCKED, **LATE))
        self.assertEqual(result["rulesFired"], ["R-BP", "R-GEN"])
        self.assertEqual(result["label"], "transport-backpressure")

    def test_generator_lateness(self):
        self.assertEqual(classify(case(**LATE))["label"], "client-loop-saturation")
        few = LATE | {"measurement.lateSends": LATE["measurement.lateSends"] - 1}
        self.assertIsNone(classify(case(**few))["rule"])
        short = LATE | {"latency.sendLag.p99": LATE["latency.sendLag.p99"] - 1}
        self.assertIsNone(classify(case(**short))["rule"])

    def test_drain_starvation(self):
        self.assertEqual(classify(case(**STARVED))["label"], "drain-starvation")
        for change in ({"client.drainCap": T["drain.maxDrainCap"] + 1},
                       {"latency.service.all.p99": STARVED["latency.service.all.p99"] - 1},
                       {"counter.backpressure.local_exchange": 0}):
            self.assertIsNone(classify(case(**(STARVED | change)))["rule"], change)

    def test_drain_outranks_generator_lateness(self):
        result = classify(case(**STARVED, **LATE))
        self.assertEqual(result["label"], "drain-starvation")

    def test_conflict_is_inconclusive(self):
        result = classify(case(**BLOCKED, **STARVED))
        self.assertEqual(result["label"], "inconclusive")
        self.assertEqual(result["rulesFired"], ["R-BP", "R-DRAIN"])
        self.assertIn("conflicting", result["reason"])

    def test_idle_wakeup(self):
        spin = control() | {"latency.service.all.p50": 1000}
        ratio = rules.THRESHOLDS["idle.serviceP50Ratio"]
        rate = rules.THRESHOLDS["idle.maxRate"]
        data = case(**{"offeredRate": rate, "achievedAnswerRate": rate,
                       "latency.service.all.p50": int(ratio * 1000)})
        self.assertEqual(classify(data, spin)["label"], "idle-wakeup")
        self.assertIsNone(classify(data | {"client.idle": "spin"}, spin)["rule"])
        self.assertIsNone(classify(data | {"offeredRate": rate + 1,
                                           "achievedAnswerRate": rate + 1}, spin)["rule"])

    def test_evidence_cites_every_test(self):
        result = classify(case(**{"client.drainCap": 1}))
        tests = {entry["rule"] for entry in result["evidence"]}
        self.assertEqual(tests, {"R-BP", "R-GEN", "R-DRAIN", "R-IDLE", "healthy"})
        for entry in result["evidence"]:
            self.assertEqual(set(entry), {"rule", "test", "cited", "value", "comparator",
                                          "threshold", "holds"})
            json.dumps(entry)

    def test_proposals_stay_in_allowlist(self):
        self.assertEqual(rules.propose("client-loop-saturation", ("yield", 64))[0], ("spin", 64))
        self.assertEqual(rules.propose("client-loop-saturation", ("spin", 64))[0], ("spin", 32))
        self.assertIsNone(rules.propose("client-loop-saturation", ("spin", 1))[0])
        self.assertEqual(rules.propose("drain-starvation", ("yield", 1))[0], ("yield", 64))
        self.assertIsNone(rules.propose("drain-starvation", ("yield", 64))[0])
        self.assertEqual(rules.propose("idle-wakeup", ("yield", 64))[0], ("spin", 64))
        for label in ("transport-backpressure", "no-bottleneck", "inconclusive"):
            self.assertIsNone(rules.propose(label, BASELINE)[0])
        for label in rules.LABELS:
            for settings in (("yield", 1), ("yield", 64), ("spin", 2), ("spin", 64)):
                candidate, _ = rules.propose(label, settings)
                if candidate:
                    diagnosis.validate_proposal(settings, candidate)


def trial(role, seed, evidence, exit_status=0):
    return {"id": f"{role}-{seed}", "role": role, "seed": seed, "exit": exit_status,
            "evidence": evidence | {"result": "ok", "invariants": "ok",
                                    "runClass": "uncontrolled-release"}}


CASE = {"scenario": "S2-drain", "spec": "training/control.spec", "idle": "yield",
        "drainCap": 1, "truth": "drain-starvation"}


class ReferenceTest(unittest.TestCase):
    def test_median_of_usable_controls(self):
        trials = [trial("control", 41, {"latency.service.all.p99": 300}),
                  trial("control", 42, {"latency.service.all.p99": 2700}),
                  trial("control", 43, {"latency.service.all.p99": 500}),
                  trial("control", 44, {"latency.service.all.p99": 1}, exit_status=1),
                  trial("S0", 41, {"latency.service.all.p99": 9})]
        ref = diagnosis.reference(trials, "control")
        self.assertEqual(ref["evidence"]["latency.service.all.p99"], 500)
        self.assertEqual(ref["used"], ["control-41", "control-42", "control-43"])
        self.assertEqual(len(ref["ids"]), 4)

    def test_no_usable_control_is_inconclusive(self):
        ref = diagnosis.reference([trial("control", 41, control(), exit_status=1)], "control")
        spin = diagnosis.reference([trial("spin-reference", 41, control())], "spin-reference")
        record = diagnosis.diagnose_case("training", CASE, trial("S2-drain", 41, case()),
                                         ref, spin)
        self.assertEqual(record["status"], "inconclusive")


class RecordTest(unittest.TestCase):
    def record(self, evidence, exit_status=0, run_class="uncontrolled-release"):
        case_trial = trial("S2-drain", 41, evidence, exit_status)
        case_trial["evidence"]["runClass"] = run_class
        return diagnosis.diagnose_case(
            "training", CASE, case_trial,
            diagnosis.reference([trial("control", 41, control())], "control"),
            diagnosis.reference([trial("spin-reference", 41, control())], "spin-reference"))

    def starved(self):
        return case(**(STARVED | {"client.drainCap": 1}))

    def test_submitted_record_format(self):
        record = self.record(self.starved())
        diagnosis.check_record(record)
        self.assertEqual(record["status"], "submitted")
        self.assertEqual(record["proposal"]["to"], {"idle": "yield", "drainCap": 64})
        self.assertEqual(record["rulesSha256"], diagnosis.rules_sha())
        self.assertEqual(record["runIds"], ["S2-drain-41"])
        self.assertIn("uncontrolled-release", record["runLabel"])

    def test_offline_report_preserves_proposal_without_marking_it_submitted(self):
        record = self.record(self.starved())
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            with mock.patch.object(diagnosis, "diagnose", return_value=[record]), mock.patch("builtins.print"):
                summary = diagnosis.finish(output, "training", {}, [])
            saved = json.loads((output / "records.jsonl").read_text())
        self.assertEqual(saved["status"], "not-submitted")
        self.assertIsNotNone(saved["proposal"])
        self.assertEqual(summary["statuses"]["submitted"], 0)
        self.assertEqual(summary["statuses"]["not-submitted"], 1)

    def test_failed_launch_is_inconclusive(self):
        record = self.record(self.starved(), exit_status=1)
        diagnosis.check_record(record)
        self.assertEqual((record["label"], record["status"]), ("inconclusive", "inconclusive"))

    def test_functional_validation_never_submitted(self):
        record = self.record(self.starved(), run_class="functional-validation")
        self.assertEqual(record["status"], "not-submitted")

    def test_unsupported_and_no_action(self):
        record = self.record(case(**BLOCKED, **{"client.drainCap": 1}))
        self.assertEqual(record["status"], "rejected-unsupported")
        self.assertIsNone(record["proposal"])
        self.assertEqual(self.record(case(**{"client.drainCap": 1}))["status"], "no-action")

    def test_submission_uses_runner_and_maps_outcomes(self):
        first, second = self.record(self.starved()), self.record(self.starved())
        second["id"] += "-b"
        results = iter([{"improved": True}, {"improved": False}, {"error": "launcher exit 1"}])
        calls = []

        def execute(build, directory, settings, seeds, **options):
            calls.append((directory.name, settings, seeds, options["baseline"]))
            return next(results)

        with tempfile.TemporaryDirectory() as directory:
            out = diagnosis.submit(Path("/b"), Path(directory), [first, second], (41, 42, 43),
                                   execute)
            self.assertEqual(calls, [("S2-drain-yield-64", ("yield", 64), (41, 42, 43),
                                      ("yield", 1))])
            self.assertEqual([first["status"], second["status"]], ["accepted", "accepted"])
            self.assertEqual(out[0]["records"], [first["id"], second["id"]])
            for outcome in ("rolled-back", "rolled-back"):
                again = self.record(self.starved())
                diagnosis.submit(Path("/b"), Path(directory), [again], (41,), execute)
                self.assertEqual(again["status"], outcome)
            self.assertIn("launcher exit 1", again["statusReason"])
            self.assertIn("no pending journal", again["statusReason"])

    def test_rollback_evidence_is_reported(self):
        def execute(build, directory, settings, seeds, **options):
            (directory / "rollback-x").mkdir(parents=True)
            (directory / "rollback-x/health.json").write_text('{"exit": 1}')
            (directory / "recovery.json").write_text("{}")
            return {"error": "health: launcher exit 1"}

        record = self.record(self.starved())
        with tempfile.TemporaryDirectory() as directory:
            outcomes = diagnosis.submit(Path("/b"), Path(directory), [record], (41,), execute)
        self.assertEqual(outcomes[0]["rollback"], [{"dir": "rollback-x", "exit": 1,
                                                    "error": None}])
        self.assertTrue(outcomes[0]["journalPending"])
        self.assertIn("health trial rollback-x exit 1", record["statusReason"])
        self.assertIn("--recover", record["statusReason"])

    def test_report(self):
        good = self.record(self.starved())
        bad = self.record(case(**{"client.drainCap": 1}))
        summary = diagnosis.report([good, bad], [])
        self.assertEqual(summary["accuracy"], {"correct": 1, "total": 2})
        self.assertEqual(summary["scenarios"]["S2-drain"]["correct"], 1)
        self.assertEqual(summary["confusion"]["drain-starvation -> no-bottleneck"], 1)
        self.assertEqual(len(summary["mismatches"]), 1)


class GuardTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        (self.root / "heldout").mkdir()
        (self.root / "heldout/a.spec").write_text("seed=22\n")
        self.manifest = self.root / "manifest.json"
        self.manifest.write_text(json.dumps({"version": 1, "splits": {"heldout": {
            "seeds": [51], "control": "heldout/a.spec", "cases": []}}}))
        self.rules = self.root / "rules.py"
        self.rules.write_text("# rules\n")
        patches = [mock.patch.object(diagnosis, "MANIFEST", self.manifest),
                   mock.patch.object(diagnosis, "FIXTURES", self.root),
                   mock.patch.object(diagnosis, "RULES_FILE", self.rules),
                   mock.patch.object(diagnosis, "ROOT", self.root)]
        for patch in patches:
            patch.start()
            self.addCleanup(patch.stop)
        self.addCleanup(self.directory.cleanup)
        self.freeze = self.root / "freeze.json"
        diagnosis.freeze(self.freeze)
        self.sha = diagnosis.sha256(self.rules)

    def test_guard_passes_when_frozen(self):
        self.assertEqual(diagnosis.guard(self.freeze, self.sha)["rulesSha256"], self.sha)

    def test_heldout_evidence_must_match_the_freeze(self):
        frozen = diagnosis.guard(self.freeze, self.sha)
        diagnosis.check_evidence_freeze(frozen, frozen)
        for key in ("rulesSha256", "manifestSha256", "heldoutSpecs"):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                diagnosis.check_evidence_freeze(dict(frozen, **{key: None}), frozen)

    def test_refreeze_refused(self):
        with self.assertRaisesRegex(ValueError, "already frozen"):
            diagnosis.freeze(self.freeze)

    def test_wrong_or_missing_sha(self):
        for value in (None, "0" * 64):
            with self.assertRaisesRegex(ValueError, "--rules-sha"):
                diagnosis.guard(self.freeze, value)

    def test_changed_rules_refused(self):
        self.rules.write_text("# rules, edited after freezing\n")
        with self.assertRaisesRegex(ValueError, "rulesSha256 changed"):
            diagnosis.guard(self.freeze, self.sha)

    def test_changed_heldout_spec_refused(self):
        (self.root / "heldout/a.spec").write_text("seed=22\nrate=1\n")
        with self.assertRaisesRegex(ValueError, "heldoutSpecs changed"):
            diagnosis.guard(self.freeze, self.sha)

    def test_no_freeze_record(self):
        with self.assertRaisesRegex(ValueError, "run freeze first"):
            diagnosis.guard(self.root / "missing.json", self.sha)


class FixtureTest(unittest.TestCase):
    def test_manifest_cases_are_allowlisted_and_seeded(self):
        manifest = diagnosis.load_manifest()
        seeds = set()
        for name, split in manifest["splits"].items():
            self.assertTrue(seeds.isdisjoint(split["seeds"]), name)
            self.assertTrue(set(split["seeds"]).isdisjoint({22, 23, 24, 25, 26, 27}))
            seeds |= set(split["seeds"])
            for case_ in split["cases"]:
                self.assertIn(case_["idle"], ALLOWED["idle"])
                low, high = ALLOWED["drainCap"]
                self.assertTrue(low <= case_["drainCap"] <= high)
                self.assertIn(case_["truth"], rules.LABELS)
                text = (diagnosis.FIXTURES / case_["spec"]).read_text()
                self.assertIn("seed=22\n", text)


if __name__ == "__main__":
    unittest.main()
