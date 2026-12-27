"""Regression checks for Android OTA streaming and interruption recovery."""

from contextlib import redirect_stdout
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock, call
from types import SimpleNamespace
import os
import zipfile

import brotli

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
import android_ota as ota
from android_lp import BLOCK, build_layout


class AndroidOtaTests(unittest.TestCase):
    def test_double_wipe_rejects_incompatible_modes_before_device_access(self):
        with patch.object(ota, "open_device") as opened, patch.dict(os.environ, {"SILEX_REQUIRE_CONFIRM": "0"}):
            for check, replace, format_data in ((True, False, True), (False, True, True), (False, False, False)):
                with self.subTest(check=check, replace=replace, format_data=format_data):
                    with self.assertRaisesRegex(ValueError, "requires an Android clean install"):
                        ota._run_archive(None, check, replace, format_data, wipe_cache=True)
            with self.assertRaisesRegex(ValueError, "requires final on-device confirmation"):
                ota._run_archive(None, False, False, True, wipe_cache=True)
            opened.assert_not_called()

    def test_format_preparation_refuses_zip_on_userdata_before_unmount(self):
        archive = SimpleNamespace(fp=SimpleNamespace(sideload_source=False, fileno=lambda: 12))
        with patch.object(ota, "open_device", return_value=SimpleNamespace(fileno=lambda: 11)), \
             patch.object(ota.os, "fstat", side_effect=[SimpleNamespace(st_rdev=99), SimpleNamespace(st_dev=99)]), \
             patch.object(ota, "mounts") as mounted, patch.object(ota.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "Move the OTA ZIP off userdata"):
                ota.prepare_userdata_format(archive)
            mounted.assert_not_called()
            run.assert_not_called()

    def test_format_preparation_unmounts_device_aliases_for_sideload(self):
        archive = SimpleNamespace(fp=SimpleNamespace(sideload_source=True))
        number = os.makedev(179, 41)
        with patch.object(ota, "open_device", return_value=SimpleNamespace(fileno=lambda: 11)), \
             patch.object(ota.os, "fstat", return_value=SimpleNamespace(st_rdev=number)), \
             patch.object(ota, "mounts", side_effect=[[('/mnt/data', ['rw']), ('/mnt/data/bind', ['rw'])], []]), \
             patch.object(ota.subprocess, "run") as run:
            ota.prepare_userdata_format(archive)
            self.assertEqual(run.call_args_list, [call(["umount", "/mnt/data/bind"], check=True), call(["umount", "/mnt/data"], check=True)])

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

    def test_format_failure_keeps_boot_and_recovery_then_allows_retry(self):
        self.check_interrupted_install("format")

    def test_bad_readback_keeps_boot_and_recovery_then_allows_retry(self):
        self.check_interrupted_install("readback")

    def test_retry_after_each_logical_partition_write_failure(self):
        for name in sorted(ota.DYNAMIC):
            with self.subTest(partition=name):
                self.check_interrupted_install(name)

    def test_retry_after_each_other_physical_image_write_failure(self):
        for name in ota.IMAGES:
            if name != "boot":
                with self.subTest(partition=name):
                    self.check_interrupted_install(name)

    def test_double_wipe_retries_after_cache_format_failure(self):
        self.check_interrupted_install("cache-format")

    def check_interrupted_install(self, interrupted_target):
        # Run the production write loop against regular files, with a torn
        # write injected at a specific offset. No device paths are opened.
        with tempfile.TemporaryDirectory() as temp, redirect_stdout(io.StringIO()):
            directory = Path(temp)
            dynamic = ["system", "vendor", "product", "odm", "system_ext"]
            prefix, partitions = build_layout("main", len(dynamic) * BLOCK, {name: BLOCK for name in dynamic})
            payloads = {name: (name.encode() * BLOCK)[:BLOCK] for name in (*dynamic, *ota.IMAGES)}
            expected = {name: hashlib.sha256(data).digest() for name, data in payloads.items()}
            vendor = directory / "vendor-payload"
            vendor.write_bytes(payloads["vendor"])
            package = directory / "package.zip"
            with zipfile.ZipFile(package, "w") as archive:
                for name in dynamic:
                    if name != "vendor":
                        archive.writestr(name + ".new.dat.br", brotli.compress(payloads[name]))
                for name in ota.IMAGES:
                    archive.writestr(name + ".img", payloads[name])

            fixtures = {name: directory / name for name in ("super", "recovery", "userdata", "cache", *ota.IMAGES)}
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
            corrupt_readback = interrupted_target == "readback"

            def interrupted_write(target, data):
                nonlocal corrupt_readback
                if corrupt_readback and Path(target.name).name == "super" and target.tell() == partitions[0].offset:
                    offset = target.tell()
                    original_write(target, data)
                    end = target.tell()
                    target.seek(offset)
                    original_write(target, b"\xff")
                    target.seek(end)
                    corrupt_readback = False
                    return
                if Path(target.name).name == interrupted_target and target.tell() == 0:
                    original_write(target, data[:len(data) // 2])
                    raise OSError("simulated interruption after a partial write")
                if interrupted_target in dynamic and Path(target.name).name == "super" and target.tell() == next(part.offset for part in partitions if part.name == interrupted_target):
                    original_write(target, data[:len(data) // 2])
                    raise OSError("simulated interruption during logical partition write")
                original_write(target, data)

            ranges = {name: [(0, BLOCK)] for name in dynamic}
            format_pending_failure = interrupted_target == "format"
            cache_pending_failure = interrupted_target == "cache-format"
            format_commands = []
            def format_fixture(command, **kwargs):
                nonlocal format_pending_failure, cache_pending_failure
                format_commands.append(command[0])
                if command[0] == "mkfs.ext4":
                    self.assertEqual(command[-1], "/dev/mmcblk0p40")
                    self.assertTrue(fixtures["boot"].read_bytes().startswith(b"original"))
                    if cache_pending_failure:
                        cache_pending_failure = False
                        raise OSError("simulated interruption during cache format")
                    with fixtures["cache"].open("r+b") as output:
                        output.seek(1080)
                        output.write(b"\x53\xef")
                    return SimpleNamespace(returncode=0)
                self.assertEqual(command[0], "mkfs.f2fs")
                if format_pending_failure:
                    format_pending_failure = False
                    with fixtures["userdata"].open("r+b") as output:
                        output.seek(1024)
                        output.write(b"bad!")
                    raise OSError("simulated interruption during format")
                with fixtures["userdata"].open("r+b") as output:
                    output.seek(1024)
                    output.write(b"\x10\x20\xf5\xf2")
                return SimpleNamespace(returncode=0)
            with zipfile.ZipFile(package) as archive, patch.object(ota, "open_device", open_fixture), \
                 patch.object(ota, "prepare_userdata_format"), \
                 patch.object(ota, "mounts", return_value=[]), \
                 patch.object(ota.shutil, "which", return_value="/fixture/mkfs.f2fs"), \
                 patch.object(ota.subprocess, "run", side_effect=format_fixture):
                double_wipe = interrupted_target == "cache-format"
                args = archive, not double_wipe, interrupted_target in ("format", "cache-format"), prefix, partitions, ranges, vendor, expected
                if double_wipe:
                    with fixtures["super"].open("r+b") as output:
                        output.seek(4096)
                        output.write(b"gDla")
                with patch.object(ota, "write_all", interrupted_write):
                    expected_error = ValueError if interrupted_target == "readback" else OSError
                    expected_message = "readback mismatch" if interrupted_target == "readback" else "simulated interruption"
                    with self.assertRaisesRegex(expected_error, expected_message):
                        ota.install_archive(*args, wipe_cache=double_wipe)
                self.assertEqual(recovery_before, recovery_hash())
                if interrupted_target != "boot":
                    self.assertTrue(fixtures["boot"].read_bytes().startswith(b"original"))
                ota.install_archive(*args, wipe_cache=double_wipe)
                if double_wipe:
                    self.assertEqual(format_commands, ["mkfs.f2fs", "mkfs.ext4"] * 2)

            super_data = fixtures["super"].read_bytes()
            self.assertEqual(prefix, super_data[:len(prefix)])
            for part in partitions:
                self.assertEqual(payloads[part.name], super_data[part.offset:part.offset + part.size])
            for name in ota.IMAGES:
                self.assertEqual(payloads[name], fixtures[name].read_bytes())
            self.assertEqual(recovery_before, recovery_hash())

    def test_release_vendor_writes_vendor_first_and_frees_temp_before_system(self):
        with tempfile.TemporaryDirectory() as temp, redirect_stdout(io.StringIO()):
            directory = Path(temp)
            dynamic = ["system", "vendor"]
            prefix, partitions = build_layout("main", len(dynamic) * BLOCK, {name: BLOCK for name in dynamic})
            payloads = {name: (name.encode() * BLOCK)[:BLOCK] for name in (*dynamic, *ota.IMAGES)}
            expected = {name: hashlib.sha256(data).digest() for name, data in payloads.items()}
            vendor = directory / "vendor-staged.img"
            vendor.write_bytes(payloads["vendor"])
            package = directory / "package.zip"
            with zipfile.ZipFile(package, "w") as archive:
                archive.writestr("system.new.dat.br", brotli.compress(payloads["system"]))
                for name in ota.IMAGES:
                    archive.writestr(name + ".img", payloads[name])
            fixtures = {name: directory / name for name in ("super", "recovery", *ota.IMAGES)}
            for file in fixtures.values():
                file.write_bytes(bytes(BLOCK))
            with fixtures["recovery"].open("r+b") as recovery:
                recovery.truncate(64 << 20)

            def open_fixture(stack, label, index, capacity, write=False):
                return stack.enter_context(fixtures[label].open("r+b" if write else "rb", buffering=0))

            vendor_exists_during_system = None
            original_copy = ota.copy_blocks

            def spy_copy(archive, name, ranges, output=None, base=0, progress=None):
                nonlocal vendor_exists_during_system
                if name == "system.new.dat.br":
                    vendor_exists_during_system = vendor.exists()
                return original_copy(archive, name, ranges, output, base, progress)

            ranges = {name: [(0, BLOCK)] for name in dynamic}
            with zipfile.ZipFile(package) as archive, patch.object(ota, "open_device", open_fixture), \
                 patch.object(ota, "copy_blocks", side_effect=spy_copy):
                ota.install_archive(archive, True, False, prefix, partitions, ranges, vendor, expected, release_vendor=True)
            self.assertIs(vendor_exists_during_system, False)
            self.assertFalse(vendor.exists())


if __name__ == "__main__":
    unittest.main()
