#!/usr/bin/env python3
"""Package the tested development image without rebuilding or publishing it."""
import hashlib
import json
from pathlib import Path
import zipfile

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "dist/ui-idle-development"
EXPECTED = "bb5096b039ebca3df13089c9d9e8c26ef3f52644151bbee17bf534c92cd932a2"

def sha256(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()

image = OUTPUT / "recovery.img"
assert image.stat().st_size == 67108864 and sha256(image) == EXPECTED
assert (OUTPUT / "recovery.img.sha256").read_text().split()[0] == EXPECTED
validation = json.loads((OUTPUT / "validation-record.json").read_text())
assert validation["recovery_sha256"] == EXPECTED
assert validation["host_python_tests"] == {"passed": 56, "failed": 0, "log": "final-python-tests.log"}

files = {
    "recovery.img": image,
    "recovery.img.sha256": OUTPUT / "recovery.img.sha256",
    "validation-record.json": OUTPUT / "validation-record.json",
    "README.md": ROOT / "docs/UI-HANDOFF.md",
    "UI-ACCEPTANCE.md": ROOT / "docs/UI-ACCEPTANCE.md",
    "UI-DEVELOPMENT.md": ROOT / "docs/UI-DEVELOPMENT.md",
    "BUILD.md": ROOT / "docs/BUILD.md",
    "TASK-PROTOCOL.md": ROOT / "docs/TASK-PROTOCOL.md",
    "licenses/inter/OFL.txt": ROOT / "overlay/usr/share/licenses/inter/OFL.txt",
}
manifest = {name: {"bytes": path.stat().st_size, "sha256": sha256(path)} for name, path in files.items()}
archive_path = OUTPUT / "silex-recovery-ui-development-20261213.zip"
with zipfile.ZipFile(archive_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
    for name, path in files.items():
        archive.write(path, name)
    archive.writestr("manifest.json", json.dumps(manifest, indent=2) + "\n")
with zipfile.ZipFile(archive_path) as archive:
    assert archive.testzip() is None
    for name, entry in manifest.items():
        with archive.open(name) as source:
            assert hashlib.file_digest(source, "sha256").hexdigest() == entry["sha256"]
digest = sha256(archive_path)
archive_path.with_name(archive_path.name + ".sha256").write_text(digest + "  " + archive_path.name + "\n")
print(f"Packaged and checked {archive_path.name} ({archive_path.stat().st_size} bytes), SHA256 {digest}")
