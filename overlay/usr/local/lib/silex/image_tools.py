"""Explicit, profile-limited raw boot image installation for Redmi 9A."""
import argparse
from contextlib import ExitStack
import hashlib
import os
from pathlib import Path
import signal
import stat
import struct
import sys

from android_ota import installation_lock, open_device, require, stream_image
from file_tools import identity
from task_progress import Progress
from task_state import task_session, wait_confirmation, check_cancel

CAPACITY = 64 << 20
TARGETS = {"boot": (33, CAPACITY)}


def read_at(source, offset, length):
    source.seek(offset)
    result = source.read(length)
    require(len(result) == length, "Truncated image")
    return result


def validate(source, target):
    require(target in TARGETS, "Target is not enabled in the device profile")
    source.seek(0, 2)
    require(source.tell() == CAPACITY, "Boot IMG must exactly match the 64 MiB partition")
    header = read_at(source, 0, 1660)
    require(header[:8] == b"ANDROID!", "Expected a raw Android boot image (sparse images unsupported)")
    kernel, ramdisk, second, page, version = (struct.unpack_from("<I", header, n)[0] for n in (8, 16, 24, 36, 40))
    require(version <= 2 and page in (2048, 4096, 8192, 16384), "Unsupported boot header or page size")
    require(kernel > 0 and ramdisk > 0 and second == 0, "Unsupported boot payload layout")
    align = lambda n: (n + page - 1) // page * page
    body = page + align(kernel) + align(ramdisk)
    if version >= 1:
        extra, offset, header_size = struct.unpack_from("<IQI", header, 1632)
        require(header_size == (1648 if version == 1 else 1660), "Invalid boot header size")
        require(not extra or offset == body, "Invalid recovery DTBO offset")
        body += align(extra)
    if version == 2:
        body += align(struct.unpack_from("<I", header, 1648)[0])
    footer = read_at(source, CAPACITY - 64, 64)
    magic, major, minor, original, offset, length = struct.unpack_from(">4sIIQQQ", footer)
    require(magic == b"AVBf" and major == 1 and minor == 0, "Supported AVB footer is required")
    require(body <= original <= offset and 256 <= length <= 1 << 20 and offset + length <= CAPACITY - 64,
            "AVB footer or boot payload is outside image bounds")
    vbmeta = read_at(source, offset, length)
    require(vbmeta[:4] == b"AVB0", "Missing AVB metadata")
    auth, auxiliary = struct.unpack_from(">QQ", vbmeta, 12)
    descriptors, descriptors_size = struct.unpack_from(">QQ", vbmeta, 96)
    require(256 + auth + auxiliary == length and descriptors + descriptors_size <= auxiliary,
            "Invalid AVB metadata bounds")
    start, end = 256 + auth + descriptors, 256 + auth + descriptors + descriptors_size
    found = False
    while start < end:
        require(start + 16 <= end, "Truncated AVB descriptor")
        tag, following = struct.unpack_from(">QQ", vbmeta, start)
        next_start = start + 16 + following
        require(following % 8 == 0 and next_start <= end, "Invalid AVB descriptor length")
        if tag == 2:
            require(not found and following >= 116, "Duplicate or truncated AVB hash descriptor")
            image_size, algorithm, name_len, salt_len, digest_len, flags = struct.unpack_from(">Q32sIIII", vbmeta, start + 16)
            payload = start + 132
            require(payload + name_len + salt_len + digest_len <= next_start, "Truncated AVB hash fields")
            name = vbmeta[payload:payload + name_len]
            require(name == target.encode() and image_size == original, "AVB hash target or image size does not match boot")
            require(algorithm.rstrip(b"\0") == b"sha256" and digest_len == 32 and salt_len <= 4096 and flags in (0, 1),
                    "Unsupported AVB hash settings")
            salt = vbmeta[payload + name_len:payload + name_len + salt_len]
            expected = vbmeta[payload + name_len + salt_len:payload + name_len + salt_len + digest_len]
            digest = hashlib.sha256(salt)
            source.seek(0)
            remaining = original
            while remaining:
                check_cancel()
                block = source.read(min(1 << 20, remaining))
                require(bool(block), "Truncated boot payload")
                digest.update(block)
                remaining -= len(block)
            require(digest.digest() == expected, "AVB boot payload digest mismatch")
            found = True
        start = next_start
    require(found, "Missing AVB boot hash descriptor")
    source.seek(0)
    return version


def digest(source, length, progress=None, cancellable=False):
    source.seek(0)
    result = hashlib.sha256()
    done = 0
    while done < length:
        if cancellable:
            check_cancel()
        block = source.read(min(1 << 20, length - done))
        require(bool(block), "Short image read")
        result.update(block)
        done += len(block)
        if progress:
            progress.advance(len(block))
    return result.digest()


def run(path, target, expected_identity, check=False, confirm=False):
    require(target in TARGETS, "Choose an enabled target explicitly; Recovery self-update is unavailable")
    canonical = Path(path).resolve(strict=True)
    require(canonical == Path(path), "Image source must be a canonical path")
    with installation_lock(), task_session("image-check" if check else "image-write", path), ExitStack() as stack:
        fd = os.open(canonical, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        source = stack.enter_context(os.fdopen(fd, "rb", buffering=0))
        info = os.fstat(source.fileno())
        require(stat.S_ISREG(info.st_mode) and identity(info) == expected_identity, "Image changed after review")
        version = validate(source, target)
        expected = digest(source, CAPACITY, Progress(target, "PREFLIGHT", CAPACITY), cancellable=True)
        require(identity(os.fstat(source.fileno())) == expected_identity, "Image changed during validation")
        print(f"Validated boot v{version}, 64 MiB, AVB boot SHA256 payload digest", flush=True)
        print("Publisher signature and Android boot compatibility are not authenticated", flush=True)
        if check:
            return
        if confirm:
            wait_confirmation()
        require(identity(canonical.stat()) == expected_identity and identity(os.fstat(source.fileno())) == expected_identity,
                "Image changed before writing; review again")
        recovery = open_device(stack, "recovery", 2, CAPACITY)
        recovery_hash = digest(recovery, CAPACITY, cancellable=True)
        check_cancel()
        target_file = open_device(stack, target, *TARGETS[target], write=True)
        print(f"Writing {target}; do not disconnect or power off", flush=True)
        source.seek(0)
        target_file.seek(0)
        class LimitedImage:
            remaining = CAPACITY
            def read(self, length):
                if not self.remaining:
                    return b""
                block = source.read(min(length, self.remaining))
                require(bool(block), "Image truncated during writing; retry the original image")
                self.remaining -= len(block)
                return block
        stream_image(LimitedImage(), target_file, Progress(target, "WRITING", CAPACITY))
        os.fsync(target_file.fileno())
        require(digest(target_file, CAPACITY, Progress(target, "VERIFYING", CAPACITY)) == expected, "Boot readback mismatch; retry the original image")
        require(digest(recovery, CAPACITY) == recovery_hash, "Recovery hash changed")
        print("IMG write and readback verified; Android startup remains unverified", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source")
    parser.add_argument("--target", required=True, choices=TARGETS)
    parser.add_argument("--file-identity", required=True)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--require-confirm", action="store_true")
    args = parser.parse_args()
    def interrupted(signum, frame):
        raise InterruptedError("IMG task was interrupted")
    for signum in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, interrupted)
    run(args.source, args.target, args.file_identity, args.check, args.require_confirm)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        sys.exit(f"IMG: {error}")
