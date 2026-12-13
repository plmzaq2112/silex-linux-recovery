/* Bounded JSON syntax reader and critical-field audit for the UI projection. */
#ifndef SILEX_TASK_JSON_H
#define SILEX_TASK_JSON_H
#include "silex-task-protocol.h"

struct task_json_cursor { const unsigned char *p, *end; };
static void task_json_space(struct task_json_cursor *c) {
    while (c->p < c->end && strchr(" \r\n\t", *c->p) && *c->p) c->p++;
}
static int task_json_string(struct task_json_cursor *c, char *out, size_t capacity) {
    if (c->p == c->end || *c->p++ != '"') return 0;
    size_t count = 0;
    while (c->p < c->end) {
        unsigned value = *c->p++;
        if (value == '"') { if (out) out[count] = 0; return 1; }
        if (value < 32) return 0;
        if (value == '\\') {
            if (c->p == c->end) return 0;
            value = *c->p++;
            if (value == 'u') {
                value = 0;
                for (int i = 0; i < 4; i++) {
                    if (c->p == c->end) return 0;
                    unsigned digit = *c->p++;
                    if (digit >= '0' && digit <= '9') digit -= '0';
                    else if (digit >= 'a' && digit <= 'f') digit -= 'a' - 10;
                    else if (digit >= 'A' && digit <= 'F') digit -= 'A' - 10;
                    else return 0;
                    value = value * 16 + digit;
                }
            } else if (value == 'b') value = '\b';
            else if (value == 'f') value = '\f';
            else if (value == 'n') value = '\n';
            else if (value == 'r') value = '\r';
            else if (value == 't') value = '\t';
            else if (value != '"' && value != '\\' && value != '/') return 0;
        }
        if (out) {
            /* Critical metadata and key names are ASCII; unknown values may be Unicode. */
            if (!value || value > 127 || count + 1 >= capacity) return 0;
            out[count++] = (char)value;
        }
    }
    return 0;
}
static int task_json_number(struct task_json_cursor *c) {
    if (c->p < c->end && *c->p == '-') c->p++;
    if (c->p == c->end) return 0;
    if (*c->p == '0') c->p++;
    else {
        if (*c->p < '1' || *c->p > '9') return 0;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
    }
    if (c->p < c->end && *c->p == '.') {
        c->p++;
        const unsigned char *first = c->p;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
        if (c->p == first) return 0;
    }
    if (c->p < c->end && (*c->p == 'e' || *c->p == 'E')) {
        c->p++;
        if (c->p < c->end && (*c->p == '-' || *c->p == '+')) c->p++;
        const unsigned char *first = c->p;
        while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
        if (c->p == first) return 0;
    }
    return 1;
}
static int task_json_literal(struct task_json_cursor *c, const char *literal) {
    size_t length = strlen(literal);
    if ((size_t)(c->end - c->p) < length || memcmp(c->p, literal, length)) return 0;
    c->p += length;
    return 1;
}
static int task_json_skip(struct task_json_cursor *c, unsigned depth) {
    if (depth > 32) return 0;
    task_json_space(c);
    if (c->p == c->end) return 0;
    if (*c->p == '"') return task_json_string(c, NULL, 0);
    if (*c->p == '{' || *c->p == '[') {
        int object = *c->p++ == '{';
        unsigned char close = object ? '}' : ']';
        task_json_space(c);
        if (c->p < c->end && *c->p == close) { c->p++; return 1; }
        for (;;) {
            if (object) {
                if (!task_json_string(c, NULL, 0)) return 0;
                task_json_space(c);
                if (c->p == c->end || *c->p++ != ':') return 0;
            }
            if (!task_json_skip(c, depth + 1)) return 0;
            task_json_space(c);
            if (c->p == c->end) return 0;
            if (*c->p == close) { c->p++; return 1; }
            if (*c->p++ != ',') return 0;
            task_json_space(c);
        }
    }
    if (*c->p == 't') return task_json_literal(c, "true");
    if (*c->p == 'f') return task_json_literal(c, "false");
    if (*c->p == 'n') return task_json_literal(c, "null");
    return task_json_number(c);
}

static const char *silex_task_json_matches(FILE *file, const struct silex_task_snapshot *expected) {
    unsigned char contents[65537];
    size_t length = fread(contents, 1, sizeof(contents), file);
    if (ferror(file) || length > 65536) return "Authoritative task JSON is unreadable or oversized";
    struct task_json_cursor c = { contents, contents + length };
    const char *keys[] = { "schema_version", "task_id", "pid", "process_start", "operation", "phase", "active",
        "progress_known", "progress", "bytes_done", "bytes_total", "result_kind", "install_verified", "partition" };
    unsigned seen = 0;
    task_json_space(&c);
    if (c.p == c.end || *c.p++ != '{') return "Invalid authoritative task JSON";
    for (;;) {
        task_json_space(&c);
        char key[80];
        if (!task_json_string(&c, key, sizeof(key))) return "Invalid JSON task key";
        task_json_space(&c);
        if (c.p == c.end || *c.p++ != ':') return "Invalid JSON task field";
        task_json_space(&c);
        unsigned index;
        for (index = 0; index < sizeof(keys) / sizeof(*keys); index++) if (!strcmp(key, keys[index])) break;
        if (index == sizeof(keys) / sizeof(*keys)) {
            if (!task_json_skip(&c, 0)) return "Invalid JSON extension value";
        } else {
            if (seen & (1U << index)) return "Duplicate JSON task field";
            seen |= 1U << index;
            const char *text = NULL;
            switch (index) {
            case 1: text = expected->id; break;
            case 3: text = expected->process_start; break;
            case 4: text = expected->operation; break;
            case 5: text = expected->phase; break;
            case 11: text = expected->result_kind; break;
            case 13: text = expected->partition; break;
            }
            if (text) {
                char actual[80];
                if (!task_json_string(&c, actual, sizeof(actual)) || strcmp(actual, text)) return "JSON and UI task identity or phase disagree";
            } else if (index == 6 || index == 7 || index == 12) {
                int wanted = index == 6 ? expected->active : index == 7 ? expected->progress_known : expected->install_verified;
                if (!task_json_literal(&c, wanted ? "true" : "false")) return "JSON and UI task flags disagree";
            } else {
                const unsigned char *start = c.p;
                if (!task_json_number(&c) || c.p - start > 20) return "Invalid JSON task number";
                char number[24];
                memcpy(number, start, (size_t)(c.p - start));
                number[c.p - start] = 0;
                unsigned long long actual, wanted = index == 0 ? 1 : index == 2 ? (unsigned long long)expected->pid :
                    index == 8 ? (unsigned long long)expected->progress : index == 9 ? expected->bytes_done : expected->bytes_total;
                if (!silex_task_number(number, ULLONG_MAX, &actual) || actual != wanted) return "JSON and UI task numbers disagree";
            }
        }
        task_json_space(&c);
        if (c.p == c.end) return "Truncated task JSON";
        if (*c.p == '}') { c.p++; break; }
        if (*c.p++ != ',') return "Invalid task JSON separator";
    }
    task_json_space(&c);
    if (c.p != c.end || seen != (1U << (sizeof(keys) / sizeof(*keys))) - 1) return "Incomplete authoritative task JSON";
    return NULL;
}
#endif
