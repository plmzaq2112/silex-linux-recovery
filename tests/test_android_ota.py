"""Regression checks for Android OTA streaming and interruption recovery."""

from contextlib import redirect_stdout
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import brotli

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
import android_ota as ota
from android_lp import BLOCK, build_layout


class AndroidOtaTests(unittest.TestCase):
    def test_brotli_drains_pending_output_at_end_of_stream(self):
        data = bytes(5 * 1024 * 1024)
        package = io.BytesIO()
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("system.new.dat.br", brotli.compress(data))
        target = io.BytesIO()
        with zipfile.ZipFile(package) as archive:
            digest = ota.copy_blocks(archive, "system.new.dat.br", [(0, len(data))], target)
        self.assertEqual(hashlib.sha256(data).digest(), digest)
        self.assertEqual(data, target.getvalue())

    def test_brotli_rejects_truncated_stream(self):
        compressed = brotli.compress(bytes(5 * 1024 * 1024))
        package = io.BytesIO()
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("system.new.dat.br", compressed[:-1])
        with zipfile.ZipFile(package) as archive:
            with self.assertRaises((ValueError, brotli.error)):
                ota.copy_blocks(archive, "system.new.dat.br", [(0, 5 * 1024 * 1024)])

    def test_restart_after_interrupted_super_metadata(self):
        self.check_interrupted_install("super")

    def test_restart_after_interrupted_boot_write(self):
        self.check_interrupted_install("boot")

    def check_interrupted_install(self, interrupted_target):
        # Run the production write loop against regular files, with a torn
        # write injected at a specific offset. No device paths are opened.
        with tempfile.TemporaryDirectory() as temp, redirect_stdout(io.StringIO()):
            directory = Path(temp)
            prefix, partitions = build_layout("main", 2 * BLOCK, {"system": BLOCK, "vendor": BLOCK})
            payloads = {name: (name.encode() * BLOCK)[:BLOCK] for name in ("system", "vendor", *ota.IMAGES)}
            expected = {name: hashlib.sha256(data).digest() for name, data in payloads.items()}
            vendor = directory / "vendor-payload"
            vendor.write_bytes(payloads["vendor"])
            package = directory / "package.zip"
            with zipfile.ZipFile(package, "w") as archive:
                archive.writestr("system.new.dat.br", brotli.compress(payloads["system"]))
                for name in ota.IMAGES:
                    archive.writestr(name + ".img", payloads[name])

            fixtures = {name: directory / name for name in ("super", "recovery", *ota.IMAGES)}
            for file in fixtures.values():
                file.write_bytes(b"original".ljust(BLOCK, b"\0"))
            with fixtures["recovery"].open("r+b") as recovery:
                recovery.truncate(64 << 20)

            def recovery_hash():
                with fixtures["recovery"].open("rb") as recovery:
                    return hashlib.file_digest(recovery, "sha256").digest()

            recovery_before = recovery_hash()

            def open_fixture(stack, label, index, capacity, write=False):
                self.assertFalse(label == "recovery" and write)
                return stack.enter_context(fixtures[label].open("r+b" if write else "rb", buffering=0))

            original_write = ota.write_all

            def interrupted_write(target, data):
                if Path(target.name).name == interrupted_target and target.tell() == 0:
                    original_write(target, data[:len(data) // 2])
                    raise OSError("simulated interruption after a partial write")
                original_write(target, data)

            ranges = {"system": [(0, BLOCK)], "vendor": [(0, BLOCK)]}
            with zipfile.ZipFile(package) as archive, patch.object(ota, "open_device", open_fixture):
                args = archive, True, False, prefix, partitions, ranges, vendor, expected
                with patch.object(ota, "write_all", interrupted_write):
                    with self.assertRaisesRegex(OSError, "simulated interruption"):
                        ota.install_archive(*args)
                self.assertEqual(recovery_before, recovery_hash())
                if interrupted_target == "super":
                    self.assertTrue(fixtures["boot"].read_bytes().startswith(b"original"))
                ota.install_archive(*args)

            super_data = fixtures["super"].read_bytes()
            self.assertEqual(prefix, super_data[:len(prefix)])
            for part in partitions:
                self.assertEqual(payloads[part.name], super_data[part.offset:part.offset + part.size])
            for name in ota.IMAGES:
                self.assertEqual(payloads[name], fixtures[name].read_bytes())
            self.assertEqual(recovery_before, recovery_hash())


if __name__ == "__main__":
    unittest.main()
