"""Install full Redmi 9A BLOCK OTAs from Silex Recovery."""

import argparse
from contextlib import ExitStack, contextmanager
import fcntl
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
from time import monotonic
import zipfile

import brotli

from android_lp import BLOCK, SUPER_SIZE, build_layout
from task_state import task_session, check_cancel, wait_confirmation
from mount_state import mounts
from task_progress import Progress

ANDROID_METADATA = "META-INF/com/android/metadata"
EDIFY = "META-INF/com/google/android/updater-script"
DYNAMIC = {"system", "vendor", "product", "odm", "system_ext"}
# boot is the final write. The dedicated recovery partition is never opened for writing.
IMAGES = {
    "dtbo": (35, 8 << 20, b"\xd7\xb7\xab\x1e"),
    "vbmeta": (39, 8 << 20, b"AVB0"),
    "vbmeta_system": (8, 8 << 20, b"AVB0"),
    "vbmeta_vendor": (9, 8 << 20, b"AVB0"),
    "boot": (33, 64 << 20, b"ANDROID!"),
}
ZERO = bytes(1 << 20)
VENDOR_RECOVERY_FILES = {
    "/etc/init/vendor_flash_recovery.rc": "/etc/silex-disabled-flash-recovery.rc",
    "/bin/install-recovery.sh": "/bin/silex-disabled-install-recovery.sh",
}
CLEAN_INSTALL_ACTIONS = {
    'package_extract_dir("install", "/tmp/install");',
    'set_metadata_recursive("/tmp/install", "uid", 0, "gid", 0, "dmode", 0755, "fmode", 0644);',
    'set_metadata_recursive("/tmp/install/bin", "uid", 0, "gid", 0, "dmode", 0755, "fmode", 0755);',
    'run_program("/tmp/install/bin/backuptool.sh", "backup", map_partition("system"), "ext4");',
    'run_program("/tmp/install/bin/backuptool.sh", "restore", map_partition("system"), "ext4");',
    'delete_recursive("/data/system/package_cache");',
    'delete_recursive("/data/resource-cache");',
}


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def small_text(archive, name):
    require(archive.getinfo(name).file_size <= 1 << 20, f"{name}: text entry is too large")
    return archive.read(name).decode("utf-8")


def parse_layout(text):
    lines = [line.split("#", 1)[0].split() for line in text.splitlines()]
    operations = iter(line for line in lines if line)
    require(next(operations, []) == ["remove_all_groups"], "OTA does not replace all dynamic partitions")
    group_op = next(operations, [])
    require(len(group_op) == 3 and group_op[0] == "add_group", "Expected one Android partition group")
    _, group, capacity = group_op
    require(re.fullmatch(r"[a-zA-Z0-9_]{1,35}", group) and group != "default", "Invalid partition group")
    names, sizes = set(), {}
    for line in operations:
        require(len(line) == 3 and line[1] in DYNAMIC, "Unsupported dynamic partition operation")
        operation, name, argument = line
        if operation == "add":
            require(argument == group and name not in names, f"{name}: invalid or duplicate add")
            names.add(name)
        else:
            require(operation == "resize" and name in names and name not in sizes,
                    f"{name}: invalid or duplicate resize")
            sizes[name] = int(argument)
    require({"system", "vendor"} <= sizes.keys() == names, "OTA lacks a complete partition layout")
    return build_layout(group, int(capacity), sizes)


def parse_transfer(text, partition):
    lines = text.splitlines()
    require(len(lines) >= 5 and lines[0] == "4" and lines[2:4] == ["0", "0"],
            f"{partition.name}: expected a full v4 transfer list with no stash")
    ranges = []
    for line in lines[4:]:
        if not line.strip():
            continue
        op, raw = line.split()
        require(op == "new", f"{partition.name}: unsupported transfer command {op}")
        count, *bounds = map(int, raw.split(","))
        require(count == len(bounds) and count > 0 and count % 2 == 0,
                f"{partition.name}: malformed block ranges")
        ranges.extend(zip(bounds[::2], bounds[1::2]))

    previous = 0
    for start, stop in sorted(ranges):
        require(previous <= start < stop <= partition.size // BLOCK,
                f"{partition.name}: overlapping or out-of-range blocks")
        previous = stop
    require(ranges and sum(stop - start for start, stop in ranges) == int(lines[1]),
            f"{partition.name}: invalid transfer block count")
    return [(start * BLOCK, (stop - start) * BLOCK) for start, stop in ranges]


