"""Atomic task snapshots shared by Recovery commands and the framebuffer UI."""
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import time
import uuid
import sys
import re
from task_progress import PREFIX

STATE_DIRECTORY = Path("/run/silex-task")
TERMINAL = {"SUCCEEDED", "FAILED", "INTERRUPTED"}
ACTIVE_PHASES = {"WAITING_SOURCE", "PREFLIGHT", "AWAITING_CONFIRMATION", "PREPARING_TARGETS", "WRITING",
                 "VERIFYING", "FORMATTING", "FINALIZING", "EXECUTING", "MOUNTING", "UNMOUNTING",
                 "CHECKING", "REPAIRING", "DELETING", "EXPORTING"}


def live_owner(state):
    if not isinstance(state, dict):
        return False
    identity, pid, start = state.get("task_id"), state.get("pid"), state.get("process_start")
    return (type(state.get("schema_version")) is int and state["schema_version"] == 1 and
            isinstance(identity, str) and re.fullmatch(r"[0-9a-f]{32}", identity) is not None and
            state.get("active") is True and isinstance(state.get("phase"), str) and state["phase"] in ACTIVE_PHASES and
            type(pid) is int and 0 < pid <= 2147483647 and isinstance(start, str) and
            re.fullmatch(r"[0-9]{1,39}", start) is not None and start == process_start(pid))


def cancellation_requested():
    try:
        state = json.loads((STATE_DIRECTORY / "current.json").read_text())
        if not isinstance(state, dict) or state.get("active") is not True:
            return False
        identity = os.environ.get("SILEX_TASK_ID", "")
        if state.get("pid") == os.getpid():
            identity = state["task_id"]
        return bool(isinstance(identity, str) and re.fullmatch(r"[0-9a-f]{32}", identity) and
                    state.get("task_id") == identity and (STATE_DIRECTORY / "cancel").read_text().strip() == identity)
    except (OSError, ValueError, KeyError):
        return False


def check_cancel():
    if cancellation_requested():
        raise ValueError("Cancelled before writing any partition")


def wait_confirmation(task=None):
    identity = task.data["task_id"] if task is not None else os.environ.get("SILEX_TASK_ID", "")
    if not identity:
        raise ValueError("Confirmation requires a live Recovery task")
    detail = "Preflight complete; confirm in Recovery before writing"
    if task is not None:
        task.update(phase="AWAITING_CONFIRMATION", detail=detail)
    print("Awaiting confirmation: " + detail, flush=True)
    while True:
        check_cancel()
        try:
            owner = json.loads((STATE_DIRECTORY / "current.json").read_text())
            alive = live_owner(owner) and owner["task_id"] == identity
        except (OSError, ValueError, KeyError):
            alive = False
        if not alive:
            raise ValueError("Confirmation task owner is no longer active")
        try:
            confirmed = (STATE_DIRECTORY / "confirm").read_text().strip() == identity
        except OSError:
            confirmed = False
        if confirmed:
            check_cancel()
            return
        time.sleep(0.1)


def write_log(stream, text):
    if stream.tell() + len(text.encode("utf-8", errors="replace")) > 4 * 1024 * 1024:
        stream.seek(0)
        stream.truncate()
        stream.write("[Log limit reached; older output discarded]\n")
    stream.write(text[-4 * 1024 * 1024:])


def process_start(pid):
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
        return "" if fields[0] in ("Z", "X") else fields[19]
    except (OSError, IndexError):
        return ""


def inherited_task():
    task_id = os.environ.get("SILEX_TASK_ID")
    if not task_id:
        return False
    try:
        current = json.loads((STATE_DIRECTORY / "current.json").read_text())
        return live_owner(current) and current["task_id"] == task_id
    except (OSError, ValueError, KeyError):
        return False


def atomic_write(path, content):
    temporary = path.with_name(path.name + "." + uuid.uuid4().hex + ".tmp")
    try:
        with temporary.open("w", encoding="utf-8") as stream:
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


@contextmanager
def operation_lock(directory=None):
    directory = directory or STATE_DIRECTORY
    directory.mkdir(parents=True, exist_ok=True)
    with (directory / "operation.lock").open("a") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise ValueError("Another Recovery task is using the device") from None
        yield


