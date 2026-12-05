/* SPDX-License-Identifier: Apache-2.0 */
/* Small JSON writer into a caller-owned buffer. Pure logic, unit-tested.
 *
 * Keys are NULL inside arrays and for the top-level value. Strings are
 * escaped: '"', '\\' and control bytes; bytes >= 0x80 become '?', so the
 * output is always valid ASCII JSON whatever a name or message contains.
 * On overflow nothing more is written and json_ok() returns false; the
 * buffer then still holds a NUL-terminated prefix (not valid JSON). */
#ifndef USBNIC_JSON_H
#define USBNIC_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JSON_MAX_DEPTH 8

typedef struct {
    char    *buf;
    size_t   max, len;
    uint8_t  depth;
    uint8_t  need_comma;       /* bit per depth level */
    bool     overflow, bad_nesting;
} json_t;

void json_init(json_t *j, char *buf, size_t max);
void json_obj(json_t *j, const char *key);         /* { */
void json_obj_end(json_t *j);                      /* } */
void json_arr(json_t *j, const char *key);         /* [ */
void json_arr_end(json_t *j);                      /* ] */
void json_str(json_t *j, const char *key, const char *v);   /* NULL -> null */
void json_u32(json_t *j, const char *key, uint32_t v);
void json_i32(json_t *j, const char *key, int32_t v);
void json_bool(json_t *j, const char *key, bool v);
/* complete and within the buffer */
bool json_ok(const json_t *j);

#endif
