"""Market-data gap and snapshot recovery recording (issue #71).

  python3 -I tests/md_recovery_test.py                 offline: the bundled recording and its verifier
  python3 -I tests/md_recovery_test.py --capture BUILD  also capture afresh over a real Aeron IPC driver,
                                                        verify it, and compare it with the bundled one
Python stdlib only.
"""
import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PACKAGE = os.path.join(ROOT, "scripts", "md_recovery_package.py")
REPLAY_PACKAGE = os.path.join(ROOT, "scripts", "replay_package.py")
BUNDLED = os.path.join(ROOT, "viewer", "recordings", "md_gap_recovery.jsonl")
BUNDLED_JS = os.path.join(ROOT, "viewer", "recordings", "md_gap_recovery.js")
SYNTHETIC = os.path.join(ROOT, "tests", "fixtures", "replay", "synthetic_md_gap_recovery.jsonl")
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import replay_contract  # noqa: E402

CAPTURE_BUILD = None


def run(script, *args):
    return subprocess.run([sys.executable, "-I", script, *args], capture_output=True, text=True)


def load(path):
    with open(path, encoding="utf-8") as file:
        return [json.loads(line) for line in file if line.strip()]


def find(lines, **match):
    return next(i for i, line in enumerate(lines) if all(line.get(k) == v for k, v in match.items()))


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

    def assert_rejected(self, lines, reason, rederive=True):
        """rederive: recompute the header's connections so the edit reaches the recovery checks."""
        lines = copy.deepcopy(lines)
        if rederive:
            lines[0]["connections"] = []
            lines[0]["connections"] = replay_contract.derive(
                "".join(json.dumps(line) + "\n" for line in lines))["connections"]
        result = run(PACKAGE, "verify", self.write("bad.jsonl", lines))
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn(reason, result.stderr)

    def test_bundled_recording_is_a_verified_real_recovery(self):
        result = run(PACKAGE, "verify", BUNDLED, "--js", BUNDLED_JS)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("missed=[2] gap expected 2 received 3; snapshot at 2; recovered at 3; final 4", result.stdout)
        header = self.lines[0]
        self.assertEqual((header["formatVersion"], header["run"]["origin"]), (2, "captured"))
        self.assertRegex(header["run"]["provenance"]["source"]["commit"], r"^[0-9a-f]{40}$")
        # The node and JS validators agree it is a valid version 2 trace.
        self.assertTrue(replay_contract.validate(open(BUNDLED, encoding="utf-8").read())["ok"])

    def test_a_subscriber_that_received_the_missed_update_is_not_a_gap(self):
        lines = copy.deepcopy(self.lines)
        joined = max(i for i, line in enumerate(lines) if line.get("type") == "subscription" and line["state"] == "joined")
        update = dict(lines[find(lines, type="md", msg="LevelUpdate", sequence=3)], sequence=2)
        lines.insert(joined + 1, update)
        for line in lines[joined + 2:]:  # keep the tap's seq contiguous
            if line.get("type") == "md":
                line["seq"] += 1
            if line.get("type") == "book" and "afterSeq" in line:
                line["afterSeq"] += 1
        self.assert_rejected(lines, "the subscriber received [2] after all")

    def test_large_sequence_jump_is_bounded_by_the_recorded_evidence(self):
        lines = copy.deepcopy(self.lines)
        lines[find(lines, type="md", msg="LevelUpdate", sequence=3)]["sequence"] = 2**53 - 1
        self.assert_rejected(lines, "the gap is not the sequences published while away")

    def test_a_stale_book_for_another_reason_is_not_this_recovery(self):
        lines = copy.deepcopy(self.lines)
        lines[find(lines, type="book", state="stale")]["failure"] = "recovery timeout"
        self.assert_rejected(lines, "not a sequence gap")

    def test_a_recovered_book_that_differs_from_the_exchange_is_rejected(self):
        lines = copy.deepcopy(self.lines)
        stale = find(lines, type="book", state="stale")
        recovered = next(i for i in range(stale + 1, len(lines)) if lines[i].get("type") == "book"
                         and lines[i]["observer"] == "subscriber-tap")
        lines[recovered]["levels"][0]["quantity"] += 1
        self.assert_rejected(lines, "differs from the exchange's")

    def test_a_recovery_without_a_snapshot_is_rejected(self):
        lines = [line for line in self.lines if not (line.get("type") == "md" and line.get("stream") == "snapshot"
                                                     and line.get("snapshotId") == 2)]
        lines = copy.deepcopy(lines)
        seq = 0
        for previous, line in zip([None] + lines, lines):
            if line.get("type") == "md":
                seq += 1
                line["seq"] = seq
            if line.get("type") == "book" and "afterSeq" in line:
                if previous.get("type") == "md":
                    line["afterSeq"] = seq
                else:
                    del line["afterSeq"]  # its snapshot frames are gone
        self.assert_rejected(lines, "expected one snapshot between the gap and the recovery")

    def test_a_subscriber_that_ends_behind_the_exchange_is_rejected(self):
        lines = copy.deepcopy(self.lines)
        closed = find(lines, type="status", state="closed")
        lines.insert(closed, {"type": "book", "observer": "exchange-publisher", "state": "published", "sequence": 5,
                              "levels": []})
        self.assert_rejected(lines, "the subscriber ends at md seq 4 (synchronized), the exchange at 5")

    def test_edited_header_claims_and_logs_are_rejected(self):
        lines = copy.deepcopy(self.lines)
        lines[0]["verification"]["recoveredAt"] = 4
        self.assert_rejected(lines, "header verification claims differ")
        lines = copy.deepcopy(self.lines)
        lines[0]["run"]["logs"]["capture"] = lines[0]["run"]["logs"]["capture"].replace("gaps=1", "gaps=0")
        self.assert_rejected(lines, "the capture's own log disagrees")
        lines = copy.deepcopy(self.lines)
        lines[0]["run"]["origin"] = "synthetic"
        self.assert_rejected(lines, "recording is synthetic")

    def test_a_stale_script_is_rejected(self):
        path = os.path.join(self.temp.name, "stale.js")
        with open(BUNDLED_JS, encoding="utf-8") as file:
            text = file.read().replace("subscriber-tap", "subscriber-TAP", 1)
        with open(path, "w", encoding="utf-8") as file:
            file.write(text)
        result = run(PACKAGE, "verify", BUNDLED, "--js", path)
        self.assertEqual(result.returncode, 1)
        self.assertIn("is not generated from", result.stderr)

    def test_the_synthetic_fixture_has_the_recording_shape(self):
        # Same lines, apart from timestamps and the session's identifying header.
        def shape(path):
            return [{k: v for k, v in line.items() if k != "timeNs"} for line in load(path)[1:]]
        self.assertEqual(shape(SYNTHETIC), shape(BUNDLED))


