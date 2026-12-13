"""Non-flashing task acceptance against an explicitly selected Recovery device."""
import argparse
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import tempfile
import time
import zipfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def adb(*arguments, check=True):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=check, timeout=30)


def shell(text, check=True):
    return adb("shell", text, check=check)


def state():
    return json.loads(shell("cat /run/silex-task/current.json").stdout)


def wait_for(predicate, timeout=20):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = state()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError("Task state timeout: " + repr(value))


def arm():
    process = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    current = wait_for(lambda value: value["active"] and value["phase"] == "WAITING_SOURCE")
    return process, current


with tempfile.TemporaryDirectory() as temporary:
    fixture = Path(temporary, "UI test data.bin")
    fixture.write_bytes(bytes(range(256)) * 8192)
    adb("push", str(fixture), "/tmp/UI test data.bin")
    result = shell("silex-task sha256 '/tmp/UI test data.bin'")
    assert hashlib.sha256(fixture.read_bytes()).hexdigest() in result.stdout
    assert state()["phase"] == "SUCCEEDED"
    print("PASS: task SHA256 matches the computer", flush=True)

    invalid = Path(temporary, "unsupported.zip")
    with zipfile.ZipFile(invalid, "w") as archive:
        archive.writestr("META-INF/com/android/metadata", "ota-type=AB\npre-device=unsupported")
        archive.writestr("payload.bin", "not a supported payload")
    adb("push", str(invalid), "/tmp/ui-unsupported.zip")
    result = shell("silex-task check /tmp/ui-unsupported.zip", check=False)
    assert result.returncode != 0 and state()["phase"] == "FAILED"
    print("PASS: unsupported ZIP fails preflight", flush=True)

    waiting, current = arm()
    owner = current["pid"]
    ui_before = shell("pidof silex-ui").stdout.strip()
    shell("killall silex-ui")
    time.sleep(2)
    assert shell("pidof silex-ui").stdout.strip() != ui_before
    assert state()["pid"] == owner and state()["active"]
    print("PASS: UI restart preserves the waiting task", flush=True)

    blocked = shell("silex-task sha256 /etc/hostname", check=False)
    assert blocked.returncode != 0 and state()["task_id"] == current["task_id"]
    denied = adb("reboot", "recovery", check=False)
    assert denied.returncode != 0
    assert state()["pid"] == owner and state()["active"]
    print("PASS: conflicting command and ADB reboot are rejected", flush=True)

    shell("printf '%s\\n' " + shlex.quote(current["task_id"]) + " > /run/silex-task/cancel")
    output, _ = waiting.communicate(timeout=20)
    assert waiting.returncode != 0
    assert state()["phase"] == "FAILED" and "Cancelled" in output
    print("PASS: waiting sideload cancels and releases its locks", flush=True)

    waiting, current = arm()
    transfer = adb("sideload", str(invalid), check=False)
    output, _ = waiting.communicate(timeout=20)
    final = state()
    assert not final["active"] and final["phase"] == "FAILED"
    assert "Sideload failed" in shell("cat /run/silex-sideload/install.log").stdout
    assert shell("silex-task sha256 /etc/hostname").returncode == 0
    print("PASS: sideload failure is reported and a subsequent task succeeds", flush=True)

print("All non-flashing device task checks passed", flush=True)
