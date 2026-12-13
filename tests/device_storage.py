"""Verify access-mode transitions, mounted-fs refusal, and a tmpfs F2FS fixture."""
import argparse
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def shell(text, check=True):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True,
                          stdin=subprocess.DEVNULL, check=check, timeout=45)


def mode():
    entries = [line.split() for line in shell("cat /proc/self/mountinfo").stdout.splitlines()]
    matches = [fields for fields in entries if fields[4] == "/mnt/data"]
    assert len(matches) == 1, matches
    return "rw" if "rw" in matches[0][5].split(",") else "ro"


original = mode()
changed = False
try:
    shell("silex-task storage-unmount userdata")
    changed = True
    shell("silex-task storage-mount-ro userdata")
    assert mode() == "ro"
    refused = shell("silex-task storage-mount-rw userdata", check=False)
    assert refused.returncode != 0 and "Unmount first" in refused.stdout
    refused = shell("silex-task storage-fs-check userdata", check=False)
    assert refused.returncode != 0 and "Unmount first" in refused.stdout
    print("PASS: RO mount is real; mounted target rejects RW transition and offline fsck", flush=True)
finally:
    if changed:
        shell("silex-task storage-unmount userdata")
        shell("silex-task storage-mount-" + original + " userdata")
        assert mode() == original
        print("PASS: original userdata mount mode restored", flush=True)

try:
    shell("truncate -s 128M /tmp/ui-f2fs-check.img; mkfs.f2fs -f /tmp/ui-f2fs-check.img")
    before = shell("sha256sum /tmp/ui-f2fs-check.img").stdout.split()[0]
    shell("PYTHONPATH=/usr/local/lib/silex python3 -c 'from storage_tools import run_fsck; run_fsck(\"/tmp/ui-f2fs-check.img\", \"f2fs\", False)'")
    after = shell("sha256sum /tmp/ui-f2fs-check.img").stdout.split()[0]
    assert before == after
    print("PASS: device F2FS dry-run checker preserves every byte of the tmpfs fixture", flush=True)
finally:
    shell("rm -f /tmp/ui-f2fs-check.img")
