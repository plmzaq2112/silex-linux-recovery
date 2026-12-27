"""Read an OTA ZIP on demand over the standard ADB sideload-host protocol."""
import contextlib
import io
import json
import os
from pathlib import Path
import signal
import sys
import zipfile
from package_info import describe, report
from collections import OrderedDict

from android_ota import run_archive

STATE = Path("/run/silex-sideload")


def disconnected(signum, frame):
    signal.signal(signal.SIGHUP, signal.SIG_IGN)
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    raise OSError("ADB sideload session was disconnected")


class SideloadFile(io.RawIOBase):
    def __init__(self, source, target, size, block_size):
        super().__init__()
        if not 0 < size <= 128 << 30 or not 4096 <= block_size <= 1 << 20:
            raise ValueError("Invalid sideload size or block size")
        if (size + block_size - 1) // block_size > 99999999:
            raise ValueError("Too many sideload blocks")
        self.source = source
        self.target = target
        self.size = size
        self.block_size = block_size
        self.position = 0
        self.cache = OrderedDict()
        self.cache_limit = max(1, (4 << 20) // block_size)
        self.name = "/sideload/package.zip"
        self.sideload_source = True

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self.position

    def seek(self, offset, whence=io.SEEK_SET):
        bases = {io.SEEK_SET: 0, io.SEEK_CUR: self.position, io.SEEK_END: self.size}
        if whence not in bases or bases[whence] + offset < 0:
            raise ValueError("Invalid sideload seek")
        self.position = bases[whence] + offset
        return self.position

    def read(self, size=-1):
        remaining = max(0, self.size - self.position)
        size = remaining if size is None or size < 0 else min(size, remaining)
        result = bytearray()
        while size:
            block = self.position // self.block_size
            if block not in self.cache:
                self.target.write(f"{block:08d}".encode("ascii"))
                self.target.flush()
                length = min(self.block_size, self.size - block * self.block_size)
                content = bytearray()
                while len(content) < length:
                    chunk = self.source.read(length - len(content))
                    if not chunk:
                        raise OSError("ADB sideload disconnected")
                    content.extend(chunk)
                self.cache[block] = bytes(content)
                if len(self.cache) > self.cache_limit:
                    self.cache.popitem(last=False)
            self.cache.move_to_end(block)
            offset = self.position % self.block_size
            chunk = self.cache[block][offset:offset + size]
            result.extend(chunk)
            self.position += len(chunk)
            size -= len(chunk)
        return bytes(result)


def main():
    signal.signal(signal.SIGHUP, disconnected)
    signal.signal(signal.SIGTERM, disconnected)
    # Preserve private protocol descriptors before redirecting process-wide
    # stdio. Python redirects alone do not cover mkfs or other subprocesses.
    protocol_in = os.fdopen(os.dup(sys.stdin.fileno()), "rb", buffering=0)
    protocol_out = os.fdopen(os.dup(sys.stdout.fileno()), "wb", buffering=0)
    request = STATE / "request.json"
    active = STATE / "active.json"
    log_path = STATE / "install.log"
    result = {"success": False}
    try:
        os.rename(request, active)
    except OSError:
        protocol_in.close()
        protocol_out.close()
        return 1
    try:
        options = json.loads(active.read_text())
        if options.get("task_id"):
            os.environ["SILEX_TASK_ID"] = options["task_id"]
        if options.get("require_confirm"):
            os.environ["SILEX_REQUIRE_CONFIRM"] = "1"
        size, block_size = map(int, sys.argv[1:])
        with log_path.open("a", buffering=1) as log, contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
            os.dup2(log.fileno(), 1)
            os.dup2(log.fileno(), 2)
            with open(os.devnull, "rb") as null_input:
                os.dup2(null_input.fileno(), 0)
            print(f"ADB sideload connected: {size} bytes, {block_size}-byte blocks", flush=True)
            with SideloadFile(protocol_in, protocol_out, size, block_size) as source:
                with zipfile.ZipFile(source) as archive:
                    report(describe(archive))
                    arguments = (archive, options["check"], options["replace_super"], options["format_data"])
                    if options.get("wipe_cache"):
                        if options.get("require_confirm") is not True:
                            raise ValueError("Double wipe requires final confirmation")
                        run_archive(*arguments, wipe_cache=True)
                    else:
                        run_archive(*arguments)
            result["success"] = True
    except Exception as error:
        result["error"] = str(error)
        with log_path.open("a") as log:
            print(f"Sideload failed: {error}", file=log)
    finally:
        # Once a result is being committed, the host may close the transport.
        # Treat that close as completion instead of interrupting Python exit.
        signal.signal(signal.SIGHUP, signal.SIG_IGN)
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        (STATE / "result.tmp").write_text(json.dumps(result) + "\n")
        os.replace(STATE / "result.tmp", STATE / "result.json")
        active.unlink(missing_ok=True)
        # The host's sideload progress is a transfer indicator. The Recovery
        # result and install log carry the actual installation outcome.
        try:
            protocol_out.write(b"DONEDONE")
            protocol_out.flush()
        except OSError:
            pass
        protocol_in.close()
        protocol_out.close()
    return 0 if result["success"] else 1


if __name__ == "__main__":
    sys.exit(main())
