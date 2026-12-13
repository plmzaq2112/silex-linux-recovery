"""Raw IMG gates and actual write/readback against temporary disk fixtures."""
from contextlib import nullcontext, redirect_stdout
import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "overlay/usr/local/lib/silex"))
import image_tools as images
from file_tools import identity


class ImageToolsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.directory = Path(cls.temporary.name)
        cls.boot = cls.directory / "arbitrary-name.img"
        payload = bytearray(6144)
        payload[:8] = b"ANDROID!"
        for offset, value in ((8, 512), (16, 512), (36, 2048)):
            struct.pack_into("<I", payload, offset, value)
        cls.boot.write_bytes(payload)
        subprocess.run([sys.executable, str(ROOT / "scripts/avbtool.py"), "add_hash_footer",
                        "--image", str(cls.boot), "--partition_name", "boot", "--partition_size", str(images.CAPACITY),
                        "--hash_algorithm", "sha256"], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_valid_raw_boot_and_explicit_target_whitelist(self):
        with self.boot.open("rb") as source:
            self.assertEqual(images.validate(source, "boot"), 0)
            for target in ("", "recovery", "super", "../boot", "nvram"):
                with self.assertRaisesRegex(ValueError, "not enabled"):
                    images.validate(source, target)

    def test_truncation_layout_digest_and_footer_bounds_rejected(self):
        original = self.boot.read_bytes()
        variants = [original[:-1]]
        for offset, change in ((0, b"NOTBOOT!"), (36, struct.pack("<I", 3)),
                               (40, struct.pack("<I", 4)), (2048, b"x"),
                               (images.CAPACITY - 64 + 20, struct.pack(">Q", images.CAPACITY))):
            altered = bytearray(original)
            altered[offset:offset + len(change)] = change
            variants.append(altered)
        for altered in variants:
            with self.subTest(length=len(altered)), self.assertRaises(ValueError):
                images.validate(io.BytesIO(altered), "boot")
        altered = original.replace(b"boot", b"reco", 1)
        with self.assertRaisesRegex(ValueError, "target"):
            images.validate(io.BytesIO(altered), "boot")

    def test_review_identity_and_check_only_never_open_write_targets(self):
        with patch.object(images, "installation_lock", return_value=nullcontext()), \
             patch.object(images, "task_session", return_value=nullcontext()), \
             patch.object(images, "open_device") as device, redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(ValueError, "changed after review"):
                images.run(str(self.boot), "boot", "stale", check=True)
            images.run(str(self.boot), "boot", identity(self.boot.stat()), check=True)
            device.assert_not_called()

    def test_confirmation_then_write_readback_and_recovery_preservation(self):
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / "boot.disk"
            recovery = Path(temporary) / "recovery.disk"
            for path in (target, recovery):
                with path.open("wb") as stream:
                    stream.truncate(images.CAPACITY)
            before = recovery.read_bytes()
            events = []
            def open_device(stack, label, index, capacity, write=False):
                events.append(label)
                self.assertIn("confirmed", events)
                self.assertEqual((index, capacity, write), (33 if label == "boot" else 2, images.CAPACITY, label == "boot"))
                return stack.enter_context((target if label == "boot" else recovery).open("r+b" if write else "rb"))
            with patch.object(images, "installation_lock", return_value=nullcontext()), \
                 patch.object(images, "task_session", return_value=nullcontext()), \
                 patch.object(images, "open_device", side_effect=open_device), \
                 patch.object(images, "wait_confirmation", side_effect=lambda: events.append("confirmed")), \
                 redirect_stdout(io.StringIO()):
                with patch.object(images, "stream_image", side_effect=lambda source, destination, progress: destination.write(b"bad")):
                    with self.assertRaisesRegex(ValueError, "readback mismatch"):
                        images.run(str(self.boot), "boot", identity(self.boot.stat()), confirm=True)
                self.assertEqual(recovery.read_bytes(), before)
                # Retry from the original image, matching the documented recovery path.
                images.run(str(self.boot), "boot", identity(self.boot.stat()), confirm=True)
            self.assertEqual(target.read_bytes(), self.boot.read_bytes())
            self.assertEqual(recovery.read_bytes(), before)
