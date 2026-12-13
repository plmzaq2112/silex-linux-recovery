"""Root-only evdev input helper for controlled Recovery UI acceptance tests."""
import argparse
import array
import fcntl
import os
from pathlib import Path
import struct
import time


def device(name):
    for path in Path("/sys/class/input").glob("event*/device/name"):
        if path.read_text().strip() == name:
            return os.open("/dev/input/" + path.parents[1].name, os.O_RDWR)
    raise ValueError("Input device is unavailable: " + name)


def emit(fd, kind, code, value):
    os.write(fd, struct.pack("llHHi", 0, 0, kind, code, value))


def key(fd, code, down):
    emit(fd, 1, code, down)
    emit(fd, 0, 0, 0)


def tap(x, y):
    fd = device("fts_ts")
    try:
        coordinates = []
        for axis, coordinate, total in ((53, x, 720), (54, y, 1600)):
            info = array.array("i", [0] * 6)
            fcntl.ioctl(fd, 0x80184540 + axis, info, True)
            coordinates.append(info[1] + coordinate * (info[2] - info[1]) // total)
        emit(fd, 3, 47, 0)
        emit(fd, 3, 57, 42)
        emit(fd, 3, 53, coordinates[0])
        emit(fd, 3, 54, coordinates[1])
        emit(fd, 1, 330, 1)
        emit(fd, 0, 0, 0)
        time.sleep(0.06)
        emit(fd, 3, 57, -1)
        emit(fd, 1, 330, 0)
        emit(fd, 0, 0, 0)
    finally:
        os.close(fd)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("home", "power", "volume-up", "volume-down", "tap", "doubletap", "type"))
    parser.add_argument("--text", default="")
    parser.add_argument("x", type=int, nargs="?", default=0)
    parser.add_argument("y", type=int, nargs="?", default=0)
    args = parser.parse_args()
    if args.action == "type":
        keys = {}
        for letters, start, y in (("qwertyuiop", 39, 1217), ("asdfghjkl", 74, 1319), ("zxcvbnm", 145, 1421)):
            keys.update({letter: (start + index * 70, y) for index, letter in enumerate(letters)})
        keys.update({" ": (350, 1523), "\n": (638, 1523)})
        if any(character not in keys for character in args.text):
            parser.error("Type test supports the alphabet layer, spaces, and newlines")
        for character in args.text:
            tap(*keys[character])
    elif args.action in ("tap", "doubletap"):
        if not 0 <= args.x < 720 or not 0 <= args.y < 1600:
            parser.error("Coordinates exceed the tested 720x1600 display")
        tap(args.x, args.y)
        if args.action == "doubletap":
            time.sleep(0.12)
            tap(args.x, args.y)
    elif args.action == "home":
        fd = device("mt6779-keypad")
        try:
            key(fd, 115, 1); key(fd, 114, 1)
            time.sleep(0.06)
            key(fd, 115, 0); key(fd, 114, 0)
        finally:
            os.close(fd)
    else:
        code = {"power": 116, "volume-up": 115, "volume-down": 114}[args.action]
        fd = device("mtk-pmic-keys" if args.action == "power" else "mt6779-keypad")
        try:
            key(fd, code, 1)
            time.sleep(0.06)
            key(fd, code, 0)
        finally:
            os.close(fd)
