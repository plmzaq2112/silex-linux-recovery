/* Corrupt projections must never be accepted as completed tasks. */
#define _GNU_SOURCE
#include <assert.h>
#include "../src/silex-task-protocol.h"
#include "../src/silex-task-json.h"

static const char *names[] = { "schema_version", "task_id", "pid", "process_start", "operation", "source",
    "options", "phase", "detail", "log", "error", "active", "progress_known", "progress", "partition",
    "bytes_done", "bytes_total", "result_kind", "install_verified" };
static const char *values[] = { "1", "0123456789abcdef0123456789abcdef", "12", "123", "install", "/tmp/ROM.zip",
    "Data: preserve", "PREFLIGHT", "Preparing", "/run/silex-task/current.log", "", "True", "True", "0", "boot",
    "0", "10", "install", "False" };

static char *record(const char *key, const char *value) {
    char *result = NULL;
    size_t length;
    FILE *file = open_memstream(&result, &length);
    assert(file);
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++)
        fprintf(file, "%s=%s\n", names[i], key && !strcmp(key, names[i]) ? value : values[i]);
    assert(fclose(file) == 0);
    return result;
}

static int parse(const char *text, size_t length, struct silex_task_snapshot *result) {
    FILE *file = fmemopen((void *)text, length, "r");
    assert(file);
    const char *error = silex_task_parse(file, result);
    fclose(file);
    return error == NULL;
}

static void reject(const char *key, const char *value) {
    char *text = record(key, value);
    struct silex_task_snapshot result, before;
    memset(&result, 0xa5, sizeof(result));
    before = result;
    assert(!parse(text, strlen(text), &result));
    assert(!memcmp(&before, &result, sizeof(result)));
    free(text);
}

static const char *audit(const char *text, size_t length, const struct silex_task_snapshot *expected) {
    FILE *file = fmemopen((void *)text, length, "r");
    assert(file);
    const char *error = silex_task_json_matches(file, expected);
    fclose(file);
    return error;
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        FILE *file = fopen(argv[1], "r");
        if (!file) return 2;
        struct silex_task_snapshot snapshot;
        const char *error = silex_task_parse(file, &snapshot);
        fclose(file);
        if (error) { fprintf(stderr, "%s\n", error); return 1; }
        if (argc == 3) {
            if (!strcmp(argv[2], "owner")) {
                if (!silex_task_owner_alive(&snapshot)) return 3;
            } else {
                file = fopen(argv[2], "r");
                if (!file) return 4;
                error = silex_task_json_matches(file, &snapshot);
                fclose(file);
                if (error) { fprintf(stderr, "%s\n", error); return 5; }
            }
        }
        printf("%s %s\n", snapshot.id, snapshot.phase);
        return 0;
    }
    char *text = record(NULL, NULL);
    struct silex_task_snapshot running;
    assert(parse(text, strlen(text), &running));
    assert(running.active && running.pid == 12 && !strcmp(running.phase, "PREFLIGHT"));
    const char *json = "{\"schema_version\":1,\"task_id\":\"0123456789abcdef0123456789abcdef\",\"pid\":12,"
        "\"process_start\":\"123\",\"operation\":\"install\",\"phase\":\"PREFLIGHT\",\"active\":true,"
        "\"progress_known\":true,\"progress\":0,\"bytes_done\":0,\"bytes_total\":10,\"result_kind\":\"install\","
        "\"install_verified\":false,\"partition\":\"boot\",\"extension\":{\"phase\":\"FAILED\",\"unicode\":\"\\u4e2d\",\"list\":[null,false,1e2]}}";
    assert(!audit(json, strlen(json), &running));
    /* A valid identity and byte count must not display another partition. */
    struct silex_task_snapshot other_partition = running;
    snprintf(other_partition.partition, sizeof(other_partition.partition), "system");
    assert(audit(json, strlen(json), &other_partition));
    for (size_t length = 0; length < strlen(json); length++) assert(audit(json, length, &running));
    unsigned seed = 0x12345678;
    for (int iteration = 0; iteration < 2048; iteration++) {
        char noise[256];
        for (size_t i = 0; i < sizeof(noise); i++) { seed = seed * 1664525U + 1013904223U; noise[i] = (char)(seed >> 24); }
        assert(audit(noise, sizeof(noise), &running));
    }
    for (size_t length = 0; length < strlen(text); length++) {
        struct silex_task_snapshot output;
        assert(!parse(text, length, &output));
    }
    char *duplicate = malloc(strlen(text) + 32);
    assert(duplicate);
    sprintf(duplicate, "%sphase=SUCCEEDED\n", text);
    struct silex_task_snapshot output;
    assert(!parse(duplicate, strlen(duplicate), &output));
    sprintf(duplicate, "%soptional_future_field=yes\n", text);
    assert(parse(duplicate, strlen(duplicate), &output));
    free(duplicate);
    char *corrupt = strdup(text);
    assert(corrupt);
    corrupt[10] = 0;
    assert(!parse(corrupt, strlen(text), &output));
    free(corrupt);
    free(text);

    const char *bad[][2] = {
        {"schema_version", "2"}, {"schema_version", "1junk"}, {"pid", "-1"}, {"pid", "0"},
        {"pid", "184467440737095516160"}, {"process_start", "stale"}, {"process_start", "0"},
        {"task_id", "short"}, {"task_id", "0123456789abcdef0123456789abcdeg"},
        {"active", "false"}, {"active", "1"}, {"progress_known", "Truejunk"}, {"install_verified", "true"},
        {"progress", "nan"}, {"progress", "-1"}, {"progress", "101"}, {"progress", " 1"},
        {"progress", "18446744073709551616"}, {"bytes_done", "11"}, {"bytes_total", "1099511627777"},
        {"phase", "SUCCEEDED"}, {"phase", "UNKNOWN"}, {"active", "False"}, {"log", "/dev/mmcblk0p33"},
        {"operation", "install; reboot"}, {"result_kind", "invented"}
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) reject(bad[i][0], bad[i][1]);
    char oversized[5000];
    memset(oversized, 'x', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = 0;
    reject("source", oversized);
    oversized[520] = 0;
    reject("error", oversized);

    struct silex_task_snapshot next = running;
    strcpy(next.phase, "WRITING");
    assert(silex_task_consistent(&running, &next));
    next.pid++;
    assert(!silex_task_consistent(&running, &next));
    next = running;
    strcpy(next.process_start, "456");
    assert(!silex_task_consistent(&running, &next));
    next = running;
    strcpy(next.source, "/tmp/different.zip");
    assert(!silex_task_consistent(&running, &next));
    struct silex_task_snapshot completed = running;
    completed.active = 0;
    strcpy(completed.phase, "SUCCEEDED");
    assert(!silex_task_consistent(&completed, &running));
    assert(silex_task_consistent(&completed, &completed));
    next = completed;
    strcpy(next.phase, "FAILED");
    assert(!silex_task_consistent(&completed, &next));
    next = running;
    next.id[0] = 'f';
    assert(silex_task_consistent(&completed, &next));
    next.pid = INT_MAX;
    assert(!silex_task_owner_alive(&next));
    return 0;
}