def validate_archive(archive, format_data=False):
    names = archive.namelist()
    require(len(names) == len(set(names)), "ZIP contains duplicate entries")
    metadata = dict(line.split("=", 1) for line in small_text(archive, ANDROID_METADATA).splitlines() if line)
    require(metadata.get("ota-type") == "BLOCK" and "dandelion" in metadata.get("pre-device", "").split(","),
            "Expected a Redmi 9A (dandelion) Android BLOCK OTA")
    require(not any(metadata.get(key) for key in ("pre-build", "pre-build-incremental")),
            "Incremental OTA packages require the original Android system")
    require(not any(metadata.get(key) == "yes" for key in ("ota-wipe", "ota-downgrade")),
            "Package requests additional wipe or downgrade actions")
    prefix, partitions = parse_layout(small_text(archive, "dynamic_partitions_op_list"))
    edify = small_text(archive, EDIFY)
    lines = edify.splitlines()
    clean_actions = CLEAN_INSTALL_ACTIONS.intersection(line.strip() for line in lines)
    if clean_actions:
        require(format_data, "OTA preserves add-ons or clears caches. Use --format-data for a clean install.")
        edify = "\n".join(line for line in lines if line.strip() not in clean_actions)
        print("Clean-install validation: OTA add-on migration and cache cleanup are excluded.",
              flush=True)
    expressions = re.sub(r'"(?:\\.|[^"\\])*"|#[^\n]*', "", edify)
    allowed = {"assert", "getprop", "abort", "ui_print", "show_progress", "set_progress",
               "update_dynamic_partitions", "package_extract_file", "map_partition", "block_image_update"}
    require(set(re.findall(r"(\w+)\s*\(", expressions)) <= allowed, "OTA includes unsupported Edify actions")
    extractions = re.findall(r'\bpackage_extract_file\s*\(\s*"([^"]+)"\s*(?:,\s*"([^"]+)"\s*)?\)', edify)
    require(len(extractions) == len(re.findall(r"\bpackage_extract_file\s*\(", expressions)),
            "OTA contains a non-literal package extraction")
    destinations = [(name, target) for name, target in extractions if target]
    require(sorted(destinations) == sorted((label + ".img", "/dev/block/platform/bootdevice/by-name/" + label)
                                         for label in IMAGES),
            "OTA requests unsupported physical partition writes")
    if "recovery.img" in names:
        print("The included recovery.img will not be written.", flush=True)

    transfers = {}
    for part in partitions:
        transfers[part.name] = parse_transfer(small_text(archive, part.name + ".transfer.list"), part)
        require(archive.getinfo(part.name + ".patch.dat").file_size == 0, f"{part.name}: patch data is unsupported")
        require(archive.getinfo(part.name + ".new.dat.br").file_size > 0, f"{part.name}: missing Brotli data")
    require({name.removesuffix(".new.dat.br") for name in names if name.endswith(".new.dat.br")} == transfers.keys(),
            "OTA data entries do not match the declared partition layout")
    for label, (_, capacity, signature) in IMAGES.items():
        name = label + ".img"
        size = archive.getinfo(name).file_size
        require(len(signature) <= size <= capacity and size % BLOCK == 0, f"{name}: invalid image size")
        with archive.open(name) as stream:
            require(stream.read(len(signature)) == signature, f"{name}: invalid image signature")
    return prefix, partitions, transfers