class Task:
    def __init__(self, operation, source="", directory=None):
        directory = directory or STATE_DIRECTORY
        self.directory = directory
        directory.mkdir(parents=True, exist_ok=True)
        self.data = {
            "schema_version": 1,
            "task_id": uuid.uuid4().hex,
            "operation": operation,
            "source_type": "usb" if operation == "sideload" else "device" if operation.startswith(("storage-", "system-")) else "file",
            "target_device": "dandelion",
            "partition": "",
            "bytes_done": 0,
            "bytes_total": 0,
            "result": "running",
            "check_only": operation in ("check", "image-check", "inspect"),
            "result_kind": "preflight" if operation in ("check", "image-check") else operation,
            "backend": "android" if operation in ("check", "install", "sideload") else "",
            "install_verified": False,
            "android_boot_verified": None,
            "source": str(source),
            "pid": os.getpid(),
            "process_start": process_start(os.getpid()),
            "started_at": time.monotonic(),
            "phase": "PREFLIGHT",
            "detail": "Preparing task",
            "active": True,
            "progress_known": False,
            "progress": 0,
            "log": str(directory / "current.log"),
            "error": "",
        }
        self.data["phase_started_at"] = self.data["started_at"]
        self.data["phase_timings"] = {}
        self.update()

    def update(self, **values):
        now = time.monotonic()
        previous = self.data["phase"]
        if values.get("phase", previous) != previous:
            elapsed = max(0.0, now - self.data["phase_started_at"])
            timings = dict(self.data["phase_timings"])
            timings[previous] = timings.get(previous, 0.0) + elapsed
            self.data["phase_timings"] = timings
            self.data["phase_started_at"] = now
        self.data.update(values)
        self.data["updated_at"] = now
        self.data["source_name"] = Path(self.data["source"]).name
        self.data["log_path"] = self.data["log"]
        atomic_write(self.directory / "current.json", json.dumps(self.data) + "\n")
        # This bounded, non-executable projection keeps the C UI independent of
        # a JSON library. JSON remains the authoritative task record.
        projection = []
        for key in ("schema_version", "task_id", "pid", "process_start", "operation", "source", "options", "phase", "detail", "log", "error", "active", "progress_known", "progress", "partition", "bytes_done", "bytes_total", "result_kind", "install_verified"):
            value = str(self.data.get(key, "")).replace("\n", " ").replace("\r", " ")
            limit = 512 if key in ("detail", "error", "options") else 4095
            value = value.encode("utf-8", errors="replace")[:limit].decode("utf-8", errors="ignore")
            projection.append(key + "=" + value)
        atomic_write(self.directory / "current.env", "\n".join(projection) + "\n")

    def observe(self, line):
        line = line.strip()
        if line.startswith(PREFIX):
            if not ((self.data["backend"] == "android" and self.data["operation"] in ("install", "check", "sideload")) or
                    (self.data["backend"] == "image" and self.data["operation"] in ("image-check", "image-write"))):
                return False
            try:
                event = json.loads(line[len(PREFIX):])
                partition, phase = event["partition"], event["phase"]
                done, total = event["bytes_done"], event["bytes_total"]
                if not isinstance(partition, str) or not re.fullmatch(r"[a-z0-9_]{1,64}", partition):
                    return False
                if phase not in ("PREFLIGHT", "WRITING", "VERIFYING") or type(done) is not int or type(total) is not int:
                    return False
                if not 0 <= done <= total <= 1 << 40 or not total:
                    return False
                self.update(partition=partition, phase=phase, bytes_done=done, bytes_total=total,
                            progress_known=True, progress=done * 100 // total,
                            detail=f"{phase.title()} {partition}: {done:,} / {total:,} bytes")
                return True
            except (ValueError, KeyError, TypeError):
                pass
            return False
        phase = self.data["phase"]
        if self.data["operation"] in ("delete", "export", "sha256", "inspect"):
            self.update(detail=line[:512])
            return
        if line.startswith("Android installed. Recovery SHA-256:") and self.data["backend"] == "android" and not self.data["check_only"]:
            self.update(install_verified=True)
        if line.startswith("IMG write and readback verified;") and self.data["backend"] == "image" and not self.data["check_only"]:
            self.update(install_verified=True)
        if self.data["operation"].startswith("storage-"):
            operation = self.data["operation"]
            phase = "REPAIRING" if operation.endswith("repair") else "CHECKING" if operation.endswith("check") else "MOUNTING"
        elif self.data["operation"].startswith("system-"):
            phase = "MOUNTING" if self.data["operation"].endswith("mount") and not self.data["operation"].endswith("unmount") else "UNMOUNTING"
        elif line.startswith("Awaiting confirmation:"):
            phase = "AWAITING_CONFIRMATION"
        elif line.startswith("Preparing write targets:"):
            phase = "PREPARING_TARGETS"
        elif line.startswith("Writing "):
            phase = "WRITING"
        elif "readback" in line:
            phase = "VERIFYING"
        elif "Formatting" in line or "mkfs.f2fs" in line:
            phase = "FORMATTING"
        elif "On the computer" in line:
            phase = "WAITING_SOURCE"
        self.update(phase=phase, detail=line[:512],
                    **({"progress_known": False} if phase != self.data["phase"] else {}))

    def finish(self, success, error=""):
        self.update(phase="SUCCEEDED" if success else "FAILED", active=False,
                    result="succeeded" if success else "failed",
                    progress_known=success or self.data["progress_known"], progress=100 if success else self.data["progress"],
                    detail="Task completed" if success else "Task failed", error=error)


class TaskOutput:
    def __init__(self, original, log, task):
        self.original, self.log, self.task = original, log, task
        self.pending = ""

    def write(self, text):
        self.original.write(text)
        write_log(self.log, text)
        self.pending += text
        # Bound unterminated output from maintenance commands.
        if len(self.pending) > 8192 and "\n" not in self.pending:
            self.task.observe(self.pending[-512:])
            self.pending = ""
        while "\n" in self.pending:
            line, self.pending = self.pending.split("\n", 1)
            if line:
                self.task.observe(line)
        return len(text)

    def flush(self):
        self.original.flush()
        self.log.flush()

    def fileno(self):
        return self.original.fileno()


@contextmanager
def task_session(operation, source):
    if inherited_task():
        yield
        return
    with operation_lock():
        task = Task(operation, source)
        with open(task.data["log"], "w", buffering=1) as log:
            original = sys.stdout
            sys.stdout = TaskOutput(original, log, task)
            try:
                yield
            except BaseException as error:
                task.finish(False, str(error))
                raise
            else:
                task.finish(True)
            finally:
                sys.stdout.flush()
                sys.stdout = original
