"""Read-only session API, lifecycle and replay tests without VM dependencies."""
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from urllib.request import urlopen

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import host_session
import replay_live


class SessionTest(unittest.TestCase):
    def test_read_only_snapshot_and_failure(self):
        hub = replay_live.Hub(10, 2, None)
        state = dict(schema=1, state="running", run="hft-12345678")
        with host_session.serve(state, hub, port=0) as server:
            try:
                endpoint = f"http://127.0.0.1:{server.server_port}/session"
                for phase in ("running", "failed", "stopped"):
                    state["state"] = phase
                    with urlopen(endpoint, timeout=2) as response:
                        self.assertEqual(response.headers["Cache-Control"], "no-store")
                        self.assertEqual(json.load(response), dict(state, transport=[]))
            finally:
                server.shutdown()

    def test_position_matching_requires_current_unique_identity(self):
        send = dict(kind=2, endpoint="192.0.2.1:18001", stream=2001, session="42", position=4096)
        receive = dict(send, kind=5, position=3072)
        host = dict(receivedMs=5000, positions=[send])
        guest = dict(receivedMs=5050, positions=[receive])
        match = host_session.transport_positions(host, guest)
        self.assertEqual(match[0]["backlogBytes"], 1024)
        self.assertEqual(host_session.transport_positions(host, dict(guest, receivedMs=7000)), [])
        self.assertEqual(host_session.transport_positions(
            host, dict(guest, positions=[dict(receive, session="43")])), [])
        self.assertEqual(host_session.transport_positions(host, dict(guest, positions=[receive] * 2)), [])
        self.assertIsNone(host_session.transport_positions(
            host, dict(guest, positions=[dict(receive, position=8192)]))[0]["backlogBytes"])

    def test_saved_distribution_validates_path_and_keeps_bucket_counts(self):
        with tempfile.TemporaryDirectory() as tmp:
            sessions = Path(tmp)
            result = sessions / "hft-12345678/trial/first-results"
            result.mkdir(parents=True)
            (result / "histograms.txt").write_text(
                "histogram=ack.accepted totalCount=5\n5 2\n6 3\nend\n")
            with patch.object(host_session, "SESSIONS", sessions):
                self.assertEqual(host_session.ack_distribution("hft-12345678"), [[4, 8, 5]])
                self.assertIsNone(host_session.ack_distribution("../outside"))
                self.assertIsNone(host_session.ack_distribution("hft-87654321"))

    def test_stop_scoped_to_selected_run_and_idempotent(self):
        with tempfile.TemporaryDirectory() as tmp:
            sessions = Path(tmp)
            for name in ("hft-12345678", "hft-87654321"):
                directory = sessions / name
                directory.mkdir()
                (directory / "session.json").write_text('{"state":"running"}')
            with patch.object(host_session, "SESSIONS", sessions):
                with patch.object(sys, "argv", ["host_session.py", "stop", "hft-12345678"]):
                    host_session.main()
                    host_session.main()
                self.assertTrue((sessions / "hft-12345678/stop").exists())
                self.assertFalse((sessions / "hft-87654321/stop").exists())
                with patch.object(sys, "argv", ["host_session.py", "view", "../outside"]):
                    with self.assertRaises(SystemExit):
                        host_session.main()


if __name__ == "__main__":
    unittest.main()
