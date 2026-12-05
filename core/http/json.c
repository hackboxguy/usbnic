/* SPDX-License-Identifier: Apache-2.0 */
#include "usbnic/json.h"

#include <stdio.h>
#include <string.h>

void json_init(json_t *j, char *buf, size_t max) {
    memset(j, 0, sizeof *j);
    j->buf = buf;
    j->max = max;
    if (max) buf[0] = 0;
    else j->overflow = true;
}

static void put(json_t *j, const char *s, size_t n) {
    if (j->overflow) return;
    if (j->len + n + 1 > j->max) {          /* keep room for the NUL */
        j->overflow = true;
        return;
    }
    memcpy(j->buf + j->len, s, n);
    j->len += n;
    j->buf[j->len] = 0;
}

static void putc_(json_t *j, char c) { put(j, &c, 1); }

static void put_escaped(json_t *j, const char *s) {
    putc_(j, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char e[8];
        if (c == '"' || c == '\\') { e[0] = '\\'; e[1] = (char)c; put(j, e, 2); }
        else if (c == '\n') put(j, "\\n", 2);
        else if (c == '\t') put(j, "\\t", 2);
        else if (c < 0x20 || c == 0x7F) { snprintf(e, sizeof e, "\\u%04x", c); put(j, e, 6); }
        else if (c >= 0x80) putc_(j, '?');
        else putc_(j, (char)c);
    }
    putc_(j, '"');
}

/* comma + key, before every value */
static void prefix(json_t *j, const char *key) {
    if (j->depth && (j->need_comma & (1u << (j->depth - 1)))) putc_(j, ',');
    if (j->depth) j->need_comma |= (uint8_t)(1u << (j->depth - 1));
    if (key) {
        put_escaped(j, key);
        putc_(j, ':');
    }
}

static void open_(json_t *j, const char *key, char c) {
    prefix(j, key);
    putc_(j, c);
    if (j->depth >= JSON_MAX_DEPTH) { j->bad_nesting = true; return; }
    j->depth++;
    j->need_comma &= (uint8_t)~(1u << (j->depth - 1));
}

static void close_(json_t *j, char c) {
    if (!j->depth) { j->bad_nesting = true; return; }
    j->depth--;
    putc_(j, c);
}

void json_obj(json_t *j, const char *key) { open_(j, key, '{'); }
void json_obj_end(json_t *j) { close_(j, '}'); }
void json_arr(json_t *j, const char *key) { open_(j, key, '['); }
void json_arr_end(json_t *j) { close_(j, ']'); }

void json_str(json_t *j, const char *key, const char *v) {
    prefix(j, key);
    if (v) put_escaped(j, v); else put(j, "null", 4);
}

void json_u32(json_t *j, const char *key, uint32_t v) {
    char b[12];
    prefix(j, key);
    put(j, b, (size_t)snprintf(b, sizeof b, "%lu", (unsigned long)v));
}

void json_i32(json_t *j, const char *key, int32_t v) {
    char b[12];
    prefix(j, key);
    put(j, b, (size_t)snprintf(b, sizeof b, "%ld", (long)v));
}

void json_bool(json_t *j, const char *key, bool v) {
    prefix(j, key);
    if (v) put(j, "true", 4); else put(j, "false", 5);
}

bool json_ok(const json_t *j) { return !j->overflow && !j->bad_nesting && j->depth == 0 && j->len; }
