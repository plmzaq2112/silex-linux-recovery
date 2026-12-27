"""Small BLOCK OTA fixtures exercise preflight rejection before physical writes."""
import io
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import warnings
import zipfile
import brotli

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
import android_ota as ota
from android_lp import BLOCK, SUPER_SIZE

def entries():
    result = {
        ota.ANDROID_METADATA: "ota-type=BLOCK\npre-device=dandelion\n",
        "dynamic_partitions_op_list": "remove_all_groups\nadd_group main 8192\nadd system main\nresize system 4096\nadd vendor main\nresize vendor 4096\n",
        ota.EDIFY: "\n".join('package_extract_file("'+name+'.img", "/dev/block/platform/bootdevice/by-name/'+name+'");' for name in ota.IMAGES),
    }
    for name in ("system", "vendor"):
        result[name + ".transfer.list"] = "4\n1\n0\n0\nnew 2,0,1\n"
        result[name + ".patch.dat"] = b""
        result[name + ".new.dat.br"] = brotli.compress(bytes(BLOCK))
    for name, (_, _, signature) in ota.IMAGES.items():
        result[name + ".img"] = signature.ljust(BLOCK, b"\0")
    return result

def package(values, duplicate=False):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w") as archive:
        for name, value in values.items():
            archive.writestr(name, value)
        if duplicate:
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                archive.writestr(ota.ANDROID_METADATA, values[ota.ANDROID_METADATA])
    return zipfile.ZipFile(buffer)

class AndroidArchiveGuardsTests(unittest.TestCase):
    def test_device_capacity_duplicates_and_unsupported_actions_fail_before_install(self):
        cases = []
        for label, key, value in (
            ("wrong device", ota.ANDROID_METADATA, "ota-type=BLOCK\npre-device=other\n"),
            ("incremental", ota.ANDROID_METADATA, "ota-type=BLOCK\npre-device=dandelion\npre-build=old\n"),
            ("payload format", ota.ANDROID_METADATA, "ota-type=AB\npre-device=dandelion\n"),
            ("physical overflow", "dynamic_partitions_op_list", "remove_all_groups\nadd_group main 9999999999\nadd system main\nresize system "+str(SUPER_SIZE)+"\nadd vendor main\nresize vendor 4096\n"),
            ("overlapping ranges", "vendor.transfer.list", "4\n2\n0\n0\nnew 4,0,1,0,1\n"),
            ("patch commands", "system.transfer.list", "4\n1\n0\n0\nmove 2,0,1\n"),
            ("bad boot magic", "boot.img", bytes(BLOCK)),
        ):
            values = entries(); values[key] = value
            cases.append((label, values, False))
        values = entries(); values[ota.EDIFY] += '\npackage_extract_file("recovery.img", "/dev/block/platform/bootdevice/by-name/recovery");'
        cases.append(("explicit Recovery write", values, False))
        cases.append(("duplicates", entries(), True))
        for label, values, duplicate in cases:
            with self.subTest(case=label), package(values, duplicate) as archive, patch.object(ota, "install_archive") as install:
                with self.assertRaises((ValueError, KeyError)):
                    ota._run_archive(archive, False, False)
                install.assert_not_called()

    def test_workspace_and_decoded_size_fail_before_install(self):
        values = entries()
        with package(values) as archive, patch.object(ota.shutil, "disk_usage", return_value=SimpleNamespace(free=0)), patch.object(ota, "install_archive") as install:
            with self.assertRaisesRegex(ValueError, r"Not enough temporary space.*need \d+ MiB, have 0 MiB.*silex-sideload"):
                ota._run_archive(archive, False, False)
            install.assert_not_called()
        for data, message in ((brotli.compress(bytes(2 * BLOCK)), "exceeds declared"),
                              (brotli.compress(bytes(BLOCK))[:-1], "incomplete payload")):
            values = entries(); values["vendor.new.dat.br"] = data
            with self.subTest(message=message), package(values) as archive, patch.object(ota, "install_archive") as install:
                with self.assertRaises((ValueError, brotli.error)):
                    ota._run_archive(archive, False, False)
                install.assert_not_called()

    def test_advertised_group_can_exceed_super_when_actual_extents_fit(self):
        values = entries()
        values["dynamic_partitions_op_list"] = values["dynamic_partitions_op_list"].replace("8192", "9999999999")
        values["recovery.img"] = b"ignored, never extracted"
        with package(values) as archive:
            prefix, partitions, ranges = ota.validate_archive(archive)
        self.assertTrue(prefix)
        self.assertEqual({part.name for part in partitions}, {"system", "vendor"})
        self.assertEqual(set(ranges), {"system", "vendor"})

    def test_bad_zip_crc_and_truncated_container_never_reach_install(self):
        values = entries()
        with package(values) as original:
            raw = original.fp.getvalue()
        corrupt = bytearray(raw)
        offset = raw.index(values[ota.ANDROID_METADATA].encode())
        corrupt[offset] ^= 1
        with zipfile.ZipFile(io.BytesIO(corrupt)) as archive, patch.object(ota, "install_archive") as install:
            with self.assertRaises(zipfile.BadZipFile):
                ota._run_archive(archive, False, False)
            install.assert_not_called()
        with patch.object(ota, "install_archive") as install:
            with self.assertRaises(zipfile.BadZipFile):
                zipfile.ZipFile(io.BytesIO(raw[:-22]))
            install.assert_not_called()
