/* SPDX-License-Identifier: Apache-2.0 */
#include "usbnic/json.h"

#include <string.h>

/* Cheap on purpose: /api/info is ~140 fields built in one main-loop pass,
 * and a USB event raised meanwhile waits for it. No printf; plain runs of a
 * string go out with one copy; the NUL is written once per call. */

void json_init(json_t *j, char *buf, size_t max) {
    memset(j, 0, sizeof *j);
    j->buf = buf;
    j->max = max;
    if (max) buf[0] = 0;
    else j->overflow = true;
}

/* all or nothing; room for the NUL is kept but it is not written here */
static void put(json_t *j, const char *s, size_t n) {
    if (j->overflow) return;
    if (j->len + n + 1 > j->max) {
        j->overflow = true;
        return;
    }
    memcpy(j->buf + j->len, s, n);
    j->len += n;
}

static void putc_(json_t *j, char c) { put(j, &c, 1); }

/* every public call ends here: the buffer is NUL-terminated after any call,
 * on overflow too (len never passes max - 1) */
static void term(json_t *j) {
    if (j->max) j->buf[j->len] = 0;
}

static bool plain(unsigned char c) { return c >= 0x20 && c < 0x7F && c != '"' && c != '\\'; }

static void put_escaped(json_t *j, const char *s) {
    static const char hex[] = "0123456789abcdef";
    putc_(j, '"');
    while (*s) {
        size_t n = 0;
        while (plain((unsigned char)s[n])) n++;
        if (n) { put(j, s, n); s += n; continue; }
        unsigned char c = (unsigned char)*s++;
        char e[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
        if (c == '"' || c == '\\') { e[1] = (char)c; put(j, e, 2); }
        else if (c == '\n') put(j, "\\n", 2);
        else if (c == '\t') put(j, "\\t", 2);
        else if (c < 0x20 || c == 0x7F) put(j, e, 6);
        else putc_(j, '?');                           /* >= 0x80 */
    }
    putc_(j, '"');
}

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
    term(j);
    if (j->depth >= JSON_MAX_DEPTH) { j->bad_nesting = true; return; }
    j->depth++;
    j->need_comma &= (uint8_t)~(1u << (j->depth - 1));
}

static void close_(json_t *j, char c) {
    if (!j->depth) { j->bad_nesting = true; return; }
    j->depth--;
    putc_(j, c);
    term(j);
}

void json_obj(json_t *j, const char *key) { open_(j, key, '{'); }
void json_obj_end(json_t *j) { close_(j, '}'); }
void json_arr(json_t *j, const char *key) { open_(j, key, '['); }
void json_arr_end(json_t *j) { close_(j, ']'); }

void json_str(json_t *j, const char *key, const char *v) {
    prefix(j, key);
    if (v) put_escaped(j, v); else put(j, "null", 4);
    term(j);
}

/* decimal, no printf: digits from the end of b */
static void put_dec(json_t *j, uint32_t v, bool neg) {
    char b[11];
    size_t i = sizeof b;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    if (neg) b[--i] = '-';
    put(j, b + i, sizeof b - i);
    term(j);
}

void json_u32(json_t *j, const char *key, uint32_t v) {
    prefix(j, key);
    put_dec(j, v, false);
}

void json_i32(json_t *j, const char *key, int32_t v) {
    prefix(j, key);
    put_dec(j, v < 0 ? 0u - (uint32_t)v : (uint32_t)v, v < 0);   /* INT32_MIN too */
}

void json_bool(json_t *j, const char *key, bool v) {
    prefix(j, key);
    if (v) put(j, "true", 4); else put(j, "false", 5);
    term(j);
}

bool json_ok(const json_t *j) { return !j->overflow && !j->bad_nesting && j->depth == 0 && j->len; }
