"""Offline checks of the bundled replay recording and its packager (issue #70).

Python stdlib only; needs no exchange, network or cloud. Run as
  python3 -I tests/replay_package_test.py
"""
import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PACKAGE = os.path.join(ROOT, "scripts", "replay_package.py")
FIXTURE = os.path.join(ROOT, "tests", "fixtures", "acceptance", "partial_fill_then_cancel.txt")
BUNDLED = os.path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl")
BUNDLED_JS = os.path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.js")


def run(*args):
    return subprocess.run([sys.executable, "-I", PACKAGE, *args], capture_output=True, text=True)


def load(path):
    with open(path, encoding="utf-8") as file:
        return [json.loads(line) for line in file if line.strip()]


class Recording(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.lines = load(BUNDLED)

    def tearDown(self):
        self.temp.cleanup()

    def write(self, name, lines):
        path = os.path.join(self.temp.name, name)
        with open(path, "w", encoding="utf-8") as file:
            file.writelines(json.dumps(line, separators=(",", ":")) + "\n" for line in lines)
        return path

    def assert_rejected(self, lines, reason):
        result = run("verify", self.write("bad.jsonl", lines), "--fixture", FIXTURE)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn(reason, result.stderr)

    def test_bundled_recording_matches_the_acceptance_fixture(self):
        result = run("verify", BUNDLED, "--fixture", FIXTURE, "--js", BUNDLED_JS)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "REPLAY VERIFIED partial_fill_then_cancel commands=3 replies=5 "
                         "trade 1 4@100; book Sell 10@100 -> Sell 6@100 -> empty")
        header = self.lines[0]
        self.assertEqual(header["type"], "recording")
        self.assertEqual(header["verification"]["replyCounts"], {"OrderAccepted": 2, "OrderCancelled": 1, "OrderExecuted": 2})
        self.assertEqual(header["logs"]["exchangeBook"], "EXCHANGE BOOK OK steps=3")
        self.assertEqual([p["name"] for p in header["participants"]], ["Firm A", "Firm B"])
        source = header["provenance"]["source"]
        self.assertRegex(source["commit"], r"^[0-9a-f]{40}$", "a bundled recording names its commit")
        self.assertEqual([c["resting"] and c["resting"][0]["leavesQuantity"] for c in self.lines if c.get("type") == "checkpoint"],
                         [10, 6, []])

    def test_incomplete_or_altered_recordings_are_rejected(self):
        records = [i for i, line in enumerate(self.lines) if "seq" in line]
        lines = copy.deepcopy(self.lines)
        del lines[records[4]]  # the maker's execution report
        self.assert_rejected(lines, "closed status last=8, have 7 records")
        lines[-1]["last"] = 7  # even if the tap's own count agrees
        self.assert_rejected(lines, "7 records, fixture has 8")

        lines = copy.deepcopy(self.lines)
        lines.insert(records[3], {"type": "gap", "fromSeq": 4, "toSeq": 4, "missed": 1})
        self.assert_rejected(lines, "capture is incomplete: 1 gap(s)")

        lines = copy.deepcopy(self.lines)
        lines[records[5]]["fillQuantity"] = 3  # the taker's report disagrees
        self.assert_rejected(lines, "fillQuantity=3 expected 4")

        lines = copy.deepcopy(self.lines)
        lines[-1]["state"] = "exited"
        self.assert_rejected(lines, "run ends exited, expected closed")

        lines = copy.deepcopy(self.lines)
        lines[records[2]]["resting"] = 2
        self.assert_rejected(lines, "resting=2 expected 1")

        lines = copy.deepcopy(self.lines)
        lines[records[1]]["epoch"] = lines[0 + 1]["epoch"] + 1  # a record from another run
        self.assert_rejected(lines, "is from another exchange run")

        lines = copy.deepcopy(self.lines)
        lines[records[0]]["priceTicks"] = "100"
        self.assert_rejected(lines, "priceTicks is not an integer")

    def test_checkpoints_must_be_the_confirmed_book_in_place(self):
        checkpoints = [i for i, line in enumerate(self.lines) if line.get("type") == "checkpoint"]
        lines = copy.deepcopy(self.lines)
        lines[checkpoints[1]]["resting"][0]["leavesQuantity"] = 5
        self.assert_rejected(lines, "checkpoint step 2: book differs from the fixture")

        lines = copy.deepcopy(self.lines)
        lines.insert(checkpoints[0] - 1, lines.pop(checkpoints[0]))  # before the step's reply
        self.assert_rejected(lines, "checkpoint step 1: not placed right after seq 2")

        lines = copy.deepcopy(self.lines)
        del lines[checkpoints[2]]
        self.assert_rejected(lines, "2 checkpoints, fixture has 3 steps")

    def test_header_claims_and_generated_script_must_match(self):
        lines = copy.deepcopy(self.lines)
        lines[0]["verification"]["trades"][0]["quantity"] = 5
        self.assert_rejected(lines, "header verification claims differ")

        lines = copy.deepcopy(self.lines)
        lines[0]["fixture"]["sha256"] = "0" * 64
        self.assert_rejected(lines, "fixture changed since the recording was verified")

        lines = copy.deepcopy(self.lines)
        lines.append(lines.pop(0))
        self.assert_rejected(lines, "the first line must be the one recording header")

        path = self.write("copy.jsonl", self.lines)
        script = os.path.join(self.temp.name, "copy.js")
        with open(BUNDLED_JS, encoding="utf-8") as file:
            text = file.read()
        with open(script, "w", encoding="utf-8") as file:
            file.write(text.replace("\\\"fillQuantity\\\":4", "\\\"fillQuantity\\\":5", 1))
        result = run("verify", path, "--fixture", FIXTURE, "--js", script)
        self.assertEqual(result.returncode, 1)
        self.assertIn("is not generated from", result.stderr)

    def test_verification_rejects_unverified_body_and_log_claims(self):
        lines = copy.deepcopy(self.lines)
        lines.insert(-1, {"comment": "unrecognized replay line"})
        self.assert_rejected(lines, "unknown line type")

        for name, replacement in (("trader", "TRADER OK commands=0 events=0"),
                                  ("exchangeBook", "EXCHANGE BOOK OK steps=0"),
                                  ("exchangeTap", "")):
            with self.subTest(log=name):
                lines = copy.deepcopy(self.lines)
                lines[0]["logs"][name] = replacement
                self.assert_rejected(lines, f"header log {name}")

    def raw_capture(self):
        """The bundled run as event_tap_reader printed it, with its log lines."""
        header = self.lines[0]
        capture = self.write("capture.jsonl", [l for l in self.lines[1:] if l.get("type") != "checkpoint"])
        exchange = os.path.join(self.temp.name, "exchange.log")
        with open(exchange, "w", encoding="utf-8") as file:
            file.write("\n".join([header["logs"]["exchangeTap"], "EXCHANGE READY clients=1,2",
                                  header["logs"]["exchangeStop"], header["logs"]["exchangeBook"]]) + "\n")
        trader = os.path.join(self.temp.name, "trader.log")
        with open(trader, "w", encoding="utf-8") as file:
            file.write(header["logs"]["trader"] + "\n")
        return capture, exchange, trader

    def test_packaging_a_capture_reproduces_the_bundled_run(self):
        capture, exchange, trader = self.raw_capture()
        out = os.path.join(self.temp.name, "out", "partial_fill_then_cancel.jsonl")
        result = run("package", "--fixture", FIXTURE, "--capture", capture, "--exchange-log", exchange,
                     "--trader-log", trader, "--out", out, "--js", out[:-6] + ".js", "--source-root", ROOT)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(run("verify", out, "--fixture", FIXTURE, "--js", out[:-6] + ".js").returncode, 0)
        same = run("compare", BUNDLED, out)
        self.assertEqual(same.returncode, 0, same.stderr)
        self.assertEqual(same.stdout.strip(), "REPLAY SAME lines=13")
        packaged = load(out)
        self.assertEqual(packaged[1:], self.lines[1:], "checkpoints are placed exactly as in the bundle")

    def test_packaging_refuses_logs_that_disagree_with_the_capture(self):
        capture, exchange, trader = self.raw_capture()
        with open(trader, "w", encoding="utf-8") as file:
            file.write("TRADER OK commands=3 events=4\n")
        out = os.path.join(self.temp.name, "never.jsonl")
        result = run("package", "--fixture", FIXTURE, "--capture", capture, "--exchange-log", exchange,
                     "--trader-log", trader, "--out", out, "--source-root", ROOT)
        self.assertEqual(result.returncode, 1)
        self.assertIn("trader log says", result.stderr)
        self.assertFalse(os.path.exists(out))
        with open(exchange, encoding="utf-8") as file:
            text = file.read()
        with open(exchange, "w", encoding="utf-8") as file:
            file.write(text.replace("EXCHANGE BOOK OK steps=3\n", ""))
        result = run("package", "--fixture", FIXTURE, "--capture", capture, "--exchange-log", exchange,
                     "--trader-log", trader, "--out", out, "--source-root", ROOT)
        self.assertEqual(result.returncode, 1)
        self.assertIn("EXCHANGE BOOK OK steps=3", result.stderr)

    def test_compare_ignores_timing_but_not_content(self):
        lines = copy.deepcopy(self.lines)
        for line in lines:
            if "timeNs" in line:
                line["timeNs"] += 12345
            if line.get("type") == "status":
                line["epoch"] += 1
                line["pid"] += 1
        self.assertEqual(run("compare", BUNDLED, self.write("later.jsonl", lines)).returncode, 0)
        for line in lines:  # records carry the epoch since PR #75; it is ignored too
            if "seq" in line:
                line["epoch"] = 7
        self.assertEqual(run("compare", BUNDLED, self.write("epochs.jsonl", lines)).returncode, 0)
        lines[3]["clientOrderId"] = 999
        result = run("compare", BUNDLED, self.write("other.jsonl", lines))
        self.assertEqual(result.returncode, 1)
        self.assertIn("line 3 differs", result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
