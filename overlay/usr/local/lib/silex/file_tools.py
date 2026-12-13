"""Guarded regular-file deletion for user storage and Recovery temporary files."""
from pathlib import Path
import os
import stat
import uuid
import re

ALLOWED_ROOTS = (Path("/tmp"), Path("/mnt"))
EXPORT_LIMIT = 32 << 20


def export_file(path, expected, directory=Path("/tmp/silex-exports")):
    path = Path(path)
    if not path.is_absolute() or path.resolve(strict=True) != path:
        raise ValueError("Export requires a canonical path without symlinks")
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    if directory.resolve() != directory or directory.is_symlink():
        raise ValueError("Export directory is not canonical")
    parent = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    safe_name = re.sub(r"[^A-Za-z0-9._-]", "_", path.name)[:120]
    name = uuid.uuid4().hex + "-" + safe_name
    temporary = name + ".part"
    created = False
    try:
        descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW | os.O_CLOEXEC)
        with os.fdopen(descriptor, "rb", buffering=0) as source:
            info = os.fstat(source.fileno())
            if not stat.S_ISREG(info.st_mode) or identity(info) != expected:
                raise ValueError("Export source changed or is not a regular file")
            if info.st_size > EXPORT_LIMIT:
                raise ValueError("Export supports files up to 32 MiB")
            descriptor = os.open(temporary, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600, dir_fd=parent)
            created = True
            with os.fdopen(descriptor, "wb") as target:
                copied = 0
                while content := source.read(min(65536, EXPORT_LIMIT - copied + 1)):
                    copied += len(content)
                    if copied > EXPORT_LIMIT:
                        raise ValueError("Export source exceeds 32 MiB")
                    target.write(content)
                target.flush()
                os.fsync(target.fileno())
            if identity(os.fstat(source.fileno())) != expected:
                raise ValueError("Export source changed during copying; retry")
        os.rename(temporary, name, src_dir_fd=parent, dst_dir_fd=parent)
        os.fsync(parent)
    finally:
        if created:
            try:
                os.unlink(temporary, dir_fd=parent)
            except FileNotFoundError:
                pass
        os.close(parent)
    output = directory / name
    print(f"Exported {copied} bytes", flush=True)
    print(f"adb pull {output}", flush=True)
    return output


def identity(info):
    return f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}"


def delete_file(path, expected):
    path = Path(path)
    if not path.is_absolute() or path.resolve(strict=True) != path:
        raise ValueError("Delete requires an absolute canonical path without symlinks")
    if not any(path.is_relative_to(root) and path != root for root in ALLOWED_ROOTS):
        raise ValueError("Delete is limited to temporary files and mounted user storage")
    descriptor = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        info = os.stat(path.name, dir_fd=descriptor, follow_symlinks=False)
        if not stat.S_ISREG(info.st_mode):
            raise ValueError("Only regular files can be deleted")
        if identity(info) != expected:
            raise ValueError("The selected file changed after confirmation; inspect it again")
        os.unlink(path.name, dir_fd=descriptor)
        os.fsync(descriptor)
    finally:
        os.close(descriptor)
    print(f"Deleted {path}", flush=True)


if __name__ == "__main__":
    import argparse
    import sys
    from android_ota import installation_lock
    from task_state import task_session
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path")
    parser.add_argument("identity")
    parser.add_argument("--export", action="store_true")
    options = parser.parse_args()
    try:
        with installation_lock(), task_session("export" if options.export else "delete", options.path):
            if options.export:
                export_file(options.path, options.identity)
            else:
                delete_file(options.path, options.identity)
    except (ValueError, OSError) as error:
        print(f"File operation failed: {error}", file=sys.stderr)
        sys.exit(1)
