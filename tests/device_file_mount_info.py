"""Compare actual Files properties against Android RO and tmpfs mount metadata."""
import argparse
import json
from pathlib import Path
import subprocess
import time
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
ROOT = Path("dist/ui-protocol-development")
def adb(*arguments, timeout=30):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=timeout).stdout
def shell(text):
    return adb("shell", text)
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
def wait(view):
    until = time.monotonic() + 15
    while time.monotonic() < until:
        value = stats()
        if value["view"] == view:
            return value
        time.sleep(0.2)
    raise AssertionError(value)
def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")
def select(directory, name):
    select_entry(shell, tap, directory, name)
def restart_files():
    shell("killall silex-ui")
    time.sleep(2)
    wait("home")
    tap(110, 1500)
    wait("files")
def capture(name):
    time.sleep(0.5)
    path = ROOT / (name + ".raw")
    with path.open("wb") as raw:
        subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], stdout=raw, check=True, timeout=20)
    from PIL import Image
    Image.frombytes("RGB", (720, 1600), path.read_bytes(), "raw", "BGRX", 2944).save(path.with_suffix(".png"))
def device_number(path):
    import shlex
    code = "import os,json; s=os.lstat(" + repr(path) + "); print(json.dumps([os.major(s.st_dev),os.minor(s.st_dev)]))"
    return json.loads(shell("python3 -c " + shlex.quote(code)))
def check_device(value, path):
    assert value["property_mount_found"] == "1", value
    assert [int(value["property_major"]), int(value["property_minor"])] == device_number(path), value

assert not json.loads(shell("cat /run/silex-task/current.json"))["active"]
shell("silex-task system-mount")
shell("mkdir -p /tmp/000-property-tests; printf 'temporary property test\\n' > /tmp/000-property-tests/temp.txt; ln -sfn /mnt/android/system/system/build.prop /tmp/000-property-tests/os-link")
restart_files()
tap(85, 190)  # Android quick location.
select("/mnt/android", "system")
select("/mnt/android/system", "system")
select("/mnt/android/system/system", "build.prop")
tap(300, 980)
android = wait("properties")
check_device(android, "/mnt/android/system/system/build.prop")
assert android["property_fs"] == "ext4" and android["property_readonly"] == "1" and android["property_deletable"] == "0", android
capture("device-android-properties")
restart_files()
select("/tmp", "000-property-tests")
select("/tmp/000-property-tests", "temp.txt")
tap(300, 980)
temporary = wait("properties")
check_device(temporary, "/tmp/000-property-tests/temp.txt")
assert temporary["property_fs"] == "tmpfs" and temporary["property_readonly"] == "0" and temporary["property_deletable"] == "1", temporary
capture("device-temp-properties")
restart_files()
select("/tmp", "000-property-tests")
select("/tmp/000-property-tests", "os-link")  # Links go directly to properties.
link = wait("properties")
check_device(link, "/tmp/000-property-tests/os-link")
assert link["property_fs"] == "tmpfs" and link["property_readonly"] == "0" and link["property_deletable"] == "0", link
capture("device-link-properties")
(ROOT / "device-mount-info-result.json").write_text(json.dumps(dict(android=android, temporary=temporary, link=link, passed=True), indent=2))
print("PASS: Android RO, tmpfs RW and symlink-own-filesystem properties match kernel device metadata", flush=True)
