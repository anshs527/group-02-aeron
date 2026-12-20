"""Synthetic-test-only counter identity and reset cases."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_transport import deltas, positions, udp_observations


def snapshot(ns, publication=10, subscription=8, start=1, stream=2001):
    return {
        "monotonicNs": ns, "processes": {"driver": {"pid": 31, "startTicks": start}},
        "aeron": {"rows": [
            f"12\t1\t1\t30\t2001\t{publication}\taeron:ipc",
            f"4\t2\t2\t30\t{stream}\t{subscription}\taeron:ipc",
        ]},
    }


class TransportTest(unittest.TestCase):
    def test_position_identity_and_positive_gap(self):
        self.assertEqual(positions(snapshot(10)["aeron"]["rows"])[0]["sampledPositionGapBytes"], 2)
        self.assertEqual(positions(snapshot(10, stream=2002)["aeron"]["rows"]), [])
        self.assertEqual(positions(snapshot(10, subscription=11)["aeron"]["rows"]), [])

    def test_avoid_stale_reset_and_pid_reuse_differences(self):
        before = snapshot(10)
        self.assertEqual(deltas(before, snapshot(11, publication=20, subscription=13))
                         ["changes"][0]["subscriberDeltaBytes"], 5)
        for after in (snapshot(10), snapshot(11, start=2),
                      snapshot(11, publication=5, subscription=3)):
            with self.subTest(after=after):
                self.assertIn("unavailable", deltas(before, after))

    def test_udp_observations_match_across_drivers_not_interfaces(self):
        sender = ["2\t31\t2\t99\t2001\t100\taeron:udp?endpoint=127.0.0.1:6010|interface=127.0.0.1"]
        subscriber = ["4\t18\t8\t99\t2001\t112\taeron:udp?endpoint=127.0.0.1:6010|interface=127.0.0.2"]
        matched = udp_observations(sender, subscriber)
        self.assertEqual(matched[0]["asynchronousPositionDeltaBytes"], -12)
        self.assertEqual(udp_observations(sender, [subscriber[0].replace("\t99\t", "\t98\t")]), [])
        self.assertEqual(udp_observations(sender, subscriber + subscriber), [])
