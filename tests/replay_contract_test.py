"""Replay trace contract checks (issue #64, docs/architecture/replay-format.md), Python side.

Runs every case in tests/fixtures/replay/conformance.json through
scripts/replay_contract.py. tests/replay_contract_test.js runs the same cases
through the viewer's validator, so the two must agree on every code and line.
Python standard library only:
  python3 -I tests/replay_contract_test.py
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import replay_contract as contract  # noqa: E402

FIXTURES = os.path.join(ROOT, "tests", "fixtures", "replay")
CONFORMANCE = os.path.join(FIXTURES, "conformance.json")
SCRIPT = os.path.join(ROOT, "scripts", "replay_contract.py")
BUNDLED = os.path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl")


def read(path):
    with open(path, encoding="utf-8") as file:
        return file.read()


def walk(value, path):
    """(container, key) for the last segment of a dotted path; numbers index arrays."""
    parts = path.split(".")
    for part in parts[:-1]:
        value = value[int(part)] if isinstance(value, list) else value[part]
    last = parts[-1]
    return value, int(last) if isinstance(value, list) else last


def apply(text, ops):
    """The case's edit operations, as documented in conformance.json."""
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    newline = "\n"
    for op in ops:
        kind, i = op["op"], op.get("line", 0) - 1
        if kind in ("set", "delete"):
            item = json.loads(lines[i])
            container, key = walk(item, op["path"])
            if kind == "delete":
                del container[key]
            elif isinstance(container, list) and key == len(container):
                container.append(op["value"])
            else:
                container[key] = op["value"]
            lines[i] = json.dumps(item, separators=(",", ":"))
        elif kind == "replaceLine":
            lines[i] = op["text"]
        elif kind == "replaceText":
            assert lines[i].count(op["from"]) == 1, (op, lines[i])
            lines[i] = lines[i].replace(op["from"], op["to"])
        elif kind == "insertBefore":
            lines.insert(i, op["text"])
        elif kind == "copyLine":
            lines.insert(op["before"] - 1, lines[i])
        elif kind == "removeLine":
            del lines[i]
        elif kind == "swapLines":
            a, b = op["a"] - 1, op["b"] - 1
            lines[a], lines[b] = lines[b], lines[a]
        elif kind == "append":
            lines.append(op["text"])
        elif kind == "text":
            return op["text"]
        elif kind == "crlf":
            newline = "\r\n"
        else:
            raise AssertionError(f"unknown op {kind}")
    return newline.join(lines) + newline


class Conformance(unittest.TestCase):
    def test_every_case(self):
        doc = json.loads(read(CONFORMANCE))
        self.assertGreater(len(doc["cases"]), 80)
        for case in doc["cases"]:
            with self.subTest(case["name"]):
                base = read(os.path.join(FIXTURES, case.get("base", doc["base"])))
                result = contract.validate(apply(base, case["ops"]), require_header=case.get("requireHeader", True))
                if case["expect"].get("ok"):
                    self.assertTrue(result["ok"], result.get("error"))
                else:
                    self.assertFalse(result["ok"], "accepted an invalid trace")
                    got = {"code": result["error"]["code"], "line": result["error"]["line"]}
                    self.assertEqual(got, case["expect"], result["error"]["message"])

    def test_every_error_code_is_exercised(self):
        doc = json.loads(read(CONFORMANCE))
        codes = {case["expect"]["code"] for case in doc["cases"] if "code" in case["expect"]}
        self.assertEqual(codes, {
            "not-json", "not-object", "non-integer-number", "missing-header", "misplaced-header",
            "unsupported-format", "unsupported-version", "missing-field", "wrong-type", "out-of-range",
            "unknown-value", "unknown-reference", "duplicate-id", "header-rule", "unknown-line-type",
            "unknown-message", "direction", "sequence", "checkpoint", "correlation", "derived-mismatch",
            "book"})  # version 2 (#71)


