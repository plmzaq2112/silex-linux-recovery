"""Bounded progress events reporting actual processed bytes, not host transfer %."""
import json
import sys
from time import monotonic

PREFIX = "SILEX_PROGRESS "


class Progress:
    def __init__(self, partition, phase, total):
        self.partition, self.phase, self.total = partition, phase, total
        self.done = self.reported = 0
        self.last = monotonic()
        self.emit()

    def emit(self):
        event = PREFIX + json.dumps({"partition": self.partition, "phase": self.phase,
                "bytes_done": self.done, "bytes_total": self.total}, separators=(",", ":"))
        task = getattr(sys.stdout, "task", None)
        if task is not None:
            task.observe(event)
            print(task.data["detail"], flush=True)
        else:
            print(event, flush=True)
        self.reported, self.last = self.done, monotonic()

    def advance(self, length):
        self.done += length
        if not 0 <= self.done <= self.total:
            raise ValueError("Progress exceeds the declared byte range")
        if self.done == self.total or self.done - self.reported >= 16 << 20 or monotonic() - self.last >= 0.5:
            self.emit()
