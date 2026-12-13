"""Explicit real boot write acceptance: rewrite only a verified copy of current boot."""
import argparse
import json
from pathlib import Path
import subprocess
import time
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--allow-identical-boot-write", action="store_true", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
root = Path("dist/ui-idle-development")
root.mkdir(parents=True, exist_ok=True)

def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=40).stdout

def task():
    return json.loads(shell("cat /run/silex-task/current.json"))

def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")

def wait(phase):
    deadline = time.monotonic() + 40
    while time.monotonic() < deadline:
        value = task()
        if value["operation"] == "image-write":
            if value["phase"] == phase:
                return value
            assert value["phase"] != "FAILED", value
        time.sleep(0.3)
    raise AssertionError(value)

assert not task()["active"]
before = shell("sha256sum /dev/block/by-name/boot /dev/block/by-name/recovery")
boot_hash = before.split()[0]
shell("mkdir -p /tmp/ui-boot-roundtrip; dd if=/dev/block/by-name/boot of=/tmp/ui-boot-roundtrip/boot.img bs=1048576 count=64")
assert shell("sha256sum /tmp/ui-boot-roundtrip/boot.img").split()[0] == boot_hash
shell("killall silex-ui")
time.sleep(2)
shell("python3 /tmp/device_ui_input.py home")
tap(110, 1500)
select_entry(shell, tap, "/tmp", "ui-boot-roundtrip")
select_entry(shell, tap, "/tmp/ui-boot-roundtrip", "boot.img")
tap(300, 980)  # Properties.
tap(300, 1220)  # Explicit raw IMG page.
tap(300, 750)  # Choose boot; opening the page never chooses it.
tap(300, 950)  # Validate and wait for confirmation.
waiting = wait("AWAITING_CONFIRMATION")
assert waiting["source"] == "/tmp/ui-boot-roundtrip/boot.img" and waiting["backend"] == "image"
assert not waiting["check_only"] and not waiting["install_verified"]
assert shell("sha256sum /dev/block/by-name/boot /dev/block/by-name/recovery") == before
tap(300, 620)
final = wait("SUCCEEDED")
assert final["task_id"] == waiting["task_id"] and final["install_verified"]
after = shell("sha256sum /dev/block/by-name/boot /dev/block/by-name/recovery")
assert before == after
(root / "ui-boot-roundtrip-result.json").write_text(json.dumps(dict(waiting=waiting,
    final=final, before=before, after=after, passed=True, android_boot_verified=None), indent=2))
subprocess.run(command + ["pull", "/run/silex-task/current.log", str(root / "ui-boot-roundtrip.log")], check=True, capture_output=True)
print("PASS: UI wrote and read back 64 MiB current boot; boot and Recovery hashes preserved. Startup remains separate.", flush=True)
