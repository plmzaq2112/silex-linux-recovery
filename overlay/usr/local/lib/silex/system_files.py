"""Map Android liblp partitions read-only for the Recovery file browser."""
from contextlib import ExitStack
from dataclasses import dataclass
import hashlib
from pathlib import Path
import re
import struct
import subprocess

from android_lp import SUPER_SIZE

ROOT = Path("/mnt/android")
LABELS = {"system", "vendor", "product", "system_ext", "odm"}


@dataclass
class LogicalPartition:
    name: str
    extents: list

    @property
    def size(self):
        return sum(count for count, _, _ in self.extents) * 512


def checked_hash(data, offset, length):
    digest = data[offset:offset + length]
    clean = data[:offset] + bytes(length) + data[offset + length:]
    if hashlib.sha256(clean).digest() != digest:
        raise ValueError("Android logical partition metadata checksum mismatch")


def read_layout(source, capacity=SUPER_SIZE):
    geometry = None
    for position in (4096, 8192):
        source.seek(position)
        candidate = source.read(52)
        if len(candidate) != 52:
            continue
        magic, size = struct.unpack_from("<II", candidate)
        if magic != 0x616c4467 or size != 52:
            continue
        try:
            checked_hash(candidate, 8, 32)
        except ValueError:
            continue
        geometry = candidate
        break
    if geometry is None:
        raise ValueError("super has no valid Android liblp geometry")
    maximum, slots, block = struct.unpack_from("<III", geometry, 40)
    if maximum < 128 or maximum > 1024 * 1024 or maximum % 512 or not 1 <= slots <= 4 or block != 4096:
        raise ValueError("Unsupported Android liblp geometry")
    # This device is A-only. Read metadata slot 0, then its backup copy.
    errors = []
    for position in (12288, 12288 + maximum * slots):
        source.seek(position)
        metadata = source.read(maximum)
        try:
            return parse_metadata(metadata, capacity, 12288 + maximum * slots * 2)
        except (ValueError, struct.error) as error:
            errors.append(str(error))
    raise ValueError("No valid Android metadata slot 0: " + "; ".join(errors))


def parse_metadata(metadata, capacity, reserved):
    if len(metadata) < 128:
        raise ValueError("Truncated metadata")
    magic, major, minor, size = struct.unpack_from("<IHHI", metadata)
    if magic != 0x414c5030 or major != 10 or minor > 2 or size not in (128, 256):
        raise ValueError("Unsupported liblp header")
    checked_hash(metadata[:size], 12, 32)
    table_size = struct.unpack_from("<I", metadata, 44)[0]
    if size + table_size > len(metadata):
        raise ValueError("Truncated liblp tables")
    tables = metadata[size:size + table_size]
    if hashlib.sha256(tables).digest() != metadata[48:80]:
        raise ValueError("liblp tables checksum mismatch")
    descriptors = []
    for index, expected in enumerate((52, 24, 48, 64)):
        offset, count, stride = struct.unpack_from("<III", metadata, 80 + index * 12)
        if stride != expected or count > 100000 or offset + count * stride > table_size:
            raise ValueError("Invalid liblp table bounds")
        descriptors.append((offset, count, stride))
    device_offset, device_count, _ = descriptors[3]
    if device_count != 1:
        raise ValueError("Only single-device super layouts are supported")
    first, _, _, declared, name, flags = struct.unpack_from("<QIIQ36sI", tables, device_offset)
    if name.split(b"\0")[0] != b"super" or declared > capacity or declared <= 0 or first * 512 < reserved or flags:
        raise ValueError("Invalid super block device description")
    extent_offset, extent_count, _ = descriptors[1]
    extents = []
    for index in range(extent_count):
        count, kind, sector, device = struct.unpack_from("<QIQI", tables, extent_offset + index * 24)
        if count <= 0 or kind not in (0, 1) or device != 0:
            raise ValueError("Unsupported logical extent")
        if kind == 0 and (sector < first or (sector + count) * 512 > min(capacity, declared)):
            raise ValueError("Logical extent exceeds super")
        extents.append((count, kind, sector))
    partition_offset, partition_count, _ = descriptors[0]
    partitions = []
    names = set()
    for index in range(partition_count):
        name, attributes, begin, count, group = struct.unpack_from("<36sIIII", tables, partition_offset + index * 52)
        name = name.split(b"\0")[0].decode("ascii", errors="strict")
        if not re.fullmatch(r"[A-Za-z0-9_]{1,35}", name) or name in names or begin + count > extent_count or group >= descriptors[2][1]:
            raise ValueError("Invalid logical partition entry")
        if attributes & ~15:
            raise ValueError("Unsupported logical partition attributes")
        names.add(name)
        if count:
            partitions.append(LogicalPartition(name, extents[begin:begin + count]))
    return partitions


