# Recovery task protocol v1

`/run/silex-task/current.json` is the authoritative task snapshot. `current.env`
is its bounded, non-executable projection for the native UI. Both are written to
temporary files, flushed and atomically replaced. They are separate replacements,
so consumers must bind results to `task_id` rather than treating the two files as
one transaction. `/run` is lost at reboot.
The native UI also validates the authoritative JSON syntax and compares critical
identity, phase, activity, current partition, progress and write-verification fields. Reading is
bounded to 64 KiB and nesting to 32. Publication skew is retried up to three
times with 1ms intervals; disagreement never becomes a success result.
A missing projection while authoritative JSON exists is an error, including
on a fresh UI process without any cached record.

The JSON record includes `schema_version`, `task_id`, `operation`, `source_type`,
`source`, `source_name`, `target_device`, `phase`, `partition`, `bytes_done`,
`bytes_total`, `progress_known`, `progress`, `log`, `log_path`, `started_at`,
`updated_at`, `phase_started_at`, `phase_timings`, `result`, `error`, `pid`,
`process_start`, `check_only`, `result_kind`, `backend`, `install_verified` and
`android_boot_verified`. The source/log aliases preserve the original fields.
Times and accumulated phase durations use the device's monotonic clock. Repeated
visits to a phase accumulate; ordinary detail updates do not restart its timer.

The UI projection requires all of these fields exactly once:

| Field | Accepted representation |
| --- | --- |
| schema_version | Exactly `1` |
| task_id | 32 lowercase hexadecimal characters |
| pid | Positive decimal integer, at most INT_MAX |
| process_start | Positive decimal Linux process start tick |
| operation | Nonempty ASCII lowercase letters, digits, hyphens or underscores; under 80 bytes |
| source, log | Under PATH_MAX bytes; log must be `/run/silex-task/current.log` |
| options, detail, error | Producer bounds each to 512 UTF-8 bytes; full values remain in JSON |
| phase | A known task phase |
| active, progress_known, install_verified | Exactly `True` or `False` |
| progress | Decimal integer 0 through 100 |
| partition, result_kind | Under 80 bytes; kind is the operation or `preflight` |
| bytes_done, bytes_total | Decimal integers, done <= total <= 1 TiB |

Every line must end in a newline; total input is at most 32 KiB. Truncation,
duplicate/missing fields, overflow, unknown phases, inconsistent activity or
incomplete success records are protocol errors. Bounded unknown extension fields
can be ignored. Text is copied only after the entire snapshot validates.

Phases are WAITING_SOURCE, PREFLIGHT, AWAITING_CONFIRMATION, PREPARING_TARGETS,
WRITING, VERIFYING, FORMATTING, FINALIZING, EXECUTING, MOUNTING, UNMOUNTING,
CHECKING, REPAIRING, DELETING, EXPORTING, SUCCEEDED, FAILED and INTERRUPTED.
The final three require inactive state; the others require active state.
SUCCEEDED requires known 100% task completion. This does not imply Android boot.

A UUID's owner PID/start tick, operation and source cannot change. A committed
SUCCEEDED/FAILED result cannot restart or change to the other terminal result.
The UI keeps the last valid record separately from protocol-error display state,
so repeated reads cannot bypass this check. A different record cannot replace
a running task whose owner still exists. Dead/reused/zombie owners are detected;
an active record without a live owner becomes INTERRUPTED in the UI.
Backend inheritance and final confirmation also require typed JSON identity,
an actual boolean active flag and a live, non-zombie owner. A stale inherited
environment variable cannot hide cancellation of a task owned by this process.

Preflight results cannot claim verified writes. Only install, sideload and
image-write can set `install_verified`; `android_boot_verified` stays null until
a separate boot verification exists. A later transport failure can coexist with
completed write verification and must retain that distinction.

UI/CLI jobs use the operation flock; installation, IMG and storage workers also
hold the flash flock. UI and ADB power operations check both locks. This prevents
accidental overlap; root shell and trusted root package scripts remain privileged.
Confirmation/cancellation files contain the exact UUID. Cancellation wins before
the write boundary; no general cancellation is offered during partition writes.

The UI log export verifies the current UUID before and after the bounded copy,
then atomically publishes its snapshot. A task change or failed copy does not
replace an earlier good export. To keep full JSON result and stage durations
before reboot, also pull the metadata:

```text
adb pull /run/silex-task/current.json task-result.json
adb pull /run/silex-task/current.log task.log
```

Validation: `tests/test_task_protocol.c` exercises truncation at every offset,
field/type/range errors and result transitions. `tests/test_task_protocol.py`
feeds real Python-generated snapshots to that C reader, including owner identity,
UTF-8 bounds and write/preflight distinctions. `tests/test_ui.c` drives the actual
UI reader through repeated invalid records, dead owners, missing state and valid
recovery. Phone integration passed malformed projections, stale success under
warm and cold starts, missing projections, recovery and ordinary task results.
`device_task_protocol.py` and `device_task_cold_state.py` retain that evidence;
continuous original-ROM progress also passed a read-only sideload run with 135
visible Busy samples and no protocol errors. This is not a write/boot acceptance.
