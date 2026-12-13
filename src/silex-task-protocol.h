/* Strict reader for the bounded schema-v1 UI projection. Never execute it. */
#ifndef SILEX_TASK_PROTOCOL_H
#define SILEX_TASK_PROTOCOL_H
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct silex_task_snapshot {
    char id[80], operation[80], phase[80], detail[520], source[PATH_MAX], log[PATH_MAX], error[520], options[520], partition[80];
    unsigned long long bytes_done, bytes_total;
    char result_kind[80];
    int install_verified, active, progress_known, progress;
    long pid;
    char process_start[40];
};

static int silex_task_number(const char *text, unsigned long long maximum, unsigned long long *number) {
    if (!*text || strspn(text, "0123456789") != strlen(text)) return 0;
    errno = 0;
    *number = strtoull(text, NULL, 10);
    return errno != ERANGE && *number <= maximum;
}

static int silex_task_terminal(const char *phase) {
    return !strcmp(phase, "SUCCEEDED") || !strcmp(phase, "FAILED") || !strcmp(phase, "INTERRUPTED");
}

static int silex_task_phase(const char *phase) {
    const char *allowed[] = { "WAITING_SOURCE", "PREFLIGHT", "AWAITING_CONFIRMATION", "PREPARING_TARGETS",
        "WRITING", "VERIFYING", "FORMATTING", "FINALIZING", "EXECUTING", "MOUNTING", "UNMOUNTING",
        "CHECKING", "REPAIRING", "DELETING", "EXPORTING", "SUCCEEDED", "FAILED", "INTERRUPTED" };
    for (size_t i = 0; i < sizeof(allowed) / sizeof(*allowed); i++) if (!strcmp(phase, allowed[i])) return 1;
    return 0;
}

static inline int silex_task_owner_alive(const struct silex_task_snapshot *task) {
    char path[80], contents[2048];
    snprintf(path, sizeof(path), "/proc/%ld/stat", task->pid);
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    int readable = fgets(contents, sizeof(contents), file) != NULL;
    fclose(file);
    if (!readable) return 0;
    char *end = strrchr(contents, ')'), *save = NULL;
    char *field = end ? strtok_r(end + 1, " ", &save) : NULL;
    if (!field || *field == 'Z' || *field == 'X') return 0;
    for (int i = 0; field && i < 19; i++) field = strtok_r(NULL, " ", &save);
    return field && !strcmp(field, task->process_start);
}

