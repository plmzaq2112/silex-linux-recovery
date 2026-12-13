"""Destructive, explicitly authorized full Android UI local/sideload acceptance."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--rom", type=Path, required=True)
parser.add_argument("--allow-format-data", action="store_true", required=True)
parser.add_argument("--expected-recovery-sha256", required=True)
parser.add_argument("--output", type=Path, default=Path("dist/ui-idle-development"))
parser.add_argument("--transport", choices=("sideload", "local"), default="sideload")
parser.add_argument("--expand-tmpfs-for-local-test", action="store_true")
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
args.output.mkdir(parents=True, exist_ok=True)

def shell(text, timeout=30):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=timeout).stdout

def task():
    text = shell("if [ -e /run/silex-task/current.json ]; then cat /run/silex-task/current.json; fi")
    return json.loads(text) if text.strip() else {}

def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)

def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")

def wait(read, predicate):
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        value = read()
        if predicate(value):
            return value
        time.sleep(0.3)
    raise AssertionError(value)

assert args.rom.is_file()
with args.rom.open("rb") as source:
    rom_hash = hashlib.file_digest(source, "sha256").hexdigest()
assert not task().get("active")
recovery_before = shell("sha256sum /dev/block/by-name/recovery").split()[0]
assert recovery_before == args.expected_recovery_sha256
local_source = "/tmp/ui-local-rom/ROM.zip"
workspace = None
if args.transport == "local":
    assert args.output != Path("dist/ui-idle-development"), "Keep the previous sideload evidence in its own directory"
    shell("mkdir -p /tmp/ui-local-rom")
    size = shell("stat -c %s " + local_source + " 2>/dev/null || echo absent").strip()
    if size != str(args.rom.stat().st_size):
        print("Uploading the original ZIP to Recovery tmpfs", flush=True)
        with (args.output / "ui-local-upload.log").open("wb") as upload_log:
            subprocess.run(command + ["push", str(args.rom), local_source], stdout=upload_log, stderr=subprocess.STDOUT, check=True, timeout=600)
    if args.expand_tmpfs_for_local_test:
        memory = dict(line.split(":", 1) for line in shell("cat /proc/meminfo").splitlines())
        assert int(memory["MemAvailable"].split()[0]) >= 1024 * 1024, memory
        assert int(memory["MemTotal"].split()[0]) >= 3584 * 1024, memory
        mounted = shell("grep ' /tmp ' /proc/mounts").split()
        assert mounted[1:3] == ["/tmp", "tmpfs"], mounted
        workspace = dict(before=shell("df -k /tmp"), mem_available_kib=int(memory["MemAvailable"].split()[0]))
        shell("mount -o remount,size=2560M /tmp")
        workspace["after"] = shell("df -k /tmp")
    assert shell("sha256sum " + local_source, timeout=180).split()[0] == rom_hash
    print("Local ZIP SHA256 matches the original", flush=True)
subprocess.run(command + ["push", "tests/device_ui_input.py", "/tmp/device_ui_input.py"], check=True, capture_output=True)
previous_pid = stats()["pid"]
shell("killall silex-ui")
wait(stats, lambda value: value["pid"] != previous_pid)
time.sleep(0.5)  # Restart awake; never treat a swallowed wake tap as an action.
shell("python3 /tmp/device_ui_input.py home")
if args.transport == "sideload":
    tap(300, 1200)
    tap(300, 700)
    tap(300, 880)
    tap(300, 880)
    waiting = wait(task, lambda value: value.get("active") and value["phase"] == "WAITING_SOURCE")
    request = json.loads(shell("cat /run/silex-sideload/request.json"))
    assert request["format_data"] and request["require_confirm"] and not request["check"] and not request["replace_super"]
    assert request["task_id"] == waiting["task_id"]
else:
    tap(110, 1500)
    select_entry(shell, tap, "/tmp", "ui-local-rom")
    select_entry(shell, tap, "/tmp/ui-local-rom", "ROM.zip")
    tap(300, 890)  # Inspect package before entering the review page.
    wait(task, lambda value: value.get("operation") == "inspect" and value["phase"] == "SUCCEEDED")
    tap(100, 60)
    wait(stats, lambda value: value["view"] == "package")
    tap(300, 1040)  # Explicit erase userdata on the package review page.
    tap(300, 1220)
    waiting = wait(task, lambda value: value.get("active") and value["operation"] == "install" and "Data: erase" in value["options"])
    assert waiting["source"] == local_source and not waiting["check_only"]
    request = dict(format_data=True, require_confirm=True, check=False, replace_super=False, source=local_source)
identity = waiting["task_id"]
manifest = dict(rom=str(args.rom), rom_sha256=rom_hash, rom_size=args.rom.stat().st_size,
                recovery_before=recovery_before, request=request, task_id=identity, transport=args.transport, workspace=workspace)
(args.output / "ui-install-manifest.json").write_text(json.dumps(manifest, indent=2))
confirmed = False
last = None
ui_errors = []
with (args.output / "ui-install-host.log").open("wb") as host_log, (args.output / "ui-install-states.jsonl").open("w") as history:
    transfer = subprocess.Popen(command + ["sideload", str(args.rom)], stdout=host_log, stderr=subprocess.STDOUT) if args.transport == "sideload" else None
    print("UI install started: " + identity, flush=True)
    while True:
        current = task()
        assert current.get("task_id") == identity, current
        displayed = stats()
        history.write(json.dumps(dict(task=current, ui=displayed)) + "\n")
        history.flush()
        if displayed.get("task_phase") == "PROTOCOL_ERROR":
            ui_errors.append(displayed)
        status = (current["phase"], current["partition"], current["progress"] // 10)
        if status != last:
            print(f"{current['phase']} {current['partition']}: {current['bytes_done']:,}/{current['bytes_total']:,}", flush=True)
            last = status
        if current["phase"] == "AWAITING_CONFIRMATION" and not confirmed:
            assert current["active"] and current["backend"] == "android" and not current["check_only"]
            assert displayed["view"] == "busy" and displayed["task_id"] == identity
            assert shell("sha256sum /dev/block/by-name/recovery").split()[0] == recovery_before
            tap(300, 620)  # Final UI write confirmation, bound to this task.
            confirmed = True
            print("Confirmed the authorized full installation through Busy", flush=True)
        if not current["active"]:
            break
        time.sleep(2)
    if transfer is not None:
        transfer.wait(timeout=30)
transfer_exit = transfer.returncode if transfer is not None else 0  # Successful, checked adb push for local mode.
result = dict(task=current, confirmed=confirmed, transfer_exit=transfer_exit, transport=args.transport, ui_errors=ui_errors,
              recovery_after=shell("sha256sum /dev/block/by-name/recovery").split()[0])
(args.output / "ui-install-result.json").write_text(json.dumps(result, indent=2))
exports = [("/run/silex-task/current.log", "ui-install-device.log")]
if args.transport == "sideload":
    exports.append(("/run/silex-sideload/result.json", "ui-install-backend-result.json"))
for source, name in exports:
    subprocess.run(command + ["pull", source, str(args.output / name)], check=True, capture_output=True)
assert confirmed and current["phase"] == "SUCCEEDED" and current["install_verified"]
assert transfer_exit == 0, transfer_exit
assert current["result_kind"] == ("sideload" if args.transport == "sideload" else "install") and not current["check_only"]
assert result["recovery_after"] == recovery_before and not ui_errors
print("PASS: UI full installation verified; Recovery preserved. Android boot remains a separate check.", flush=True)
