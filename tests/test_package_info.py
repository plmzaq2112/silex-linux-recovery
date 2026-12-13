"""Untrusted metadata must never become shell code or ambiguous labels."""
import io
from pathlib import Path
import sys
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from package_info import describe


def package(entries):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as archive:
        for name, value in entries.items():
            archive.writestr(name, value)
    return zipfile.ZipFile(buffer)


class PackageInformationTests(unittest.TestCase):
    def test_hybrid_package_cannot_show_silex_effects_then_run_android(self):
        with package({"manifest.env": 'DEVICE="dandelion"\nPACK_TYPE="wipe"',
                      "META-INF/com/android/metadata": "ota-type=BLOCK\npre-device=dandelion"}) as archive:
            with self.assertRaisesRegex(ValueError, "both Silex and Android"):
                describe(archive)
    def test_android_labels_are_metadata_only(self):
        with package({"META-INF/com/android/metadata": "pre-device=blossom\npost-build-incremental=test123"}) as archive:
            result = describe(archive)
            self.assertEqual(result["device"], "blossom")
            self.assertEqual(result["version"], "test123")

    def test_silex_wipe_discloses_data_semantics(self):
        with package({"manifest.env": 'DEVICE="dandelion"\nPACK_TYPE="wipe"\nVERSION="test"',
                      "META-INF/com/google/android/update-binary": "not executed"}) as archive:
            result = describe(archive)
            self.assertIn("Reset overlay", result["data"])
            self.assertIn("root", result["trust"])

    def test_metadata_injection_duplicates_and_traversal_are_rejected(self):
        for entries in (
            {"manifest.env": 'DEVICE="dandelion"\nDEVICE="other"'},
            {"manifest.env": 'DEVICE=$(touch /tmp/should-not-exist)'},
            {"../boot.img": b""},
            {"META-INF/com/android/metadata": "pre-device=" + "x" * 65536},
        ):
            with self.subTest(entries=list(entries)), package(entries) as archive:
                with self.assertRaises(ValueError):
                    describe(archive)


if __name__ == "__main__":
    unittest.main()
