"""Measure swiotlb across USB rebinds, ADB transfers and real boot reads."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--cycles", type=int, default=10)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
output = Path("dist/ui-development/dma-stress-result.json")
samples = []

def adb(*arguments, timeout=30):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=timeout).stdout
def shell(text, timeout=30):
    return adb("shell", text, timeout=timeout)
def wait_ready(timeout=60):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        try:
            if shell("echo DMA_READY", timeout=4).strip() == "DMA_READY":
                return
        except (subprocess.SubprocessError, OSError):
            pass
        time.sleep(0.5)
    raise TimeoutError("Recovery ADB did not recover after USB rebind")
def measure(cycle):
    time.sleep(0.5)
    values = shell("cat /sys/kernel/debug/swiotlb/io_tlb_used; cat /sys/kernel/debug/swiotlb/io_tlb_nslabs; cat /proc/uptime").split()
    sample = dict(cycle=cycle, used=int(values[0]), capacity=int(values[1]), uptime=float(values[2]))
    samples.append(sample)
    output.write_text(json.dumps(dict(samples=samples), indent=2))
    print(f"Cycle {cycle}: DMA slots {sample['used']} / {sample['capacity']}", flush=True)
    assert sample["used"] < sample["capacity"] // 2, sample
    return sample

wait_ready()
state_text = shell("cat /run/silex-task/current.env 2>/dev/null || true")
assert "active=True" not in state_text, "An active task prevents this test"
shell("mountpoint -q /sys/kernel/debug || mount -t debugfs debugfs /sys/kernel/debug")
kernel = shell("uname -a").strip()
expected_boot = shell("sha256sum /dev/mmcblk0p33", timeout=40).split()[0]
recovery = shell("sha256sum /dev/mmcblk0p2", timeout=40).split()[0]
before = measure(0)
with tempfile.TemporaryDirectory() as temporary:
    source = Path(temporary) / "transfer.bin"
    source.write_bytes(bytes(range(256)) * 65536)
    expected = hashlib.sha256(source.read_bytes()).hexdigest()
    for cycle in range(1, args.cycles + 1):
        adb("push", str(source), "/tmp/silex-dma-transfer.bin")
        destination = Path(temporary) / "readback.bin"
        adb("pull", "/tmp/silex-dma-transfer.bin", str(destination))
        assert hashlib.sha256(destination.read_bytes()).hexdigest() == expected
        # Discard only clean page cache; never write test data to a partition.
        assert shell("echo 1 > /proc/sys/vm/drop_caches; sha256sum /dev/mmcblk0p33", timeout=40).split()[0] == expected_boot
        try:
            shell("nohup sh -c 'sleep 1; echo \"\" > /sys/kernel/config/usb_gadget/g1/UDC; sleep 1; echo musb-hdrc.5.auto > /sys/kernel/config/usb_gadget/g1/UDC' >/tmp/dma-rebind.log 2>&1 </dev/null &", timeout=5)
        except subprocess.SubprocessError:
            pass  # The explicitly scheduled disconnect may win the shell reply.
        time.sleep(3)
        wait_ready()
        measure(cycle)
after = samples[-1]
assert after["used"] <= before["used"] + 2048, samples
logs = shell("dmesg", timeout=20)
Path("dist/ui-development/dma-stress-dmesg.log").write_text(logs)
assert "swiotlb buffer is full" not in logs
assert shell("sha256sum /dev/mmcblk0p2", timeout=40).split()[0] == recovery
output.write_text(json.dumps(dict(kernel=kernel, boot_sha256=expected_boot,
    recovery_sha256=recovery, cycles=args.cycles, transfer_bytes_each_way=16 << 20,
    samples=samples, passed=True), indent=2))
print("PASS: USB rebinds, transfer hashes, uncached boot reads, and bounded DMA usage", flush=True)
