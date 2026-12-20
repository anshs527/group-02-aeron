"""Synthetic-test-only checks for the legacy workload evidence reader."""
from collections import Counter
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_evidence import LIFECYCLE_NAMES, NAMES, parse_histograms, percentile, validate_accounting


def blocks(names=NAMES):
    for name in sorted(names):
        yield (f"histogram={name} unit=ns lowest=1 highest=3600000000000 "
               "significantDigits=3 totalCount=1 overflow=0 overflowMaxNs=0")
        yield "2048 1"
        yield "end"


class EvidenceTest(unittest.TestCase):
    def test_bucket_edge_and_empty(self):
        self.assertEqual(percentile(parse_histograms(blocks())["response.all"], 99_000, 1),
                         "2049")
        self.assertEqual(percentile(Counter(), 99_000, 0), "none")

    def test_legacy_and_lifecycle_histogram_sets(self):
        self.assertEqual(parse_histograms(blocks()).keys(), NAMES)
        names = NAMES | LIFECYCLE_NAMES
        self.assertEqual(parse_histograms(blocks(names)).keys(), names)
        with self.assertRaisesRegex(ValueError, "truncated"):
            parse_histograms(blocks(names - {"ack.accepted"}))

    def test_corrupted_blocks(self):
        for replacement in ("2049 1", "2048 0", "2048 2", "2048 1 2048 1"):
            with self.subTest(replacement=replacement), self.assertRaises(ValueError):
                lines = list(blocks())
                lines[1] = replacement
                parse_histograms(lines)
        with self.assertRaisesRegex(ValueError, "truncated"):
            parse_histograms(list(blocks())[:-1])

    def test_accounting_preserves_business_rejects_and_stress(self):
        data = dict(result="ok", invariants="ok", measurementWallNs="1000000000",
                    achievedAnswerRate="1", offeredRate="2", events="2")
        data["spec.measureMs"] = "1000"
        values = dict(scheduled=2, sent=2, sendFailed=0, unsent=0, sendTimeouts=0,
                      responses=1, timedOut=1, lateResponses=1, outstanding=0,
                      accepted=0, cancelled=0, rejected=1, fills=0)
        for phase in ("warmup", "measurement", "cleanup", "total"):
            for key, value in values.items():
                data[f"{phase}.{key}"] = str(value if phase in ("measurement", "total") else 0)
        data["measurement.rejected.unknownOrder"] = "1"
        lines = ["EXCHANGE STOP commands=2 events=2 resting=0"]
        self.assertEqual(validate_accounting(data, lines)["timedOut"], 1)
        for key, value in (("achievedAnswerRate", "2"), ("measurement.responses", "2"),
                           ("measurement.rejected.unknownOrder", "0"), ("total.sent", "3")):
            with self.subTest(key=key), self.assertRaises(ValueError):
                validate_accounting({**data, key: value}, lines)
        with self.assertRaisesRegex(ValueError, "exchange exit"):
            validate_accounting(data, ["EXCHANGE STOP commands=2 events=2 resting=1"])
