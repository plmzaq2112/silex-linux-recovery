"""Export a saved pstore record through the actual Files UI and compare SHA256."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import time
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def adb(*arguments):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=20).stdout


def shell(text):
    return adb("shell", text)


files = json.loads(shell("python3 -c 'import os,json,stat; print(json.dumps(sorted(e.name for e in os.scandir(\"/sys/fs/pstore\") if stat.S_ISREG(e.stat(follow_symlinks=False).st_mode) and e.stat(follow_symlinks=False).st_size>0)))'"))
assert files, "No saved pstore record is available on this boot"
assert re.fullmatch(r"[A-Za-z0-9._-]+", files[0]), files[0]
source = "/sys/fs/pstore/" + files[0]
digest = shell("sha256sum " + source).split()[0]
shell("killall silex-ui")
time.sleep(2)
def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")
tap(300, 1300)
select_entry(shell, tap, "/sys/fs/pstore", files[0])
tap(300, 980)
properties = dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
assert properties["view"] == "properties" and properties["property_fs"] == "pstore", properties
tap(300, 1020)
until = time.monotonic() + 20
while time.monotonic() < until:
    state = json.loads(shell("cat /run/silex-task/current.json"))
    if state["operation"] == "export" and not state["active"]:
        break
    time.sleep(0.2)
assert state["phase"] == "SUCCEEDED" and state["source"] == source, state
log = shell("cat /run/silex-task/current.log")
exported = re.search(r"^adb pull (/tmp/silex-exports/[A-Za-z0-9._-]+)$", log, re.MULTILINE)
assert exported, log
output = Path("dist/ui-development/pstore-export.bin")
adb("pull", exported[1], str(output))
assert hashlib.sha256(output.read_bytes()).hexdigest() == digest
Path("dist/ui-development/pstore-export-result.json").write_text(json.dumps(
    {"source": source, "snapshot": exported[1], "bytes": output.stat().st_size, "sha256": digest}, indent=2) + "\n")
print("PASS: Files exported a real pstore record; computer snapshot SHA256 matches source", flush=True)
