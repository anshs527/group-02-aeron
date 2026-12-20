import errno
from pathlib import Path
import tempfile
import unittest

import sys
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))

from research_preflight import cpu_quota, memory_headroom, probe, read, storage_directory


class PreflightTest(unittest.TestCase):
    def test_inherited_limit(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc, cgroup = root / "proc", root / "cgroup"
            (proc / "self").mkdir(parents=True)
            (cgroup / "parent/child").mkdir(parents=True)
            (proc / "self/cgroup").write_text("0::/parent/child\n")
            (cgroup / "parent/cpu.max").write_text("50000 100000\n")
            (cgroup / "parent/child/cpu.max").write_text("max 100000\n")
            self.assertEqual(cpu_quota(proc, cgroup), {"value": 0.5})
            (cgroup / "parent/memory.max").write_text("2048\n")
            (cgroup / "parent/memory.current").write_text("1998\n")
            self.assertEqual(memory_headroom(proc, cgroup), {"value": 50})

    def test_missing(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertIsNone(read(root / "absent")["value"])
            self.assertIsNone(cpu_quota(root, root)["value"])

    def test_missing_output_uses_existing_parent_without_creating_it(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            output = root / "new" / "campaign"
            self.assertEqual(storage_directory(output), root)
            self.assertFalse(output.parent.exists())

    def test_permission_and_dry_run(self):
        def denied():
            raise PermissionError(errno.EACCES, "permission denied")

        self.assertEqual(probe(denied, True), {"value": None, "reason": "dry run"})
        self.assertEqual(probe(denied, False), {"value": False, "reason": "permission denied"})
