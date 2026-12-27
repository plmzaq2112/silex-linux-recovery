"""Device-profile filesystem operations used by the Recovery storage drawer."""
from contextlib import ExitStack
import os
from pathlib import Path
import shutil
import subprocess

from android_lp import SUPER_SIZE
from android_ota import open_device, installation_lock
from task_state import task_session
from mount_state import mounts, unescape_mount

PROFILE = {"userdata": (41, None, Path("/mnt/data")),
           "super": (38, SUPER_SIZE, Path("/mnt/super"))}
OPERATIONS = ("mount-ro", "mount-rw", "unmount", "fs-check", "fs-repair")


def filesystem(source):
    source.seek(1024)
    header = source.read(4096)
    if header[56:58] == b"\x53\xef":
        return "ext4"
    if header[:4] == b"\x10\x20\xf5\xf2":
        return "f2fs"
    if header[3072:3076] == b"gDla":
        raise ValueError("Android super is a logical partition container; use Files > Android")
    raise ValueError("No supported ext4/F2FS filesystem; data may be encrypted or unformatted")


def ensure_offline(device_number, holders, mounted=None):
    mounted = mounts(device_number) if mounted is None else mounted
    if mounted:
        raise ValueError("Unmount first: " + ", ".join(path for path, _ in mounted))
    if holders:
        raise ValueError("Device is held by mappings: " + ", ".join(holders))


def fsck_command(path, fs, repair):
    program = shutil.which("e2fsck" if fs == "ext4" else "fsck.f2fs")
    if not program:
        raise ValueError(f"No filesystem checker is installed for {fs}")
    if fs == "ext4":
        return [program, "-f", "-p" if repair else "-n", str(path)]
    if fs == "f2fs":
        return [program, "-a" if repair else "--dry-run", *([] if repair else ["-f"]), str(path)]
    raise ValueError("Unsupported filesystem checker")


def run_fsck(path, fs, repair):
    command = fsck_command(path, fs, repair)
    print(("Repairing " if repair else "Checking without writes: ") + str(path), flush=True)
    result = subprocess.run(command, stdin=subprocess.DEVNULL)
    accepted = (0, 1, 2) if fs == "ext4" and repair else (0,)
    if result.returncode not in accepted:
        raise ValueError(f"Filesystem tool returned status {result.returncode}; inspect the log")
    if result.returncode == 2:
        print("Filesystem repairs completed; reboot is required", flush=True)


def mount_storage(device, target, fs, readonly, prefer_inline=False):
    options = "ro,nodev,nosuid,noexec" if readonly else "rw,nodev,nosuid,noexec,noatime"
    if readonly:
        options += ",noload" if fs == "ext4" else ",norecovery"
    command = ["mount", "-t", fs, "-o", options, device, str(target)]
    if prefer_inline and readonly and fs == "f2fs":
        inline_options = options + ",inlinecrypt"
        result = subprocess.run(command[:3] + ["-o", inline_options] + command[5:])
        if result.returncode == 0:
            return inline_options
    subprocess.run(command, check=True)
    return options


def operate(operation, label):
    if operation not in OPERATIONS or label not in PROFILE:
        raise ValueError("Filesystem action is outside the device profile")
    index, capacity, target = PROFILE[label]
    with ExitStack() as stack:
        source = open_device(stack, label, index, capacity)
        st = os.fstat(source.fileno())
        number = f"{os.major(st.st_rdev)}:{os.minor(st.st_rdev)}"
        held = sorted(path.name for path in (Path("/sys/class/block") / f"mmcblk0p{index}" / "holders").iterdir())
        mounted = mounts(number)
        print(f"Target: {label} /dev/mmcblk0p{index}; mountpoints={mounted}; holders={held}", flush=True)
        if operation == "unmount":
            if held:
                raise ValueError("Device has active mappings; unmount Android Files first")
            if any(Path(path) != target for path, _ in mounted):
                raise ValueError("Device is mounted at another path; use the terminal to inspect its users")
            if not mounted:
                print("Device is already unmounted", flush=True)
                return
            subprocess.run(["umount", str(target)], check=True)
            if mounts(number):
                raise ValueError("Device remains mounted")
            return
        fs = filesystem(source)
        ensure_offline(number, held, mounted)
        if operation.startswith("mount-"):
            target.mkdir(parents=True, exist_ok=True)
            if target.resolve() != target:
                raise ValueError("Mountpoint must not be a symbolic link")
            for line in Path("/proc/self/mountinfo").read_text().splitlines():
                fields = line.split()
                if len(fields) >= 7 and unescape_mount(fields[4]) == str(target):
                    raise ValueError("Mountpoint is already occupied")
            readonly = operation == "mount-ro"
            options = mount_storage(f"/dev/mmcblk0p{index}", target, fs, readonly,
                                    prefer_inline=label == "userdata")
            print(f"Mounted {label} at {target} ({options})", flush=True)
        else:
            # O_EXCL prevents the kernel mounting or mapping this target while
            # an offline checker runs. Keep the reservation until it exits.
            reservation = open_device(stack, label, index, capacity, write=True)
            ensure_offline(number, held)
            run_fsck(f"/dev/mmcblk0p{index}", fs, operation == "fs-repair")
            reservation.flush()
            if operation == "fs-repair":
                os.fsync(reservation.fileno())


if __name__ == "__main__":
    import argparse
    import sys
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=OPERATIONS)
    parser.add_argument("label", choices=tuple(PROFILE))
    options = parser.parse_args()
    try:
        with installation_lock(), task_session("storage-" + options.operation, options.label):
            operate(options.operation, options.label)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Storage operation failed: {error}", file=sys.stderr)
        sys.exit(1)