class Capture(unittest.TestCase):
    def test_a_fresh_capture_is_verified_and_matches_the_bundled_recording(self):
        # Decided when run, not at import: --capture sets the variable in __main__.
        if not os.environ.get("HFT_MD_CAPTURE_BUILD"):
            self.skipTest("needs --capture BUILD (a real Aeron driver)")
        with tempfile.TemporaryDirectory() as temp:
            out = os.path.join(temp, "md.jsonl")
            result = run(PACKAGE, "capture", "--build", os.environ["HFT_MD_CAPTURE_BUILD"], "--out", out)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            verified = run(PACKAGE, "verify", out)
            self.assertEqual(verified.returncode, 0, verified.stderr)
            print(verified.stdout.strip())
            same = run(REPLAY_PACKAGE, "compare", BUNDLED, out)
            self.assertEqual(same.returncode, 0, same.stderr)


if __name__ == "__main__":
    capturing = "--capture" in sys.argv
    if capturing:
        position = sys.argv.index("--capture")
        os.environ["HFT_MD_CAPTURE_BUILD"] = sys.argv[position + 1]
        del sys.argv[position:position + 2]
    result = unittest.main(exit=False).result
    # With --capture, a skip is a failure: the capture is what was asked for.
    sys.exit(0 if result.wasSuccessful() and not (capturing and result.skipped) else 1)
