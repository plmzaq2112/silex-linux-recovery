"""Deletion must use the reviewed inode and reject symlinks and changed files."""
from pathlib import Path
import os
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from file_tools import delete_file, identity, export_file


class FileToolsTests(unittest.TestCase):
    def test_export_is_an_exact_snapshot_with_a_safe_name(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary, "log with spaces.txt")
            source.write_bytes(bytes(range(256)) * 4096)
            directory = Path(temporary, "exports")
            exported = export_file(source, identity(source.stat()), directory)
            self.assertEqual(exported.read_bytes(), source.read_bytes())
            self.assertNotIn(" ", exported.name)
            self.assertFalse(list(directory.glob("*.part")))

    def test_export_rejects_changes_links_and_oversize_without_partial_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary, "source")
            source.write_text("data")
            expected = identity(source.stat())
            source.write_text("changed")
            directory = Path(temporary, "exports")
            with self.assertRaisesRegex(ValueError, "changed"):
                export_file(source, expected, directory)
            source.unlink()
            os.mkfifo(source)
            with self.assertRaisesRegex(ValueError, "not a regular file"):
                export_file(source, identity(source.stat()), directory)
            source.unlink()
            with source.open("wb") as stream:
                stream.truncate(33 << 20)
            with self.assertRaisesRegex(ValueError, "32 MiB"):
                export_file(source, identity(source.stat()), directory)
            self.assertFalse(list(directory.iterdir()))

    def test_confirmed_regular_file_is_removed(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary, "reviewed file.txt")
            path.write_text("reviewed")
            expected = identity(path.stat())
            delete_file(path, expected)
            self.assertFalse(path.exists())

    def test_replaced_file_and_modified_content_are_not_removed(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary, "reviewed.txt")
            path.write_text("old")
            expected = identity(path.stat())
            replacement = Path(temporary, "replacement")
            replacement.write_text("new")
            replacement.replace(path)
            with self.assertRaisesRegex(ValueError, "changed after confirmation"):
                delete_file(path, expected)
            expected = identity(path.stat())
            os.utime(path, ns=(path.stat().st_atime_ns, path.stat().st_mtime_ns + 1000000))
            with self.assertRaisesRegex(ValueError, "changed after confirmation"):
                delete_file(path, expected)
            self.assertTrue(path.exists())

    def test_symlinks_and_directories_are_never_deleted(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary, "target")
            path.write_text("keep")
            link = Path(temporary, "link")
            link.symlink_to(path)
            with self.assertRaisesRegex(ValueError, "canonical path"):
                delete_file(link, identity(path.stat()))
            with self.assertRaisesRegex(ValueError, "regular files"):
                delete_file(Path(temporary), identity(Path(temporary).stat()))
            self.assertTrue(link.is_symlink() and path.exists())


if __name__ == "__main__":
    unittest.main()
