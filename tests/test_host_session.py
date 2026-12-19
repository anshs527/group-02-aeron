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
