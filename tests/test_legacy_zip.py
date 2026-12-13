"""The legacy root installer must keep the flash lock through child exit."""
from contextlib import contextmanager
from pathlib import Path
import hashlib
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
import legacy_zip


class LegacyInstallerTests(unittest.TestCase):
    def test_all_package_types_verify_and_execute_bounded_fixture(self):
        # Exercise the real metadata/hash checks and subprocess adapter. The
        # deliberately benign installer writes only inside its test directory.
        required = {"full": ["boot.img", "rootfs.sqsh", "modules.sqsh", "firmware.sqsh"],
                    "base": ["rootfs.sqsh"], "kernel": ["boot.img", "modules.sqsh"], "wipe": []}
        keys = {"boot.img": "BOOT", "rootfs.sqsh": "ROOTFS", "modules.sqsh": "MODULES", "firmware.sqsh": "FIRMWARE"}
        for kind, members in required.items():
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                marker = directory / "executed"
                package = directory / (kind + ".zip")
                manifest = ["DEVICE=dandelion", "PACK_TYPE=" + kind, "VERSION=adapter-test"]
                with zipfile.ZipFile(package, "w", compression=zipfile.ZIP_DEFLATED) as archive:
                    for member in members:
                        if member == "boot.img":
                            payload = bytearray(64 << 20)
                            payload[:8] = b"ANDROID!"
                            payload[-64:-60] = b"AVBf"
                        else:
                            payload = ("test " + member).encode()
                        archive.writestr(member, payload)
                        manifest.append("SHA256_" + keys[member] + "=" + hashlib.sha256(payload).hexdigest())
                    archive.writestr("manifest.env", "\n".join(manifest) + "\n")
                    archive.writestr("META-INF/com/google/android/update-binary",
                        "#!/bin/sh\nset -eu\ntest \"$1\" = 3\ntest \"$2\" = 1\nprintf '%s' \"$3\" > " + shlex.quote(str(marker)) + "\n")
                @contextmanager
                def lock():
                    yield
                with patch.object(legacy_zip, "installation_lock", lock), \
                     patch("task_state.inherited_task", return_value=True):
                    legacy_zip.run(str(package))
                self.assertEqual(marker.read_text(), str(package))

    def test_child_failure_propagates_before_lock_release_and_temp_cleanup(self):
        events = []
        @contextmanager
        def lock():
            events.append("locked")
            try:
                yield
            finally:
                events.append("unlocked")
        paths = []
        def child(command, **kwargs):
            self.assertEqual(events, ["locked"])
            paths.append(Path(command[0]))
            self.assertEqual(paths[0].read_text(), "installer fixture")
            raise subprocess.CalledProcessError(7, command)
        with tempfile.TemporaryDirectory() as temporary:
            package = Path(temporary) / "fixture.zip"
            with zipfile.ZipFile(package, "w") as archive:
                archive.writestr("META-INF/com/google/android/update-binary", "installer fixture")
            with patch.object(legacy_zip, "installation_lock", lock), \
                 patch("task_state.inherited_task", return_value=True), \
                 patch.object(legacy_zip, "describe", return_value={"fields": {}}), \
                 patch.object(legacy_zip, "verify_silex"), \
                 patch.object(legacy_zip.subprocess, "run", side_effect=child):
                with self.assertRaises(subprocess.CalledProcessError):
                    legacy_zip.run(str(package))
        self.assertEqual(events, ["locked", "unlocked"])
        self.assertFalse(paths[0].parent.exists())
