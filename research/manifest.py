"""Versioned run manifests for local research evidence."""
import hashlib
import json
from pathlib import Path
import tempfile

# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import require

MANIFEST = "manifest.json"
STATES = {"incomplete", "failed", "stress", "complete"}


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def atomic_json(path, value):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=f".{path.name}.",
                                         delete=False, mode="w") as stream:
            temporary = Path(stream.name)
            json.dump(value, stream, sort_keys=True, indent=2, allow_nan=False)
            stream.write("\n")
        temporary.replace(path)
    finally:
        if temporary:
            temporary.unlink(missing_ok=True)


def relative_file(root, name):
    path = Path(name)
    require(not path.is_absolute() and path.parts and ".." not in path.parts and
            path.as_posix() == name, f"unsafe artifact path: {name}")
    target = root
    for component in path.parts:
        target = target / component
        require(not target.is_symlink(), f"symlinked artifact: {name}")
    require(target.is_file(), f"missing or unsafe artifact: {name}")
    return target


def artifacts(root):
    files = {}
    for path in sorted(root.rglob("*")):
        name = path.relative_to(root).as_posix()
        require(not path.is_symlink(), f"symlinked artifact: {name}")
        if path.is_file():
            if name != MANIFEST:
                files[name] = digest(relative_file(root, name))
    return files


def begin(root, identity):
    root.mkdir()
    record = {**identity, "format": 1, "runId": root.name, "state": "incomplete"}
    atomic_json(root / MANIFEST, record)
    return record


def finish(root, record, state, **fields):
    require(state in STATES - {"incomplete"}, "invalid final manifest state")
    require(load(root)["state"] == "incomplete", "run was already finalized")
    final = {**record, **fields, "state": state, "artifacts": artifacts(root)}
    atomic_json(root / MANIFEST, final)
    return final


def load(root):
    record = json.loads(relative_file(root, MANIFEST).read_text())
    require(isinstance(record, dict) and type(record.get("format")) is int and
            record["format"] == 1, "unknown manifest format")
    state = record.get("state")
    require(record.get("runId") == root.name and isinstance(state, str) and state in STATES,
            "manifest identity or state mismatch")
    if record["state"] != "incomplete":
        files = record.get("artifacts")
        require(isinstance(files, dict) and files, "empty manifest inventory")
        for name, expected in files.items():
            require(digest(relative_file(root, name)) == expected, f"artifact changed: {name}")
        require(artifacts(root) == files, "artifact inventory changed")
    return record
