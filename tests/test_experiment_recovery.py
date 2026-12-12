import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from experiment_recovery import Recovery, process_start


class RecoveryTest(unittest.TestCase):
    def test_start_failure_preserves_baseline(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            recovery = Recovery(output)
            recovery.begin(("yield", 64), ("spin", 32))
            with (output / "trial.log").open("w") as log:
                result = recovery.launch(["bash", "-c", "exit 17"], output, os.environ, log)
            self.assertEqual(result, 17)
            self.assertEqual(recovery.read()["baseline"], ["yield", 64])
            self.assertIsNone(recovery.read()["pid"])

    def test_timeout_keeps_recovery_pending(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            recovery = Recovery(output)
            recovery.begin(("yield", 64), ("spin", 32))
            with (output / "trial.log").open("w") as log:
                with self.assertRaises(subprocess.TimeoutExpired):
                    recovery.launch(["sleep", "30"], output, os.environ, log, timeout=0.1)
            self.assertEqual(recovery.read()["baseline"], ["yield", 64])
            self.assertIsNone(recovery.read()["pid"])

    def test_restart_stops_only_owned_process(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            with subprocess.Popen(["sleep", "30"], start_new_session=True) as trial:
                recovery = Recovery(output)
                recovery.begin(("yield", 64), ("spin", 32))
                state = recovery.read() | {"pid": trial.pid, "start": process_start(trial.pid)}
                recovery.save(state)
                second = Recovery(output)
                second.stop(state | {"boot": "a different boot"})
                self.assertIsNone(trial.poll())
                second.stop(second.read())
                self.assertIn(trial.wait(timeout=2), (-signal.SIGTERM, -signal.SIGKILL))


if __name__ == "__main__":
    unittest.main()
