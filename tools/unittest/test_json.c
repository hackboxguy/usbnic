/* SPDX-License-Identifier: Apache-2.0 */
/* core/http/json.c: JSON writer. */
#include <stdio.h>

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

    /* numbers: the same text as printf, over the edges */
    {
        static const uint32_t u[] = {0, 1, 9, 10, 11, 99, 100, 101, 999999999u, 1000000000u,
                                     2147483647u, 2147483648u, 4294967294u, 4294967295u};
        static const int32_t s[] = {0, 1, -1, 9, -9, 10, -10, 2147483647, -2147483647, -2147483647 - 1};
        char want[16];
        for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) {
            json_init(&j, b, sizeof b);
            json_u32(&j, NULL, u[i]);
            snprintf(want, sizeof want, "%lu", (unsigned long)u[i]);
            CHECK_EQ_STR(b, want);
            CHECK_EQ_INT((int)j.len, (int)strlen(want));
        }
        for (size_t i = 0; i < sizeof s / sizeof s[0]; i++) {
            json_init(&j, b, sizeof b);
            json_i32(&j, NULL, s[i]);
            snprintf(want, sizeof want, "%ld", (long)s[i]);
            CHECK_EQ_STR(b, want);
        }
        for (uint32_t v = 0; v < 100000; v += 7) {      /* and a dense range */
            json_init(&j, b, sizeof b);
            json_u32(&j, NULL, v);
            snprintf(want, sizeof want, "%lu", (unsigned long)v);
            if (strcmp(b, want)) { CHECK_EQ_STR(b, want); break; }
        }
    }

    /* keys and strings: plain runs are copied whole, everything else escaped,
     * at the start, in the middle and at the end of a run */
    {
        static const struct { const char *in, *out; } k[] = {
            {"plain_key", "\"plain_key\""},
            {"", "\"\""},
            {"\"", "\"\\\"\""},
            {"a\"", "\"a\\\"\""},
            {"\\b", "\"\\\\b\""},
            {"a\\b", "\"a\\\\b\""},
            {"x\x01y", "\"x\\u0001y\""},
            {"\x1f", "\"\\u001f\""},
            {"tab\tnl\n", "\"tab\\tnl\\n\""},
            {"del\x7f", "\"del\\u007f\""},
            {"\xff\x80z", "\"??z\""},
            {" ~", "\" ~\""},
        };
        for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
            char want[64];
            json_init(&j, b, sizeof b);
            json_obj(&j, NULL);
            json_u32(&j, k[i].in, 1);
            json_obj_end(&j);
            CHECK(json_ok(&j));
            snprintf(want, sizeof want, "{%s:1}", k[i].out);
            CHECK_EQ_STR(b, want);
            json_init(&j, b, sizeof b);
            json_str(&j, NULL, k[i].in);
            CHECK_EQ_STR(b, k[i].out);
        }
    }

    /* a golden in the shape of /api/info: nested objects, arrays of numbers
     * and strings, null, booleans; the text the snprintf writer produced */
    {
        static char big[1024];
        json_init(&j, big, sizeof big);
        json_obj(&j, NULL);
        json_u32(&j, "api", 1);
        json_str(&j, "fw_build", "0.0.0-g84657bb");
        json_i32(&j, "temp_c", -12);
        json_arr(&j, "usb_evt_lat_hist");
        for (uint32_t i = 0; i < 4; i++) json_u32(&j, NULL, i * 1000003u);
        json_arr_end(&j);
        json_obj(&j, "rec_quiet");
        json_bool(&j, "wanted", false);
        json_bool(&j, "held", true);
        json_u32(&j, "deferred", 4294967295u);
        json_obj_end(&j);
        json_arr(&j, "tcp");
        json_obj(&j, NULL);
        json_str(&j, "name", "slcan");
        json_str(&j, "peer", NULL);
        json_obj_end(&j);
        json_arr_end(&j);
        json_arr(&j, "dns_other_last");
        json_str(&j, NULL, "wpad.\"lan\"");
        json_arr_end(&j);
        json_obj(&j, "app");
        json_str(&j, "name", "tapster");
        json_obj(&j, "pins");
        json_obj(&j, "pulse");
        json_bool(&j, "driven", true);
        json_u32(&j, "out", 0);
        json_obj_end(&j);
        json_str(&j, "on", "released");
        json_obj_end(&j);
        json_obj_end(&j);
        json_obj_end(&j);
        CHECK(json_ok(&j));
        CHECK_EQ_STR(big, "{\"api\":1,\"fw_build\":\"0.0.0-g84657bb\",\"temp_c\":-12,"
                          "\"usb_evt_lat_hist\":[0,1000003,2000006,3000009],"
                          "\"rec_quiet\":{\"wanted\":false,\"held\":true,\"deferred\":4294967295},"
                          "\"tcp\":[{\"name\":\"slcan\",\"peer\":null}],"
                          "\"dns_other_last\":[\"wpad.\\\"lan\\\"\"],"
                          "\"app\":{\"name\":\"tapster\",\"pins\":{\"pulse\":{\"driven\":true,\"out\":0},"
                          "\"on\":\"released\"}}}");
        CHECK_EQ_INT((int)j.len, (int)strlen(big));
    }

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
