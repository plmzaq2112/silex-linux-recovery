"""Write the Android liblp 10.0 layout used by Redmi 9A's physical super."""

import hashlib
import struct
from dataclasses import dataclass

SECTOR = 512
BLOCK = 4096
SUPER_SIZE = 4_831_838_208
METADATA_SIZE = 65_536
METADATA_SLOTS = 2
FIRST_EXTENT = 1_048_576


@dataclass(frozen=True)
class Partition:
    name: str
    size: int
    offset: int


def build_layout(group, group_size, sizes):
    """Return the reserved prefix and the physical offsets of the partitions."""
    if group_size <= 0 or not sizes or sum(sizes.values()) > group_size:
        raise ValueError("Android partitions exceed their declared group capacity")
    # A ROM can advertise a larger update group for another variant. Only
    # the actual extents must fit, and the on-device group must fit as well.
    group_size = min(group_size, SUPER_SIZE - FIRST_EXTENT)
    if sum(sizes.values()) > group_size:
        raise ValueError("Android partition extents exceed the Redmi 9A super partition")

    partitions = []
    offset = FIRST_EXTENT
    for name, size in sizes.items():
        if size <= 0 or size % BLOCK:
            raise ValueError(f"{name}: partition size must be a positive multiple of {BLOCK}")
        partitions.append(Partition(name, size, offset))
        offset += size

    entries = b"".join(
        struct.pack("<36s4I", part.name.encode("ascii"), 1, index, 1, 1)
        for index, part in enumerate(partitions)
    )
    extents = b"".join(
        struct.pack("<QIQI", part.size // SECTOR, 0, part.offset // SECTOR, 0)
        for part in partitions
    )
    groups = struct.pack("<36sIQ36sIQ", b"default", 0, 0, group.encode("ascii"), 0, group_size)
    device = struct.pack("<QIIQ36sI", FIRST_EXTENT // SECTOR, SECTOR, 0, SUPER_SIZE, b"super", 0)

    tables = entries + extents + groups + device
    descriptors = struct.pack(
        "<12I",
        0, len(partitions), 52,
        len(entries), len(partitions), 24,
        len(entries) + len(extents), 2, 48,
        len(entries) + len(extents) + len(groups), 1, 64,
    )
    header = struct.pack(
        "<IHHI32sI32s",
        0x414C5030, 10, 0, 128, bytes(32), len(tables), hashlib.sha256(tables).digest(),
    ) + descriptors
    header = header[:12] + hashlib.sha256(header).digest() + header[44:]
    metadata = header + tables
    if len(metadata) > METADATA_SIZE:
        raise ValueError("Android partition metadata is too large")
    metadata = metadata.ljust(METADATA_SIZE, b"\0")

    geometry = struct.pack(
        "<II32sIII", 0x616C4467, 52, bytes(32), METADATA_SIZE, METADATA_SLOTS, BLOCK
    )
    geometry = geometry[:8] + hashlib.sha256(geometry).digest() + geometry[40:]
    geometry = geometry.ljust(BLOCK, b"\0")
    prefix = bytes(BLOCK) + geometry * 2 + metadata * (METADATA_SLOTS * 2)
    return prefix.ljust(FIRST_EXTENT, b"\0"), partitions
