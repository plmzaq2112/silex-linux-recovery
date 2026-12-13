"""Read package labels without evaluating shell metadata or installer scripts."""
import argparse
import hashlib
from pathlib import PurePosixPath
import re
import zipfile


def small_member(archive, name):
    member = archive.getinfo(name)
    if member.file_size > 65536:
        raise ValueError(f"Metadata is too large: {name}")
    with archive.open(member) as stream:
        return stream.read(65537).decode("utf-8", errors="replace")


def describe(archive):
    names = archive.namelist()
    if len(names) > 100000 or len(names) != len(set(names)):
        raise ValueError("Too many ZIP entries or duplicate names")
    for name in names:
        path = PurePosixPath(name)
        if path.is_absolute() or ".." in path.parts or "\\" in name:
            raise ValueError("Unsafe ZIP member path")
    if "manifest.env" in names and any(name in names for name in (
            "META-INF/com/android/metadata", "META-INF/com/android/metadata.pb",
            "dynamic_partitions_op_list", "payload.bin")):
        raise ValueError("Ambiguous package contains both Silex and Android metadata")
    if "manifest.env" in names:
        fields = {}
        for line in small_member(archive, "manifest.env").splitlines():
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            match = re.fullmatch(r'([A-Z][A-Z0-9_]*)=(?:"([^"\r\n]*)"|\x27([^\x27\r\n]*)\x27|([A-Za-z0-9._-]+))\s*(?:#.*)?', line)
            if not match or match[1] in fields:
                raise ValueError("Unsupported or duplicate manifest field")
            fields[match[1]] = next(value for value in match.groups()[1:] if value is not None)
        kind = fields.get("PACK_TYPE")
        required = {"full": ["boot.img", "rootfs.sqsh", "modules.sqsh", "firmware.sqsh"],
                    "base": ["rootfs.sqsh"], "kernel": ["boot.img", "modules.sqsh"], "wipe": []}
        if fields.get("DEVICE") != "dandelion" or kind not in required:
            raise ValueError("Unsupported Silex device or package type")
        for member in required[kind] + ["META-INF/com/google/android/update-binary"]:
            if member not in names:
                raise ValueError(f"Missing required member: {member}")
        return {"type": "Silex OS " + kind, "device": fields["DEVICE"],
                "version": fields.get("VERSION", "unknown"), "fields": fields,
                "targets": "userdata overlay" if kind == "wipe" else "super" + (", boot" if kind in ("full", "kernel") else ""),
                "data": "Reset overlay; preserve home" if kind == "wipe" else "Use package-defined Silex data semantics",
                "trust": "Runs the package update-binary as root"}
    metadata = {}
    if "META-INF/com/android/metadata" in names:
        for line in small_member(archive, "META-INF/com/android/metadata").splitlines():
            key, separator, value = line.partition("=")
            if separator:
                if key in metadata:
                    raise ValueError("Duplicate Android metadata field")
                metadata[key] = value
    if not metadata and not any(name in names for name in (
            "META-INF/com/android/metadata.pb", "dynamic_partitions_op_list", "payload.bin")):
        raise ValueError("Unrecognized package; expected Silex OS or Android OTA ZIP")
    return {"type": "Android OTA", "device": metadata.get("pre-device", "Installer must validate"),
            "version": metadata.get("post-build-incremental", metadata.get("post-build", "unknown")),
            "targets": "super, boot, dtbo, vbmeta family; preserve recovery",
            "data": "Preserve userdata unless format-data selected",
            "trust": "Supported BLOCK OTA only; full preflight before writes"}


def verify_silex(archive, information):
    fields = information["fields"]
    for member, key in (("boot.img", "BOOT"), ("rootfs.sqsh", "ROOTFS"),
                        ("modules.sqsh", "MODULES"), ("firmware.sqsh", "FIRMWARE")):
        if member not in archive.namelist():
            continue
        expected = fields.get("SHA256_" + key, "")
        limit = 64 << 20 if member == "boot.img" else 2560 << 20
        if archive.getinfo(member).file_size > limit:
            raise ValueError(f"Oversized payload: {member}")
        if not re.fullmatch("[0-9a-fA-F]{64}", expected):
            raise ValueError(f"Missing SHA256 for {member}")
        with archive.open(member) as source:
            if member == "boot.img":
                if archive.getinfo(member).file_size != 64 << 20 or source.read(8) != b"ANDROID!":
                    raise ValueError("Silex boot.img must be a 64 MiB Android boot image")
                source.seek((64 << 20) - 64)
                if source.read(4) != b"AVBf":
                    raise ValueError("Silex boot.img is missing its AVB footer")
                source.seek(0)
            actual = hashlib.file_digest(source, "sha256").hexdigest()
        if actual.lower() != expected.lower():
            raise ValueError(f"SHA256 mismatch: {member}")
        print(f"Verified {member}: {actual}", flush=True)
    print("Silex package hashes verified; root script behavior is not sandboxed", flush=True)


def report(information):
    for key in ("type", "device", "version", "targets", "data", "trust"):
        print(f"{key.capitalize()}: {information[key]}", flush=True)


def write_summary(information, source, identity, task_id, verified=False, directory=None):
    from task_state import atomic_write, STATE_DIRECTORY
    directory = directory or STATE_DIRECTORY
    fields = {key: information[key] for key in ("type", "device", "version", "targets", "data", "trust")}
    fields.update(source=str(source), identity=identity, task_id=task_id, preflight="passed" if verified else "not run")
    lines = []
    for key, value in fields.items():
        value = str(value).replace("\r", " ").replace("\n", " ")[:4096]
        lines.append(key + "=" + value)
    atomic_write(directory / "package.env", "\n".join(lines) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("package")
    options = parser.parse_args()
    with zipfile.ZipFile(options.package) as archive:
        information = describe(archive)
        report(information)
        if options.check:
            if "fields" not in information:
                parser.error("Android preflight uses silex-flash --check")
            verify_silex(archive, information)
