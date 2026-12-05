/* SPDX-License-Identifier: Apache-2.0 */
/* Minimal unit-test helpers: no external framework, plain C11. */
#ifndef USBNIC_UTEST_H
#define USBNIC_UTEST_H
#include <stdio.h>
#include <string.h>

static int utest_failures, utest_checks;

#define CHECK(cond) do { utest_checks++; if (!(cond)) { utest_failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_EQ_INT(a, b) do { long _a = (long)(a), _b = (long)(b); utest_checks++; \
    if (_a != _b) { utest_failures++; \
    fprintf(stderr, "%s:%d: %s == %ld, expected %ld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
#define CHECK_EQ_STR(a, b) do { const char *_a = (a), *_b = (b); utest_checks++; \
    if (strcmp(_a, _b) != 0) { utest_failures++; \
    fprintf(stderr, "%s:%d: %s == \"%s\", expected \"%s\"\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#define UTEST_MAIN_END() do { \
    printf("%d checks, %d failures\n", utest_checks, utest_failures); \
    return utest_failures ? 1 : 0; } while (0)
#endif
