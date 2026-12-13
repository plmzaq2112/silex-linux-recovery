"""0.2.0 transport acceptance, including bounded half-frame fault injection."""
import argparse
import base64
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import time
import uuid
import serial

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--output", type=Path, default=Path("dist/v0.2.0"))
parser.add_argument("--inject-partial-frames", action="store_true", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
args.output.mkdir(parents=True, exist_ok=True)

def adb(*arguments, check=True, timeout=30):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=check, timeout=timeout)

def shell(text):
    return adb("shell", text).stdout.strip()

def identity():
    return dict(version=shell("cat /run/recovery-version"),
                adb_pid=shell("pidof silex-adbd"), ui_pid=shell("pidof silex-ui"))

def wait_reconnected(old):
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        try:
            value = adb("shell", "pidof silex-adbd", check=False, timeout=2)
            if value.returncode == 0 and value.stdout.strip().isdigit() and value.stdout.strip() != old["adb_pid"]:
                result = identity()
                assert result["ui_pid"] == old["ui_pid"] and result["version"] == "0.2.0"
                return result
        except subprocess.TimeoutExpired:
            pass
        time.sleep(0.5)
    raise AssertionError("Transport did not reconnect")

initial = identity()
assert initial["version"] == "0.2.0"
expected = json.loads((args.output / "build-info.json").read_text())["recovery_sha256"]
assert shell("sha256sum /dev/block/by-name/recovery").split()[0] == expected
receipt = dict(initial=initial, faults=[], expected_recovery=expected)
for mode, packet in (("header", "4f50454e7b000000"),
                     ("payload", "4f50454e7b000000000000000400000000000000b0afbab16162")):
    before = identity()
    time.sleep(0.5)  # Let the previous shell close; no ADB traffic during injection.
    code = '''import os,json,pathlib
P=pathlib.Path
assert P('/run/recovery-version').read_text().strip()=='0.2.0'
s=P('/run/silex-task/current.json')
assert not s.exists() or json.loads(s.read_text())['active'] is False
pid='PID'
assert (P('/proc')/pid/'comm').read_text().strip()=='silex-adbd'
groups={}
for fd in (P('/proc')/pid/'fd').iterdir():
 try:
  target=os.readlink(fd)
  flags=int(next(x.split()[1] for x in (P('/proc')/pid/'fdinfo'/fd.name).read_text().splitlines() if x.startswith('flags:')),8)&3
  if target.startswith('pipe:'): groups.setdefault(target,{})[flags]=fd.name
 except FileNotFoundError: pass
pairs=[x for x in groups.values() if 0 in x and 1 in x]
assert len(pairs)==1,pairs
fd=os.open('/proc/'+pid+'/fd/'+pairs[0][1],os.O_WRONLY|os.O_CLOEXEC)
os.write(fd,bytes.fromhex('PACKET'));os.close(fd)
print('INJECTED',flush=True)
'''.replace("PID", before["adb_pid"]).replace("PACKET", packet)
    encoded = base64.b64encode(code.encode()).decode()
    line = '\r\npython3 -c "import base64;exec(base64.b64decode(\'' + encoded + '\'))"\r\n'
    captured = bytearray()
    started = time.monotonic()
    with serial.Serial("COM6", 115200, timeout=0.2, write_timeout=3) as port:
        port.write(line.encode())
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            try:
                captured.extend(port.read(8192))
            except serial.SerialException:
                break
    assert b"INJECTED" in captured, captured.decode(errors="replace")
    after = wait_reconnected(before)
    elapsed = time.monotonic() - started
    assert 4.5 <= elapsed <= 30, elapsed
    receipt["faults"].append(dict(mode=mode, before=before, after=after, recovery_seconds=elapsed))
    (args.output / ("adb-partial-" + mode + ".log")).write_bytes(captured)
    print("PASS: partial " + mode + " timed out, ADB reconnected, UI process unchanged", flush=True)

result = adb("shell", "printf stdout; printf stderr >&2; exit 7", check=False)
assert (result.returncode, result.stdout, result.stderr) == (7, "stdout", "stderr")
with tempfile.TemporaryDirectory() as temporary:
    source = Path(temporary) / "source.bin"
    pulled = Path(temporary) / "pulled.bin"
    source.write_bytes(bytes(range(256)) * (65536))
    remote = "/tmp/silex-020-" + uuid.uuid4().hex + ".bin"
    try:
        adb("push", str(source), remote, timeout=60)
        adb("pull", remote, str(pulled), timeout=60)
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        assert hashlib.sha256(pulled.read_bytes()).hexdigest() == digest
        assert shell("sha256sum " + remote).split()[0] == digest
        receipt["roundtrip"] = dict(bytes=source.stat().st_size, sha256=digest)
    finally:
        shell("rm -f " + remote)  # Only this test's newly-created unique file.
before_idle = identity()
time.sleep(6)
assert identity() == before_idle
assert shell("sha256sum /dev/block/by-name/recovery").split()[0] == expected
receipt.update(final=identity(), idle_connection_preserved=True, passed=True)
(args.output / "device-adb-final.json").write_text(json.dumps(receipt, indent=2))
print("PASS: 16 MiB roundtrip, stdout/stderr/exit, idle connection and Recovery hash", flush=True)
