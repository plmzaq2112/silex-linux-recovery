"""A UI-launched backend rejection must retain its nonzero exit status."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import time
import zipfile
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
def adb(*arguments):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=30).stdout
def shell(text):
    return adb("shell", text)
def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")

with tempfile.TemporaryDirectory() as temporary:
    package = Path(temporary) / "unsupported.zip"
    with zipfile.ZipFile(package, "w") as archive:
        archive.writestr("META-INF/com/android/metadata", "ota-type=AB\npre-device=unsupported")
        archive.writestr("payload.bin", "unsupported payload")
    # Reuse the isolated test directory from device_ui_confirmation.py.
    adb("push", str(package), "/tmp/000-ui-files/confirmation.zip")
    shell("killall silex-ui")
    time.sleep(2)
    shell("python3 /tmp/device_ui_input.py home")
    tap(110, 1500)
    select_entry(shell, tap, "/tmp", "000-ui-files")
    select_entry(shell, tap, "/tmp/000-ui-files", "confirmation.zip")
    tap(300, 620)  # Check ZIP, no installation.
    until = time.monotonic() + 20
    while time.monotonic() < until:
        state = json.loads(shell("cat /run/silex-task/current.json"))
        if state["source"] == "/tmp/000-ui-files/confirmation.zip" and state["operation"] == "check" and not state["active"]:
            break
        time.sleep(0.2)
    else:
        raise AssertionError(state)
    assert state["phase"] == "FAILED" and "status" in state["error"], state
    print("PASS: UI-launched unsupported backend reports FAILED with nonzero status")
    Path("dist/ui-development/ui-failure-result.json").write_text(json.dumps(state, indent=2))
