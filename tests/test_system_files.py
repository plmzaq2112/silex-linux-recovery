"""Read-only Android mappings must reject corrupt metadata and out-of-range extents."""
import hashlib
import io
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from android_lp import build_layout, FIRST_EXTENT, METADATA_SIZE, SUPER_SIZE
from system_files import read_layout, filesystem, system_layout, select_mounts
import system_files


class SystemFilesTests(unittest.TestCase):
    def test_optional_mount_failure_removes_only_its_mapping(self):
        source = io.BytesIO(self.layout())
        partitions = read_layout(source)
        selected = [(part, part.name, "ext4") for part in partitions]
        calls = []

        def run(*args):
            calls.append(args)
            if args[0] == "mount" and args[-2] == "/dev/mapper/silex-files-vendor":
                raise subprocess.CalledProcessError(1, args)

        with tempfile.TemporaryDirectory() as temporary, \
             patch("android_ota.open_device", return_value=source), \
             patch.object(system_files, "select_mounts", return_value=selected), \
             patch.object(system_files, "ROOT", Path(temporary)), \
             patch.object(system_files, "run", side_effect=run):
            system_files.mount_system()
            self.assertTrue((Path(temporary) / "system").is_dir())
            self.assertFalse((Path(temporary) / "vendor").exists())
        self.assertEqual([args for args in calls if args[:2] == ("dmsetup", "remove")],
                         [("dmsetup", "remove", "silex-files-vendor")])

    def test_unrecognized_optional_partition_does_not_hide_system(self):
        image = bytearray(self.layout()) + bytearray(4096)
        image[FIRST_EXTENT + 1080:FIRST_EXTENT + 1082] = b"\x53\xef"
        source = io.BytesIO(image)
        selected = select_mounts(source, read_layout(source), {"ext4"})
        self.assertEqual([(label, fs) for _, label, fs in selected], [("system", "ext4")])
        with self.assertRaisesRegex(ValueError, "Kernel does not support ext4"):
            select_mounts(source, read_layout(source), {"erofs"})

    def test_raw_system_formats_and_corrupt_liblp_precedence(self):
        for fs, offset, magic in (
            ("ext4", 1080, b"\x53\xef"),
            ("f2fs", 1024, b"\x10\x20\xf5\xf2"),
            ("erofs", 1024, b"\xe2\xe1\xf5\xe0"),
            ("squashfs", 0, b"hsqs"),
            ("iso9660", 16 * 2048, b"\x00CD001\x01" + bytes(2041) + b"\x01CD001\x01"),
        ):
            with self.subTest(fs=fs):
                image = bytearray(max(12288, offset + len(magic)))
                image[offset:offset + len(magic)] = magic
                source = io.BytesIO(image)
                partition, = system_layout(source)
                self.assertEqual(partition.size, SUPER_SIZE)
                self.assertEqual(filesystem(source, partition), fs)
                image[4096:4100] = b"gDla"
                with self.assertRaises(ValueError):
                    system_layout(io.BytesIO(image))

    def layout(self):
        return build_layout("main", 64 << 20, {"system": 16 << 20, "vendor": 8 << 20})[0]

    def test_encrypted_system_reports_luks(self):
        for version in (1, 2):
            with self.subTest(version=version):
                image = io.BytesIO(b"LUKS\xba\xbe\x00" + bytes([version]))
                with self.assertRaisesRegex(ValueError, "LUKS-encrypted"):
                    system_layout(image)

    def test_published_layout_roundtrip_and_filesystem_detection(self):
        image = bytearray(self.layout())
        image.extend(bytes(4096))
        image[FIRST_EXTENT + 1080:FIRST_EXTENT + 1082] = b"\x53\xef"
        source = io.BytesIO(image)
        partitions = read_layout(source)
        self.assertEqual([part.name for part in partitions], ["system", "vendor"])
        self.assertEqual(partitions[0].size, 16 << 20)
        self.assertEqual(filesystem(source, partitions[0]), "ext4")

    def test_erofs_on_liblp_extent(self):
        image = bytearray(self.layout()) + bytearray(4096)
        image[FIRST_EXTENT + 1024:FIRST_EXTENT + 1028] = b"\xe2\xe1\xf5\xe0"
        source = io.BytesIO(image)
        partition = system_layout(source)[0]
        self.assertEqual(partition.name, "system")
        self.assertEqual(filesystem(source, partition), "erofs")

    def test_valid_backup_is_used_and_two_corrupt_copies_rejected(self):
        image = bytearray(self.layout())
        image[12288 + 12] ^= 1
        self.assertEqual(len(read_layout(io.BytesIO(image))), 2)
        image[12288 + METADATA_SIZE * 2 + 12] ^= 1
        with self.assertRaisesRegex(ValueError, "No valid Android metadata"):
            read_layout(io.BytesIO(image))

    def test_checksummed_extent_cannot_point_past_super(self):
        image = bytearray(self.layout())
        for position in (12288, 12288 + METADATA_SIZE * 2):
            metadata = bytearray(image[position:position + METADATA_SIZE])
            tables_size = struct.unpack_from("<I", metadata, 44)[0]
            extent_offset = struct.unpack_from("<I", metadata, 92)[0]
            struct.pack_into("<Q", metadata, 128 + extent_offset + 12, SUPER_SIZE // 512)
            metadata[48:80] = hashlib.sha256(metadata[128:128 + tables_size]).digest()
            metadata[12:44] = bytes(32)
            metadata[12:44] = hashlib.sha256(metadata[:128]).digest()
            image[position:position + METADATA_SIZE] = metadata
        with self.assertRaisesRegex(ValueError, "exceeds super"):
            read_layout(io.BytesIO(image))


if __name__ == "__main__":
    unittest.main()
