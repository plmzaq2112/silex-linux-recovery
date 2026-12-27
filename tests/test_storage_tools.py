"""Guard offline checks by device number and verify nonwriting fsck behavior."""
import hashlib
import io
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
import storage_tools


class StorageToolsTests(unittest.TestCase):
    def test_f2fs_inline_mount_fallback_stays_readonly(self):
        for result in (0, 32):
            with self.subTest(result=result), patch.object(storage_tools.subprocess, "run") as run:
                run.return_value.returncode = result
                options = storage_tools.mount_storage("/dev/userdata", "/mnt/data", "f2fs", True, True)
                self.assertEqual(run.call_args_list[0].args[0][4], "ro,nodev,nosuid,noexec,norecovery,inlinecrypt")
                if result:
                    self.assertEqual(run.call_count, 2)
                    self.assertEqual(run.call_args.args[0][4], "ro,nodev,nosuid,noexec,norecovery")
                    self.assertTrue(run.call_args.kwargs["check"])
                else:
                    self.assertEqual(run.call_count, 1)
                    self.assertTrue(options.endswith(",inlinecrypt"))

    def test_mount_aliases_and_escaped_paths_remain_busy(self):
        text = "22 1 179:41 / /mnt/data rw,noatime - f2fs /dev/alias rw\n23 1 179:41 /a /tmp/some\\040path ro - f2fs /dev/other ro"
        mounted = storage_tools.mounts("179:41", text)
        self.assertEqual(mounted[1][0], "/tmp/some path")
        with self.assertRaisesRegex(ValueError, "Unmount first"):
            storage_tools.ensure_offline("179:41", [], mounted)
        with self.assertRaisesRegex(ValueError, "held by mappings"):
            storage_tools.ensure_offline("179:38", ["dm-0"], [])

    def test_unknown_targets_and_logical_containers_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "outside the device profile"):
            storage_tools.operate("fs-repair", "recovery")
        image = bytearray(8192)
        image[4096:4100] = b"gDla"
        with self.assertRaisesRegex(ValueError, "logical partition container"):
            storage_tools.filesystem(io.BytesIO(image))

    def test_checker_parameters_distinguish_readonly_and_repair(self):
        with patch.object(storage_tools.shutil, "which", side_effect=lambda name: "/sbin/" + name):
            self.assertIn("-n", storage_tools.fsck_command("/dev/example", "ext4", False))
            self.assertIn("--dry-run", storage_tools.fsck_command("/dev/example", "f2fs", False))
            self.assertNotIn("--dry-run", storage_tools.fsck_command("/dev/example", "f2fs", True))
        with patch.object(storage_tools.shutil, "which", return_value=None):
            with self.assertRaisesRegex(ValueError, "No filesystem checker"):
                storage_tools.fsck_command("/dev/example", "ext4", False)

    @unittest.skipUnless(shutil.which("mkfs.ext4") and shutil.which("e2fsck"), "requires host e2fsprogs")
    def test_real_ext4_readonly_check_preserves_every_byte(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary, "fs.img")
            with path.open("wb") as stream:
                stream.truncate(16 << 20)
            subprocess.run(["mkfs.ext4", "-q", "-F", str(path)], check=True)
            before = hashlib.sha256(path.read_bytes()).hexdigest()
            storage_tools.run_fsck(path, "ext4", False)
            self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), before)


if __name__ == "__main__":
    unittest.main()
