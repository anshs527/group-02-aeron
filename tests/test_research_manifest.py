from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from research_manifest import atomic_json, begin, finish, load, relative_file


class ManifestTest(unittest.TestCase):
    def test_identity_and_mutation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "trial"
            record = begin(root, {"seed": 22})
            self.assertEqual(load(root)["state"], "incomplete")
            with self.assertRaises(FileExistsError):
                begin(root, {})
            (root / "metadata.txt").write_text("original\n")
            finish(root, record, "complete", exit=0)
            self.assertEqual(load(root)["seed"], 22)
            with self.assertRaises(ValueError):
                finish(root, record, "complete", exit=0)
            (root / "metadata.txt").write_text("modified\n")
            with self.assertRaisesRegex(ValueError, "artifact changed"):
                load(root)

    def test_unsafe_path_and_atomic_error(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "trial"
            begin(root, {})
            with self.assertRaises(ValueError):
                relative_file(root, "../outside")
            with self.assertRaises(ValueError):
                atomic_json(root / "manifest.json", {"value": float("nan")})
            self.assertEqual(load(root)["state"], "incomplete")
            self.assertEqual(len(list(root.iterdir())), 1)

    def test_malformed_state_and_symlinked_directory(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory) / "trial"
            begin(root, {})
            (root / "real").mkdir()
            (root / "real/result").write_text("evidence")
            (root / "alias").symlink_to("real", target_is_directory=True)
            with self.assertRaisesRegex(ValueError, "symlinked artifact"):
                relative_file(root, "alias/result")
            atomic_json(root / "manifest.json", {"format": 1, "runId": "trial", "state": []})
            with self.assertRaisesRegex(ValueError, "identity or state mismatch"):
                load(root)
