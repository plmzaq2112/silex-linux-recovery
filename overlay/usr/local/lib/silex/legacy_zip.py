"""Run the trusted Silex installer while retaining both Recovery locks."""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import zipfile

from android_ota import installation_lock
from package_info import describe, verify_silex
from task_state import inherited_task, task_session


def run(package):
    with installation_lock(), task_session("install", package):
        with zipfile.ZipFile(package) as archive:
            information = describe(archive)
            if "fields" not in information:
                raise ValueError("Expected a Silex package")
            verify_silex(archive, information)
            member = archive.getinfo("META-INF/com/google/android/update-binary")
            if member.file_size > 4 * 1024 * 1024:
                raise ValueError("Silex installer exceeds the supported size")
            with tempfile.TemporaryDirectory(prefix="silex-upd.", dir="/tmp") as temporary:
                installer = Path(temporary) / "update-binary"
                installer.write_bytes(archive.read(member))
                installer.chmod(0o700)
                subprocess.run([str(installer), "3", "1", package], check=True)


def main():
    package = str(Path(sys.argv[1]).resolve(strict=True))
    if not inherited_task():
        os.execvp("silex-task", ["silex-task", "install", package])
    def interrupted(signum, frame):
        raise InterruptedError("Silex installer was interrupted")
    for signum in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, interrupted)
    run(package)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.CalledProcessError) as error:
        sys.exit(f"silex-flash: {error}")
