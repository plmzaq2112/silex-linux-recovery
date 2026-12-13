"""Read-only Android mappings must reject corrupt metadata and out-of-range extents."""
import hashlib
import io
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from android_lp import build_layout, FIRST_EXTENT, METADATA_SIZE, SUPER_SIZE
from system_files import read_layout, filesystem


class SystemFilesTests(unittest.TestCase):
    def layout(self):
        return build_layout("main", 64 << 20, {"system": 16 << 20, "vendor": 8 << 20})[0]

    def test_published_layout_roundtrip_and_filesystem_detection(self):
        image = bytearray(self.layout())
        image.extend(bytes(4096))
        image[FIRST_EXTENT + 1080:FIRST_EXTENT + 1082] = b"\x53\xef"
        source = io.BytesIO(image)
        partitions = read_layout(source)
        self.assertEqual([part.name for part in partitions], ["system", "vendor"])
        self.assertEqual(partitions[0].size, 16 << 20)
        self.assertEqual(filesystem(source, partitions[0]), "ext4")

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
