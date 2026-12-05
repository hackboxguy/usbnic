/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/json.c: JSON writer. */
#include "usbnic/json.h"
#include "utest.h"

int main(void) {
    char b[256];
    json_t j;

    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    json_str(&j, "s", "a\"b\\c\nd\te\x01" "f\x7f\xc3\xa4");
    json_u32(&j, "u", 4294967295u);
    json_i32(&j, "i", -2147483647 - 1);
    json_bool(&j, "t", true);
    json_bool(&j, "f", false);
    json_str(&j, "n", NULL);
    json_arr(&j, "a");
    json_u32(&j, NULL, 1);
    json_obj(&j, NULL);
    json_obj_end(&j);
    json_arr(&j, NULL);
    json_arr_end(&j);
    json_str(&j, NULL, "");
    json_arr_end(&j);
    json_obj(&j, "o");
    json_obj_end(&j);
    json_obj_end(&j);
    CHECK(json_ok(&j));
    CHECK_EQ_STR(b, "{\"s\":\"a\\\"b\\\\c\\nd\\te\\u0001f\\u007f??\",\"u\":4294967295,\"i\":-2147483648,"
                    "\"t\":true,\"f\":false,\"n\":null,\"a\":[1,{},[],\"\"],\"o\":{}}");
    CHECK_EQ_INT((int)j.len, (int)strlen(b));

    /* key escaping */
    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    json_u32(&j, "k\"", 1);
    json_obj_end(&j);
    CHECK(json_ok(&j));
    CHECK_EQ_STR(b, "{\"k\\\"\":1}");

    /* overflow at every size: never writes past max, always NUL-terminated */
    for (size_t m = 0; m < 40; m++) {
        char small[48];
        memset(small, 'X', sizeof small);
        json_init(&j, small, m);
        json_obj(&j, NULL);
        json_str(&j, "name", "value\"quoted\"");
        json_u32(&j, "n", 123456);
        json_obj_end(&j);
        for (size_t i = m; i < sizeof small; i++) CHECK(small[i] == 'X');
        if (m) CHECK(memchr(small, 0, m) != NULL);
        CHECK(json_ok(&j) == (m > strlen("{\"name\":\"value\\\"quoted\\\"\",\"n\":123456}")));
    }

    /* nesting errors */
    json_init(&j, b, sizeof b);
    json_obj(&j, NULL);
    CHECK(!json_ok(&j));                    /* unclosed */
    json_obj_end(&j);
    json_obj_end(&j);                       /* one too many */
    CHECK(!json_ok(&j));
    json_init(&j, b, sizeof b);
    for (int i = 0; i < 9; i++) json_arr(&j, NULL);
    for (int i = 0; i < 9; i++) json_arr_end(&j);
    CHECK(!json_ok(&j));                    /* deeper than JSON_MAX_DEPTH */
    UTEST_MAIN_END();
}
