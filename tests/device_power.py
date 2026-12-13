"""Reboot only to Recovery; prove busy mounts reject and BCB tail is preserved."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def adb(*arguments, check=True):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=check, timeout=10)


def shell(text, check=True):
    return adb("shell", text, check=check)


def boot_id():
    return shell("cat /proc/sys/kernel/random/boot_id").stdout.strip()


def tail_hash():
    script = 'import hashlib,os; p=next(p for p in ("/dev/disk/by-partlabel/para","/dev/disk/by-partlabel/misc") if os.path.exists(p)); f=open(p,"rb"); f.seek(64); print(hashlib.sha256(f.read(1984)).hexdigest())'
    return shell("python3 -c '" + script + "'").stdout.strip()


def wait_recovery(previous):
    until = time.monotonic() + 50
    while time.monotonic() < until:
        try:
            result = shell("cat /proc/sys/kernel/random/boot_id", check=False)
            if result.returncode == 0 and result.stdout.strip() and result.stdout.strip() != previous:
                return result.stdout.strip()
        except subprocess.TimeoutExpired:
            pass
        time.sleep(0.5)
    raise AssertionError("Recovery did not return with a new boot ID")


first = boot_id()
tail = tail_hash()
ui = shell("pidof silex-ui").stdout.strip()
holder = subprocess.Popen(command + ["shell", "cd /mnt/data && echo $$ > /tmp/ui-power-holder.pid && exec sleep 30"],
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
pid = ""
try:
    time.sleep(1)
    pid = shell("cat /tmp/ui-power-holder.pid").stdout.strip()
    assert pid.isdigit() and holder.poll() is None
    assert shell("readlink /proc/" + pid + "/cwd").stdout.strip() == "/mnt/data"
    denied = adb("reboot", "recovery", check=False)
    assert denied.returncode != 0
    assert boot_id() == first and shell("pidof silex-ui").stdout.strip() == ui
    print("PASS: live process holding userdata blocks ADB reboot before acknowledgment", flush=True)
finally:
    if holder.poll() is None and pid.isdigit():
        shell("kill -TERM " + pid, check=False)
    holder.communicate(timeout=10)

adb("reboot", "recovery")
second = wait_recovery(first)
assert tail_hash() == tail
print("PASS: ADB Recovery reboot succeeds after release and preserves BCB bytes 64..2047", flush=True)

adb("push", "tests/device_ui_input.py", "/tmp/device_ui_input.py")
shell("python3 /tmp/device_ui_input.py tap 600 1500; python3 /tmp/device_ui_input.py tap 350 560", check=False)
third = wait_recovery(second)
assert tail_hash() == tail
print("PASS: UI Recovery reboot succeeds and preserves the same BCB tail", flush=True)
Path("dist/ui-development/device-power-results.json").write_text(json.dumps(
    {"busy_mount_rejected": True, "bcb_tail_sha256": tail, "boot_ids": [first, second, third]}, indent=2) + "\n")