def copy_blocks(archive, name, ranges, output=None, base=0, progress=None):
    """Stream and hash the Brotli payload in its declared transfer order."""
    decoder = brotli.Decompressor()
    digest = hashlib.sha256()
    range_iter = iter(ranges)
    offset, remaining = next(range_iter, (0, 0))
    with archive.open(name) as source:
        while True:
            if decoder.can_accept_more_data():
                compressed = source.read(4096)
                if not compressed and decoder.is_finished():
                    break
            else:
                compressed = b""
            data = memoryview(decoder.process(compressed, output_buffer_limit=len(ZERO)))
            if not compressed and not data:
                break
            digest.update(data)
            while data:
                require(remaining > 0, f"{name}: decoded data exceeds declared block ranges")
                length = min(len(data), remaining)
                if output is not None:
                    output.seek(base + offset)
                    write_all(output, data[:length])
                data = data[length:]
                offset += length
                remaining -= length
                if progress is not None:
                    progress.advance(length)
                if not remaining:
                    offset, remaining = next(range_iter, (0, 0))
    require(decoder.is_finished() and remaining == 0, f"{name}: incomplete payload")
    return digest.digest()


def write_all(output, data):
    data = memoryview(data)
    while data:
        count = output.write(data)
        if not count:
            raise OSError("short write to Android target")
        data = data[count:]


def digest_ranges(device, base, ranges, progress=None):
    digest = hashlib.sha256()
    for offset, length in ranges:
        device.seek(base + offset)
        while length:
            data = device.read(min(length, len(ZERO)))
            if not data:
                raise OSError("short read from Android target")
            digest.update(data)
            length -= len(data)
            if progress is not None:
                progress.advance(len(data))
    return digest.digest()


def stream_image(source, target, progress=None):
    while chunk := source.read(len(ZERO)):
        write_all(target, chunk)
        if progress is not None:
            progress.advance(len(chunk))


def check_vendor(archive, image, format_data):
    """Inspect the staged vendor file system and relocate the stock restore service."""
    def debugfs(operation, write=False):
        args = ["debugfs"] + (["-w"] if write else []) + ["-R", operation, str(image)]
        return subprocess.run(args, check=True, capture_output=True, text=True).stdout

    with image.open("rb") as source:
        source.seek(1080)
        require(source.read(2) == b"\x53\xef", "Expected an ext4 vendor image to verify Recovery preservation")
    require(re.search(r"^Inode:\s+2\b", debugfs("stat /")), "Could not inspect the ext4 vendor image")
    if format_data:
        fstab = "\n".join(debugfs(f"cat /etc/fstab.{soc}") for soc in ("mt6762", "mt6765"))
        filesystems = {fields[2] for line in fstab.splitlines() if not line.lstrip().startswith("#")
                       and len(fields := line.split()) >= 3 and fields[1] == "/data"}
        require(filesystems == {"f2fs"}, "Could not confirm that this OTA uses F2FS for /data")

    inodes = {}
    for source, destination in VENDOR_RECOVERY_FILES.items():
        entry = re.search(r"^Inode:\s+(\d+)\b", debugfs(f"stat {source}"))
        if entry:
            require(not debugfs(f"stat {destination}").strip(), f"Vendor already contains {destination}")
            inodes[source] = entry[1]
    if not inodes:
        return

    with archive.open("vbmeta.img") as vbmeta:
        vbmeta.seek(120)
        flags = int.from_bytes(vbmeta.read(4), "big")
    require(flags & 3 == 3,
            "Vendor restores stock Recovery and this OTA enforces AVB. A preserve-Recovery install is unavailable.")

    for source, inode in inodes.items():
        destination = VENDOR_RECOVERY_FILES[source]
        # Link then unlink to preserve inode references, including shared ext4 data blocks.
        debugfs(f"ln {source} {destination}", write=True)
        require(re.search(rf"^Inode:\s+{inode}\b", debugfs(f"stat {destination}")),
                f"Could not relocate {source}")
        debugfs(f"unlink {source}", write=True)
        require(not debugfs(f"stat {source}").strip(), f"Could not disable {source}")
    print("Disabled Android's stock Recovery restore service in the staged vendor image.", flush=True)