/* Result is committed only after the entire file and its invariants pass. */
static const char *silex_task_parse(FILE *file, struct silex_task_snapshot *result) {
    const char *keys[] = { "schema_version", "task_id", "pid", "process_start", "operation", "source",
        "options", "phase", "detail", "log", "error", "active", "progress_known", "progress",
        "partition", "bytes_done", "bytes_total", "result_kind", "install_verified" };
    struct silex_task_snapshot candidate = {0};
    unsigned seen = 0;
    size_t total = 0;
    char line[4400];
    while (fgets(line, sizeof(line), file)) {
        size_t length = strlen(line);
        total += length;
        if (!length || line[length - 1] != '\n' || total > 32768)
            return "Truncated or oversized task state";
        line[--length] = 0;
        if (length && line[length - 1] == '\r') line[--length] = 0;
        char *value = strchr(line, '=');
        if (!value) return "Malformed task field";
        *value++ = 0;
        unsigned index;
        for (index = 0; index < sizeof(keys) / sizeof(*keys); index++) if (!strcmp(line, keys[index])) break;
        if (index == sizeof(keys) / sizeof(*keys)) continue; /* Bounded optional extensions. */
        if (seen & (1U << index)) return "Duplicate task field";
        seen |= 1U << index;
        char *destination = NULL;
        size_t capacity = 0;
        unsigned long long number;
#define TASK_COPY(field) do { destination = candidate.field; capacity = sizeof(candidate.field); } while (0)
        switch (index) {
        case 0:
            if (strcmp(value, "1")) return "Unsupported task state version";
            break;
        case 1: TASK_COPY(id); break;
        case 2:
            if (!silex_task_number(value, INT_MAX, &number) || !number) return "Invalid task PID";
            candidate.pid = (long)number;
            break;
        case 3: TASK_COPY(process_start); break;
        case 4: TASK_COPY(operation); break;
        case 5: TASK_COPY(source); break;
        case 6: TASK_COPY(options); break;
        case 7: TASK_COPY(phase); break;
        case 8: TASK_COPY(detail); break;
        case 9: TASK_COPY(log); break;
        case 10: TASK_COPY(error); break;
        case 11: case 12: case 18:
            if (strcmp(value, "True") && strcmp(value, "False")) return "Invalid task boolean";
            if (index == 11) candidate.active = !strcmp(value, "True");
            else if (index == 12) candidate.progress_known = !strcmp(value, "True");
            else candidate.install_verified = !strcmp(value, "True");
            break;
        case 13:
            if (!silex_task_number(value, 100, &number)) return "Invalid task percentage";
            candidate.progress = (int)number;
            break;
        case 14: TASK_COPY(partition); break;
        case 15: case 16:
            if (!silex_task_number(value, 1ULL << 40, &number)) return "Invalid task byte count";
            if (index == 15) candidate.bytes_done = number;
            else candidate.bytes_total = number;
            break;
        case 17: TASK_COPY(result_kind); break;
        }
#undef TASK_COPY
        if (destination) {
            if (strlen(value) >= capacity) return "Task text exceeds field limit";
            memcpy(destination, value, strlen(value) + 1);
        }
    }
    if (ferror(file)) return "Cannot read task state";
    if (seen != (1U << (sizeof(keys) / sizeof(*keys))) - 1) return "Missing task field";
    if (strlen(candidate.id) != 32 || strspn(candidate.id, "0123456789abcdef") != 32)
        return "Invalid task identity";
    unsigned long long start;
    if (!silex_task_number(candidate.process_start, ULLONG_MAX, &start) || !start)
        return "Invalid task process identity";
    if (!candidate.operation[0] || strspn(candidate.operation, "abcdefghijklmnopqrstuvwxyz0123456789-_") != strlen(candidate.operation))
        return "Invalid task operation";
    if (!silex_task_phase(candidate.phase) || candidate.active == silex_task_terminal(candidate.phase))
        return "Task phase and activity disagree";
    if (candidate.bytes_done > candidate.bytes_total) return "Task byte counts disagree";
    if (strcmp(candidate.log, "/run/silex-task/current.log")) return "Unexpected task log path";
    if (strcmp(candidate.result_kind, candidate.operation) && strcmp(candidate.result_kind, "preflight"))
        return "Unknown task result kind";
    if (!strcmp(candidate.phase, "SUCCEEDED") && (!candidate.progress_known || candidate.progress != 100))
        return "Incomplete success record";
    if (candidate.install_verified && (!strcmp(candidate.result_kind, "preflight") ||
            (strcmp(candidate.operation, "install") && strcmp(candidate.operation, "sideload") && strcmp(candidate.operation, "image-write")) ||
            (strcmp(candidate.phase, "VERIFYING") && strcmp(candidate.phase, "FINALIZING") && !silex_task_terminal(candidate.phase))))
        return "Write verification conflicts with task result";
    *result = candidate;
    return NULL;
}

/* A committed result cannot restart or change owner under the same UUID. */
static int silex_task_consistent(const struct silex_task_snapshot *previous, const struct silex_task_snapshot *next) {
    if (strlen(previous->id) != 32 || strcmp(previous->id, next->id)) return 1;
    if (previous->pid != next->pid || strcmp(previous->process_start, next->process_start) ||
        strcmp(previous->operation, next->operation) || strcmp(previous->source, next->source)) return 0;
    /* INTERRUPTED may have been inferred from owner death by the UI. */
    if (!strcmp(previous->phase, "SUCCEEDED") || !strcmp(previous->phase, "FAILED"))
        return !next->active && !strcmp(previous->phase, next->phase);
    return 1;
}
#endif