def filesystem(source, partition):
    header = bytearray()
    for count, kind, sector in partition.extents:
        length = min(count * 512, 4096 - len(header))
        if not length:
            break
        if kind == 1:
            header.extend(bytes(length))
        else:
            source.seek(sector * 512)
            header.extend(source.read(length))
    if header[1080:1082] == b"\x53\xef":
        return "ext4"
    if header[1024:1028] == b"\xe2\xe1\xf5\xe0":
        return "erofs"
    raise ValueError(f"Unsupported filesystem in {partition.name}")


def run(*arguments):
    print(" ".join(map(str, arguments)), flush=True)
    subprocess.run(list(map(str, arguments)), check=True)


def mount_system():
    from android_ota import open_device
    created = []
    try:
        with ExitStack() as stack:
            source = open_device(stack, "super", 38, SUPER_SIZE)
            partitions = read_layout(source)
            available = Path("/proc/filesystems").read_text().split()
            selected = []
            for partition in partitions:
                label = partition.name.removesuffix("_a")
                if label not in LABELS:
                    continue
                fs = filesystem(source, partition)
                if fs not in available:
                    raise ValueError(f"Kernel does not support {fs}; cannot mount {label}")
                selected.append((partition, label, fs))
            if not selected:
                raise ValueError("No supported Android system partitions found")
            ROOT.mkdir(parents=True, exist_ok=True)
            for partition, label, fs in selected:
                target = ROOT / label
                target.mkdir(exist_ok=True)
                mapper = "silex-files-" + label
                if Path("/dev/mapper", mapper).exists():
                    raise ValueError("Android Files mapping already exists; unmount it first")
                offset = 0
                table = []
                for count, kind, sector in partition.extents:
                    table.append(f"{offset} {count} " + (f"linear /dev/mmcblk0p38 {sector}" if kind == 0 else "zero"))
                    offset += count
                run("dmsetup", "create", mapper, "--readonly", "--table", "\n".join(table))
                created.append((mapper, target))
                options = "ro,nodev,nosuid,noexec" + (",noload" if fs == "ext4" else "")
                run("mount", "-t", fs, "-o", options, "/dev/mapper/" + mapper, target)
                print(f"Mounted {partition.name} read-only at {target} ({partition.size} bytes)", flush=True)
    except BaseException:
        for mapper, target in reversed(created):
            subprocess.run(["umount", str(target)], check=False)
            subprocess.run(["dmsetup", "remove", mapper], check=False)
        raise


def unmount_system():
    for label in sorted(LABELS):
        mapper = "silex-files-" + label
        if Path("/dev/mapper", mapper).exists():
            target = ROOT / label
            run("umount", target)
            run("dmsetup", "remove", mapper)


if __name__ == "__main__":
    import argparse
    from android_ota import installation_lock
    from task_state import task_session
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("mount", "unmount", "inspect"))
    options = parser.parse_args()
    with installation_lock(), task_session("system-" + options.operation, "Android super"):
        if options.operation == "mount":
            mount_system()
        elif options.operation == "unmount":
            unmount_system()
        else:
            from android_ota import open_device
            with ExitStack() as stack:
                source = open_device(stack, "super", 38, SUPER_SIZE)
                for partition in read_layout(source):
                    print(partition.name, partition.size, filesystem(source, partition), flush=True)