def fill_gaps(device, partition, ranges):
    position = 0
    for offset, length in sorted(ranges) + [(partition.size, 0)]:
        device.seek(partition.offset + position)
        while position < offset:
            size = min(offset - position, len(ZERO))
            write_all(device, ZERO[:size])
            position += size
        position = offset + length


def open_device(stack, label, index, capacity, write=False):
    path = Path("/dev/disk/by-partlabel") / label
    device = f"mmcblk0p{index}"
    require(path.resolve(strict=True) == Path("/dev") / device, f"{label}: unexpected partition mapping")
    sysfs = Path("/sys/class/block") / device
    size = int((sysfs / "size").read_text()) * 512
    require(size > 0 and (capacity is None or size == capacity), f"{label}: unexpected partition size")
    flags = (os.O_RDWR | os.O_EXCL) if write else os.O_RDONLY
    fd = os.open(path, flags)
    try:
        info = os.fstat(fd)
        device_number = f"{os.major(info.st_rdev)}:{os.minor(info.st_rdev)}"
        require(stat.S_ISBLK(info.st_mode) and device_number == (sysfs / "dev").read_text().strip(),
                f"{label}: target is not the expected block device")
    except BaseException:
        os.close(fd)
        raise
    return stack.enter_context(os.fdopen(fd, "r+b" if write else "rb", buffering=0))