class Fixture(unittest.TestCase):
    def test_synthetic_fixture_is_labelled_and_complete(self):
        result = contract.validate(read(os.path.join(FIXTURES, "synthetic_partial_fill_then_cancel.jsonl")))
        self.assertTrue(result["ok"], result.get("error"))
        header = result["header"]
        self.assertEqual(header["run"]["origin"], "synthetic")
        self.assertTrue(header["run"]["scenario"].startswith("synthetic_"))
        self.assertIn("SYNTHETIC", header["run"]["description"])
        self.assertEqual((result["runs"], result["events"]), (1, 8))
        trade = header["correlation"]["trades"][0]
        # Both execution reports of the one trade, maker and taker, linked to their orders.
        self.assertEqual((trade["maker"]["orderId"], trade["taker"]["orderId"]), (1, 2))
        maker = header["correlation"]["orders"][0]
        self.assertEqual((maker["seqs"], maker["state"]), ([1, 2, 5, 7, 8], "cancelled"))
        # Same-time events: equal timeNs, ordered by seq (file order).
        events = [item for item in result["items"] if "seq" in item]
        self.assertEqual(events[4]["timeNs"], events[5]["timeNs"])

    def test_bundled_capture_satisfies_the_contract(self):
        result = contract.validate(read(BUNDLED))
        self.assertTrue(result["ok"], result.get("error"))
        self.assertEqual(result["header"]["run"]["origin"], "captured")

    def test_derive_computes_the_header_facts(self):
        text = read(os.path.join(FIXTURES, "synthetic_partial_fill_then_cancel.jsonl"))
        lines = [json.loads(line) for line in text.splitlines()]
        expected = {"connections": lines[0]["connections"], "correlation": lines[0]["correlation"]}
        lines[0]["connections"] = []
        del lines[0]["correlation"]
        stripped = "".join(json.dumps(line) + "\n" for line in lines)
        self.assertEqual(contract.derive(stripped), expected)
        self.assertFalse(contract.validate(stripped)["ok"], "an empty connections list must not validate")

    def test_derive_still_rejects_other_problems(self):
        text = read(os.path.join(FIXTURES, "synthetic_partial_fill_then_cancel.jsonl")).replace('"seq":2,', '"seq":9,', 1)
        with self.assertRaises(contract.ContractError) as caught:
            contract.derive(text)
        self.assertEqual((caught.exception.code, caught.exception.line), ("sequence", 4))


    def test_synthetic_fixtures_are_generated_and_fresh(self):
        # Header facts come from derive(), and nobody edited the files by hand.
        script = os.path.join(FIXTURES, "make_synthetic.py")
        result = subprocess.run([sys.executable, "-I", script, "--check"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        names = sorted(name for name in os.listdir(FIXTURES) if name.endswith(".jsonl"))
        self.assertEqual(names, ["synthetic_gateway_hops.jsonl", "synthetic_md_gap_recovery.jsonl",
                                 "synthetic_partial_fill_then_cancel.jsonl", "synthetic_replace_and_rejects.jsonl"])
        for name in names:
            header = json.loads(read(os.path.join(FIXTURES, name)).split("\n", 1)[0])
            self.assertEqual(header["run"]["origin"], "synthetic", name)
            self.assertTrue(header["run"]["description"].startswith("SYNTHETIC"), name)

    def test_replace_and_reject_correlation(self):
        header = contract.validate(read(os.path.join(FIXTURES, "synthetic_replace_and_rejects.jsonl")))["header"]
        orders = {o["orderId"]: (o["seqs"], o["state"]) for o in header["correlation"]["orders"]}
        # Order 1: accepted, replaced (priority kept), filled 3, replaced to its filled
        # quantity (ends it), then a cancel aimed at it is rejected -- linked through
        # the cancel's own clientOrderId. The rejected NewOrder (seq 5-6), the cancel
        # of an unknown order (15-16) and the undecodable command (17) link to nothing.
        self.assertEqual(orders, {1: ([1, 2, 3, 4, 9, 11, 12, 13, 14], "done"), 2: ([7, 8, 10], "filled")})

    def test_finer_hops_are_separate_connections(self):
        header = contract.validate(read(os.path.join(FIXTURES, "synthetic_gateway_hops.jsonl")))["header"]
        self.assertNotIn("correlation", header)
        self.assertEqual([(c["from"], c["to"], c["observer"], c["observedAs"], c["count"]) for c in header["connections"]], [
            ("client-1", "gateway", "gateway-tap", "received", 1),
            ("gateway", "matching-engine", "engine-tap", "received", 2),
            ("matching-engine", "gateway", "engine-tap", "sent", 4),
            ("gateway", "client-1", "gateway-tap", "sent", 2),
            ("client-2", "gateway", "gateway-tap", "received", 1),
            ("gateway", "client-2", "gateway-tap", "sent", 2)])
        self.assertIsNone(contract.derive(read(os.path.join(FIXTURES, "synthetic_gateway_hops.jsonl")))["correlation"])


class CommandLine(unittest.TestCase):
    def run_script(self, *args):
        return subprocess.run([sys.executable, "-I", SCRIPT, *args], capture_output=True, text=True)

    def test_ok_and_invalid(self):
        good = self.run_script(os.path.join(FIXTURES, "synthetic_partial_fill_then_cancel.jsonl"))
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertIn("REPLAY CONTRACT OK", good.stdout)
        self.assertIn("runs=1 events=8", good.stdout)
        with tempfile.TemporaryDirectory() as temp:
            path = os.path.join(temp, "bad.jsonl")
            with open(path, "w", encoding="utf-8") as file:
                file.write('{"type":"status","state":"open","epoch":1}\n')
            bad = self.run_script(path)
            self.assertEqual(bad.returncode, 1)
            self.assertIn("REPLAY CONTRACT INVALID", bad.stderr)
            self.assertIn("[missing-header]", bad.stderr)
            self.assertEqual(self.run_script(path, "--no-header").returncode, 0)
            missing = self.run_script(os.path.join(temp, "absent.jsonl"))
            self.assertEqual(missing.returncode, 1)
        self.assertEqual(self.run_script().returncode, 2)


if __name__ == "__main__":
    unittest.main()
