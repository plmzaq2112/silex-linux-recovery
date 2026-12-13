"""Capture a Recovery incident over ACM; forced reboot requires explicit opt-in."""
import argparse
import base64
from pathlib import Path
import time
import serial

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--port", default="COM6")
parser.add_argument("--force-bootloader", action="store_true", help="requires operator approval: bypasses filesystem sync")
args = parser.parse_args()
with serial.Serial(args.port, 115200, timeout=0.2, write_timeout=3) as port:
    port.write(b"\r\necho INCIDENT_BEGIN; cat /proc/uptime; cat /proc/mounts; ps; dmesg; echo INCIDENT_END\r\n")
    captured = bytearray()
    until = time.monotonic() + 20
    while time.monotonic() < until:
        captured.extend(port.read(8192))
        if captured.endswith(b"INCIDENT_END\r\r\n~ # ") or b"\r\nINCIDENT_END\r" in captured:
            break
    Path("dist/ui-development/dma-incident-serial.log").write_bytes(captured)
    if b"swiotlb buffer is full" not in captured:
        raise RuntimeError("Expected incident was not confirmed; refusing forced reboot")
    print("Saved DMA exhaustion incident via ACM", flush=True)
    if args.force_bootloader:
        payload = '''import ctypes
libc = ctypes.CDLL(None, use_errno=True)
print("FORCE_RESTART_BOOTLOADER", flush=True)
result = libc.syscall(ctypes.c_long(142), ctypes.c_long(0xfee1dead), ctypes.c_long(0x28121969), ctypes.c_long(0xa1b2c3d4), ctypes.c_char_p(b"bootloader"))
raise OSError(ctypes.get_errno(), "restart2 returned")
'''
        encoded = base64.b64encode(payload.encode()).decode()
        command = f'''python3 -c "import base64; exec(base64.b64decode('{encoded}'))"\r\n'''
        port.write(command.encode())
        until = time.monotonic() + 8
        while time.monotonic() < until:
            try:
                data = port.read(4096)
            except serial.SerialException:
                break
            if data:
                print(data.decode(errors="replace"), end="", flush=True)