@contextmanager
def installation_lock():
    with open("/run/silex-flash.lock", "a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("Another package check or installation is already running") from None
        yield


def run_archive(archive, check, replace_super, format_data=False, wipe_cache=False):
    with installation_lock(), task_session("check" if check else "install", getattr(archive, "filename", "Android ZIP")):
        return _run_archive(archive, check, replace_super, format_data, wipe_cache)


def _run_archive(archive, check, replace_super, format_data=False, wipe_cache=False):
    if wipe_cache:
        require(format_data and not check and not replace_super,
                "Double wipe requires an Android clean install without replacing Silex")
        require(os.environ.get("SILEX_REQUIRE_CONFIRM") == "1",
                "Double wipe requires final on-device confirmation")
        with ExitStack() as probe:
            super_device = open_device(probe, "super", 38, SUPER_SIZE)
            from system_files import read_layout
            require(any(part.name in ("system", "system_a") for part in read_layout(super_device)),
                    "Double wipe requires an existing Android system")
            check_cache_wipe(probe)
    started = monotonic()
    prefix, partitions, ranges = validate_archive(archive, format_data)
    check_cancel()
    vendor = next(part for part in partitions if part.name == "vendor")
    with tempfile.TemporaryDirectory(prefix="silex-ota-") as temp:
        vendor_image = Path(temp) / "vendor.img"
        needed = vendor.size + (16 << 20)
        free = shutil.disk_usage(temp).free
        require(
            free >= needed,
            f"Not enough temporary space to check vendor for Recovery restore actions "
            f"(need {(needed + (1 << 20) - 1) >> 20} MiB, have {free >> 20} MiB; "
            f"use silex-sideload or microSD)",
        )
        with vendor_image.open("w+b", buffering=0) as target:
            target.truncate(vendor.size)
            copy_blocks(archive, "vendor.new.dat.br", ranges["vendor"], target,
                        progress=Progress("vendor", "PREFLIGHT", sum(length for _, length in ranges["vendor"])))
        check_vendor(archive, vendor_image, format_data)
        with vendor_image.open("rb") as source:
            vendor_digest = hashlib.file_digest(source, "sha256").digest()
        if check:
            vendor_image.unlink(missing_ok=True)
        expected = {"vendor": vendor_digest}
        for part in partitions:
            if part.name != "vendor":
                expected[part.name] = copy_blocks(archive, part.name + ".new.dat.br", ranges[part.name],
                    progress=Progress(part.name, "PREFLIGHT", sum(length for _, length in ranges[part.name])))
            print(f"Verified {part.name} ({part.size:,} bytes)", flush=True)
            check_cancel()
        for label in IMAGES:
            with archive.open(label + ".img") as source:
                expected[label] = hashlib.file_digest(source, "sha256").digest()
        print(f"Package preflight passed in {monotonic() - started:.1f}s.", flush=True)
        if not check:
            check_cancel()
            if os.environ.get("SILEX_REQUIRE_CONFIRM") == "1":
                wait_confirmation()
            if wipe_cache:
                install_archive(archive, replace_super, format_data, prefix, partitions, ranges, vendor_image, expected, wipe_cache=True, release_vendor=True)
            else:
                install_archive(archive, replace_super, format_data, prefix, partitions, ranges, vendor_image, expected, release_vendor=True)


def prepare_userdata_format(archive):
    with ExitStack() as probe:
        userdata = open_device(probe, "userdata", 41, None)
        info = os.fstat(userdata.fileno())
        require(getattr(archive.fp, "sideload_source", False) or
                os.fstat(archive.fp.fileno()).st_dev != info.st_rdev,
                "Move the OTA ZIP off userdata before formatting")
        number = f"{os.major(info.st_rdev)}:{os.minor(info.st_rdev)}"
    for path in sorted({path for path, _ in mounts(number)}, key=len, reverse=True):
        print(f"Preparing write targets: unmount userdata from {path}", flush=True)
        subprocess.run(["umount", path], check=True)
    require(not mounts(number), "userdata is still mounted; formatting is unavailable")


def check_cache_wipe(stack):
    require("silex.raw_cache_log=1" not in Path("/proc/cmdline").read_text().split(),
            "Disable raw cache diagnostics before double wipe")
    require(shutil.which("mkfs.ext4"), "Recovery does not contain mkfs.ext4")
    cache = open_device(stack, "cache", 40, 432 << 20, write=True)
    info = os.fstat(cache.fileno())
    require(not mounts(f"{os.major(info.st_rdev)}:{os.minor(info.st_rdev)}"),
            "Unmount cache before double wipe")
    return cache


def install_archive(archive, replace_super, format_data, prefix, partitions, ranges, vendor_image, expected, wipe_cache=False, release_vendor=False):
    require(not any(Path("/dev/mapper").glob("silex-files-*")),
            "Unmount OS in Files before installing Android")
    if format_data:
        prepare_userdata_format(archive)
    write_seconds = read_seconds = format_seconds = 0.0
    with ExitStack() as stack:
        if wipe_cache:
            with ExitStack() as probe:
                check_cache_wipe(probe)
        recovery = open_device(stack, "recovery", 2, 64 << 20)
        recovery_range = [(0, 64 << 20)]
        recovery_before = digest_ranges(recovery, 0, recovery_range)
        super_device = open_device(stack, "super", 38, SUPER_SIZE, write=True)
        super_device.seek(4096)
        require(super_device.read(4) == b"gDla" or replace_super,
                "Existing super is not Android. Use --replace-super to overwrite the Silex system base.")
        targets = {label: open_device(stack, label, index, capacity, write=True)
                   for label, (index, capacity, _) in IMAGES.items()}
        if format_data:
            require(shutil.which("mkfs.f2fs"), "Recovery does not contain mkfs.f2fs")
            with ExitStack() as probe:
                userdata = open_device(probe, "userdata", 41, None, write=True)
                require(getattr(archive.fp, "sideload_source", False) or
                        os.fstat(archive.fp.fileno()).st_dev != os.fstat(userdata.fileno()).st_rdev,
                        "Move the OTA ZIP off userdata before formatting")

        ordered_partitions = sorted(partitions, key=lambda part: 0 if part.name == "vendor" else 1) if release_vendor else partitions
        for part in ordered_partitions:
            print(f"Writing {part.name}", flush=True)
            started = monotonic()
            transfer = ranges[part.name]
            if part.name == "vendor":
                transfer = [(0, part.size)]
                super_device.seek(part.offset)
                with vendor_image.open("rb") as source:
                    stream_image(source, super_device, Progress(part.name, "WRITING", part.size))
            else:
                fill_gaps(super_device, part, transfer)
                digest = copy_blocks(archive, part.name + ".new.dat.br", transfer, super_device, part.offset,
                                     Progress(part.name, "WRITING", sum(length for _, length in transfer)))
                require(digest == expected[part.name], f"{part.name}: payload changed after preflight")
            os.fsync(super_device.fileno())
            written = monotonic()
            require(digest_ranges(super_device, part.offset, transfer,
                    Progress(part.name, "VERIFYING", sum(length for _, length in transfer))) == expected[part.name],
                    f"{part.name}: readback mismatch")
            if part.name == "vendor" and release_vendor:
                vendor_image.unlink(missing_ok=True)
            checked = monotonic()
            write_seconds += written - started
            read_seconds += checked - written
            print(f"Verified {part.name} readback: write {written - started:.1f}s, read {checked - written:.1f}s.",
                  flush=True)
        started = monotonic()
        super_device.seek(0)
        write_all(super_device, prefix)
        os.fsync(super_device.fileno())
        written = monotonic()
        require(digest_ranges(super_device, 0, [(0, len(prefix))]) == hashlib.sha256(prefix).digest(),
                "super metadata readback mismatch")
        write_seconds += written - started
        read_seconds += monotonic() - written

        for label, target in targets.items():
            if label == "boot" and format_data:
                print("Formatting Android userdata as F2FS", flush=True)
                started = monotonic()
                subprocess.run(["mkfs.f2fs", "-f", "-g", "android", "-O", "project_quota,extra_attr",
                                "/dev/mmcblk0p41"], check=True)
                userdata = open_device(stack, "userdata", 41, None)
                userdata.seek(1024)
                require(userdata.read(4) == b"\x10\x20\xf5\xf2", "F2FS userdata verification failed")
                if wipe_cache:
                    with ExitStack() as probe:
                        check_cache_wipe(probe)
                    print("Formatting Android cache as ext4", flush=True)
                    subprocess.run(["mkfs.ext4", "-F", "-L", "cache", "/dev/mmcblk0p40"], check=True)
                    with ExitStack() as probe:
                        cache = open_device(probe, "cache", 40, 432 << 20)
                        cache.seek(1080)
                        require(cache.read(2) == b"\x53\xef", "ext4 cache verification failed")
                format_seconds = monotonic() - started
            print(f"Writing {label}", flush=True)
            started = monotonic()
            name = label + ".img"
            with archive.open(name) as source:
                stream_image(source, target, Progress(label, "WRITING", archive.getinfo(name).file_size))
            os.fsync(target.fileno())
            written = monotonic()
            require(digest_ranges(target, 0, [(0, archive.getinfo(name).file_size)],
                    Progress(label, "VERIFYING", archive.getinfo(name).file_size)) == expected[label],
                    f"{label}: readback mismatch")
            write_seconds += written - started
            read_seconds += monotonic() - written
        require(recovery_before == digest_ranges(recovery, 0, recovery_range), "Recovery partition hash changed")
    print(f"Install timings: write and sync {write_seconds:.1f}s, readback {read_seconds:.1f}s, "
          f"format userdata {format_seconds:.1f}s.", flush=True)
    print(f"Android installed. Recovery SHA-256: {recovery_before.hex()}", flush=True)


def main():
    import signal
    def interrupted(signum, frame):
        raise InterruptedError("Android package task was interrupted")
    for signum in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, interrupted)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify a package offline without opening block devices")
    parser.add_argument("--replace-super", action="store_true", help="allow replacing a non-Android system base")
    parser.add_argument("--format-data", action="store_true", help="erase userdata and create Android F2FS")
    parser.add_argument("package")
    args = parser.parse_args()
    try:
        with zipfile.ZipFile(args.package) as archive:
            run_archive(archive, args.check, args.replace_super, args.format_data)
    except (OSError, ValueError, KeyError, zipfile.BadZipFile, brotli.error, subprocess.CalledProcessError) as error:
        parser.exit(1, f"silex-flash: {error}\n")


if __name__ == "__main__":
    main()
