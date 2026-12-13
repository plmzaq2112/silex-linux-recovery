"""Mount identities are compared by device number, never by alias spelling."""
from pathlib import Path


def unescape_mount(text):
    for encoded, value in (("\\040", " "), ("\\011", "\t"), ("\\012", "\n"), ("\\134", "\\")):
        text = text.replace(encoded, value)
    return text


def mounts(device_number, text=None):
    text = Path("/proc/self/mountinfo").read_text() if text is None else text
    found = []
    for line in text.splitlines():
        fields = line.split()
        if len(fields) >= 7 and fields[2] == device_number:
            found.append((unescape_mount(fields[4]), fields[5].split(",")))
    return found
