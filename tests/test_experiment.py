import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from experiment import compare, read_metadata, validate


class ExperimentTest(unittest.TestCase):
    def test_metadata_with_launcher_headers(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "metadata"
            path.write_text("# Workload run metadata\n\nformat=2\n")
            self.assertEqual(read_metadata(path), {"format": "2"})

    def test_duplicate_metadata(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "metadata"
            path.write_text("seed=22\nseed=23\n")
            with self.assertRaisesRegex(ValueError, "invalid metadata"):
                read_metadata(path)

    def test_incomplete_trial(self):
        with self.assertRaisesRegex(ValueError, "format"):
            validate({}, ("yield", 64))

    def test_throughput_and_accounting(self):
        data = {
            "format": "2", "latency.unit": "ns", "runClass": "uncontrolled-release",
            "result": "ok", "invariants": "ok", "offeredRate": "500",
            "client.idle": "yield", "client.drainCap": "64", "total.outstanding": "0",
            "measurement.scheduled": "5000", "measurement.sent": "5000",
            "measurement.responses": "5000", "total.sendFailed": "0",
            "total.unsent": "0", "total.timedOut": "0", "planDigest": "22",
            "latency.response.all.p99": "100", "latency.service.all.p99": "50",
            "achievedAnswerRate": "500",
        }
        validate(data, ("yield", 64))
        with self.assertRaisesRegex(ValueError, "throughput"):
            validate(dict(data, achievedAnswerRate="494"), ("yield", 64))
        with self.assertRaisesRegex(ValueError, "measurement.responses"):
            validate(data | {"measurement.responses": "4999"}, ("yield", 64))

    def test_comparison(self):
        def sample(response, service, digest="22"):
            return {"latency.response.all.p99": str(response),
                    "latency.service.all.p99": str(service),
                    "achievedAnswerRate": "500", "planDigest": digest}

        baseline = sample(100, 50)
        self.assertTrue(compare([(baseline, sample(90, 50))])["improved"])
        self.assertFalse(compare([(baseline, sample(90, 51))])["improved"])
        self.assertFalse(compare([(baseline, sample(100, 50))])["improved"])
        with self.assertRaisesRegex(ValueError, "paired workload differs"):
            compare([(baseline, sample(90, 50, "23"))])


if __name__ == "__main__":
    unittest.main()
