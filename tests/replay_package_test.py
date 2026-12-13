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
SYNTHETIC = os.path.join(ROOT, "tests", "fixtures", "replay", "synthetic_partial_fill_then_cancel.jsonl")
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import replay_contract  # noqa: E402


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

    def assert_rejected(self, lines, reason, rederive=False):
        """rederive: recompute the header's connections and correlation from the
        edited records, so the edit gets past the contract to the fixture checks."""
        if rederive:
            lines = copy.deepcopy(lines)
            lines[0]["connections"] = []
            lines[0].pop("correlation", None)
            facts = replay_contract.derive("".join(json.dumps(line) + "\n" for line in lines))
            lines[0]["connections"], lines[0]["correlation"] = facts["connections"], facts["correlation"]
        result = run("verify", self.write("bad.jsonl", lines), "--fixture", FIXTURE)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn(reason, result.stderr)

    def test_bundled_recording_matches_the_acceptance_fixture(self):
        result = run("verify", BUNDLED, "--fixture", FIXTURE, "--js", BUNDLED_JS)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "REPLAY VERIFIED partial_fill_then_cancel commands=3 replies=5 "
                         "trade 1 4@100; book Sell 10@100 -> Sell 6@100 -> empty; connections client-1->exchange 2, "
                         "exchange->client-1 3, client-2->exchange 1, exchange->client-2 2")
        header = self.lines[0]
        self.assertEqual((header["type"], header["format"], header["formatVersion"]), ("header", "hft-exchange-replay", 1))
        self.assertEqual(header["run"]["origin"], "captured")
        self.assertEqual(header["verification"]["replyCounts"], {"OrderAccepted": 2, "OrderCancelled": 1, "OrderExecuted": 2})
        self.assertEqual(header["run"]["logs"]["exchangeBook"], "EXCHANGE BOOK OK steps=3")
        self.assertEqual([(p["id"], p["name"]) for p in header["participants"]],
                         [("client-1", "Firm A"), ("client-2", "Firm B"), ("exchange", "Exchange")])
        source = header["run"]["provenance"]["source"]
        self.assertRegex(source["commit"], r"^[0-9a-f]{40}$", "a bundled recording names its commit")
        self.assertEqual([c["resting"] and c["resting"][0]["leavesQuantity"] for c in self.lines if c.get("type") == "checkpoint"],
                         [10, 6, []])

    def test_incomplete_or_altered_recordings_are_rejected(self):
        records = [i for i, line in enumerate(self.lines) if "seq" in line]
        lines = copy.deepcopy(self.lines)
        del lines[records[4]]  # the maker's execution report: the contract sees seq jump 4 -> 6
        self.assert_rejected(lines, "seq 6 does not follow seq 4 and no gap line explains the jump [sequence]")

        lines = copy.deepcopy(self.lines)  # the cancel step is missing, though the tap's count agrees
        lines = [line for line in lines if line.get("seq", 0) < 7 and line.get("step", 0) < 3]
        lines[-1]["last"] = 6
        self.assert_rejected(lines, "6 records, fixture has 8", rederive=True)

        lines = copy.deepcopy(self.lines)
        epoch = lines[1]["epoch"]
        lines[records[3]] = {"type": "gap", "epoch": epoch, "fromSeq": 4, "toSeq": 4, "missed": 1}
        self.assert_rejected(lines, "capture is incomplete: 1 gap(s)", rederive=True)

        lines = copy.deepcopy(self.lines)
        lines[records[5]]["fillQuantity"] = 3  # the taker's report disagrees with the maker's
        self.assert_rejected(lines, "trade 1 reports differ in price or quantity [correlation]")

        lines = copy.deepcopy(self.lines)
        lines[records[4]]["leavesQuantity"] = 5  # consistent in itself, but not the fixture's run
        self.assert_rejected(lines, "leavesQuantity=5 expected 6", rederive=True)

        lines = copy.deepcopy(self.lines)
        lines[-1]["state"] = "exited"
        self.assert_rejected(lines, "run ends exited, expected closed")

        lines = copy.deepcopy(self.lines)
        lines[records[2]]["resting"] = 2
        self.assert_rejected(lines, "resting=2 expected 1")

        lines = copy.deepcopy(self.lines)
        lines[records[1]]["epoch"] = lines[0 + 1]["epoch"] + 1  # a record from another run
        self.assert_rejected(lines, "header correlation needs exactly one run")

        lines = copy.deepcopy(self.lines)
        lines[records[0]]["priceTicks"] = "100"
        self.assert_rejected(lines, "NewOrder.priceTicks must be an integer")

    def test_checkpoints_must_be_the_confirmed_book_in_place(self):
        checkpoints = [i for i, line in enumerate(self.lines) if line.get("type") == "checkpoint"]
        lines = copy.deepcopy(self.lines)
        lines[checkpoints[1]]["resting"][0]["leavesQuantity"] = 5
        self.assert_rejected(lines, "checkpoint step 2: book differs from the fixture")

        lines = copy.deepcopy(self.lines)
        lines.insert(checkpoints[0] - 1, lines.pop(checkpoints[0]))  # before the step's reply
        self.assert_rejected(lines, "checkpoint afterSeq 2 must directly follow the event with that seq, from the same observer [checkpoint]")

        lines = copy.deepcopy(self.lines)
        del lines[checkpoints[2]]
        self.assert_rejected(lines, "2 checkpoints, fixture has 3 steps")

    def test_header_claims_and_generated_script_must_match(self):
        lines = copy.deepcopy(self.lines)
        lines[0]["verification"]["trades"][0]["quantity"] = 5
        self.assert_rejected(lines, "header verification claims differ")

        lines = copy.deepcopy(self.lines)
        lines[0]["run"]["fixture"]["sha256"] = "0" * 64
        self.assert_rejected(lines, "fixture changed since the recording was verified")

        lines = copy.deepcopy(self.lines)
        lines.append(lines.pop(0))
        self.assert_rejected(lines, "[missing-header]")

        result = run("verify", SYNTHETIC, "--fixture", FIXTURE)  # valid, but not a capture
        self.assertEqual(result.returncode, 1)
        self.assertIn("recording origin is synthetic, expected captured", result.stderr)

        lines = copy.deepcopy(self.lines)
        lines[0]["formatVersion"] = "0.1-provisional"
        self.assert_rejected(lines, "[wrong-type]")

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
        self.assert_rejected(lines, "wrong-type")

        for name, replacement in (("trader", "TRADER OK commands=0 events=0"),
                                  ("exchangeBook", "EXCHANGE BOOK OK steps=0"),
                                  ("exchangeTap", "")):
            with self.subTest(log=name):
                lines = copy.deepcopy(self.lines)
                lines[0]["run"]["logs"][name] = replacement
                self.assert_rejected(lines, f"header log {name}")

    def test_rejects_a_reply_claiming_a_command_route(self):
        lines = copy.deepcopy(self.lines)
        reply = next(item for item in lines if "to" in item)
        reply["from"] = reply["to"]
        self.assert_rejected(lines, "[direction]")

    def raw_capture(self):
        """The bundled run as event_tap_reader printed it, with its log lines."""
        logs = self.lines[0]["run"]["logs"]
        capture = self.write("capture.jsonl", [l for l in self.lines[1:] if l.get("type") != "checkpoint"])
        exchange = os.path.join(self.temp.name, "exchange.log")
        with open(exchange, "w", encoding="utf-8") as file:
            file.write("\n".join([logs["exchangeTap"], "EXCHANGE READY clients=1,2",
                                  logs["exchangeStop"], logs["exchangeBook"]]) + "\n")
        trader = os.path.join(self.temp.name, "trader.log")
        with open(trader, "w", encoding="utf-8") as file:
            file.write(logs["trader"] + "\n")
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


    # ---- Issue #65, in the format version 1 terms of issue #64: observed
    # connections, correlation and checkpoint provenance.
    def test_export_lists_only_observed_connections(self):
        header = self.lines[0]
        self.assertEqual([(o["id"], o["at"], o["clock"]) for o in header["observers"]],
                         [("exchange-tap", "exchange", "exchange-realtime")])
        self.assertTrue(header["clocks"][0]["source"].startswith("CLOCK_REALTIME on the exchange host"))
        hops = [(c["from"], c["to"], c["observedAs"], c["count"], c["messages"]) for c in header["connections"]]
        self.assertEqual(hops, [
            ("client-1", "exchange", "received", 2, {"NewOrder": 1, "CancelOrder": 1}),
            ("exchange", "client-1", "sent", 3, {"OrderAccepted": 1, "OrderExecuted": 1, "OrderCancelled": 1}),
            ("client-2", "exchange", "received", 1, {"NewOrder": 1}),
            ("exchange", "client-2", "sent", 2, {"OrderAccepted": 1, "OrderExecuted": 1}),
        ])
        self.assertIn("gateway and matching-engine hops inside the exchange", header["notObserved"])
        lines = copy.deepcopy(self.lines)  # a connection nobody observed
        lines[0]["connections"].append({"from": "client-1", "to": "exchange", "observer": "exchange-tap",
                                        "observedAs": "received", "count": 1, "messages": {"ReplaceOrder": 1}})
        self.assert_rejected(lines, "header connections differ from the events")
        lines = copy.deepcopy(self.lines)  # a record that is not counted
        lines[0]["connections"][1]["count"] = 2
        self.assert_rejected(lines, "header connections differ from the events")

    def test_export_keeps_order_identifiers_and_execution_correlation(self):
        links = self.lines[0]["correlation"]
        self.assertEqual([(o["orderId"], o["clientId"], o["clientOrderId"], o["seqs"], o["tradeIds"], o["state"])
                          for o in links["orders"]],
                         [(1, 1, 101, [1, 2, 5, 7, 8], [1], "cancelled"), (2, 2, 201, [3, 4, 6], [1], "filled")])
        [trade] = links["trades"]
        self.assertEqual((trade["tradeId"], trade["quantity"], trade["priceTicks"]), (1, 4, 100))
        self.assertEqual((trade["maker"]["seq"], trade["maker"]["orderId"], trade["maker"]["leavesQuantity"]), (5, 1, 6))
        self.assertEqual((trade["taker"]["seq"], trade["taker"]["orderId"], trade["taker"]["leavesQuantity"]), (6, 2, 0))
        lines = copy.deepcopy(self.lines)  # maker and taker swapped
        t = lines[0]["correlation"]["trades"][0]
        t["maker"], t["taker"] = t["taker"], t["maker"]
        self.assert_rejected(lines, "header correlation differs from the events")
        lines = copy.deepcopy(self.lines)  # an identifier changed in a record and its correlation
        for line in lines[1:]:
            if line.get("orderId") == 2:
                line["orderId"] = 9
        self.assert_rejected(lines, "orderId=9 expected 2", rederive=True)

    def test_checkpoints_carry_their_provenance(self):
        checkpoints = [line for line in self.lines if line.get("type") == "checkpoint"]
        self.assertEqual([(c["provenance"]["bookLine"], c["provenance"]["restingLines"], c["provenance"]["checkedAfterCommandSeq"])
                          for c in checkpoints], [(24, [25], 1), (34, [35], 3), (42, [], 7)])
        with open(FIXTURE, encoding="utf-8") as file:
            fixture_lines = file.read().splitlines()
        for c in checkpoints:
            self.assertTrue(fixture_lines[c["provenance"]["bookLine"] - 1].startswith("book: "))
            self.assertEqual(c["provenance"]["evidence"], "EXCHANGE BOOK OK steps=3")
            self.assertEqual(c["provenance"]["fixture"], "tests/fixtures/acceptance/partial_fill_then_cancel.txt")
        lines = copy.deepcopy(self.lines)
        index = next(i for i, line in enumerate(lines) if line.get("type") == "checkpoint")
        lines[index]["provenance"]["checkedAfterCommandSeq"] = 2
        self.assert_rejected(lines, "checkpoint step 1: provenance differs")

    def test_an_incomplete_capture_is_refused_and_nothing_is_written(self):
        capture, exchange, trader = self.raw_capture()
        lines = load(capture)
        del lines[3]  # seq 3 never captured: reported as a gap by the reader
        lines.insert(3, {"type": "gap", "epoch": lines[0]["epoch"], "fromSeq": 3, "toSeq": 3, "missed": 1})
        capture = self.write("gappy.jsonl", lines)
        out = os.path.join(self.temp.name, "gappy-out.jsonl")
        result = run("package", "--fixture", FIXTURE, "--capture", capture, "--exchange-log", exchange,
                     "--trader-log", trader, "--out", out, "--source-root", ROOT)
        self.assertEqual(result.returncode, 1)
        self.assertIn("capture is incomplete: 1 gap(s), 1 records missed", result.stderr)
        self.assertFalse(os.path.exists(out))

if __name__ == "__main__":
    unittest.main(verbosity=2)
