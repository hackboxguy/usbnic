/* SPDX-License-Identifier: Apache-2.0 */
/* core/app/sha256.c and fw_header.c: SHA-256 test vectors, and the .fw
 * header from tools/fwtool.py (argv[1], written by "fwtool.py testfw"). */
#include <stdlib.h>

#include "fw_header.h"
#include "sha256.h"
#include "utest.h"

static void hex(const uint8_t *d, char *out) {
    for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", d[i]);
}

static void sha_check(const char *msg, size_t len, size_t chunk, const char *want) {
    sha256_t s;
    uint8_t d[32];
    char h[65];
    sha256_init(&s);
    for (size_t i = 0; i < len; i += chunk) sha256_update(&s, msg + i, len - i < chunk ? len - i : chunk);
    sha256_final(&s, d);
    hex(d, h);
    CHECK_EQ_STR(h, want);
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void rehash(uint8_t *h) { sha256(h, 480, h + 480); }

static int parses(const uint8_t *h) {
    fwh_t f;
    char why[96];
    return fwh_parse(h, &f, why, sizeof why);
}

int main(int argc, char **argv) {
    /* FIPS 180-4 examples, fed in different chunk sizes */
    const char *abc = "abc", *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha_check("", 0, 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha_check(abc, 3, 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    for (size_t c = 1; c <= 64; c += 7)
        sha_check(two, 56, c, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    char *mil = malloc(1000000);
    memset(mil, 'a', 1000000);
    sha_check(mil, 1000000, 4096, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    free(mil);

    if (argc < 2) {
        fprintf(stderr, "usage: test_fw_header FILE.fw (fwtool.py testfw)\n");
        return 1;
    }
    FILE *fp = fopen(argv[1], "rb");
    CHECK(fp != NULL);
    if (!fp) UTEST_MAIN_END();
    static uint8_t file[65536];
    size_t n = fread(file, 1, sizeof file, fp);
    fclose(fp);

    fwh_t f;
    char why[96] = "";
    CHECK(fwh_parse(file, &f, why, sizeof why));
    CHECK_EQ_STR(why, "");
    CHECK_EQ_STR(f.chip, "rp2350");
    CHECK_EQ_STR(f.board, "rp2350-nologo-usb");
    CHECK_EQ_STR(f.app, "probe");
    CHECK_EQ_STR(f.version, "1.2.3");
    CHECK_EQ_INT(f.boot_kb, 8);
    CHECK_EQ_INT(f.slot_kb, 1980);
    CHECK_EQ_INT(f.n_payloads, 1);
    CHECK_EQ_INT(f.payload[0].kind, FWH_KIND_RP2350_IMAGE);
    CHECK_EQ_INT(f.payload[0].offset, 512);
    CHECK_EQ_INT(f.file_size, n);
    CHECK_EQ_INT(f.payload[0].offset + f.payload[0].size, n);
    uint8_t d[32];
    sha256(file + 512, f.payload[0].size, d);
    CHECK(memcmp(d, f.payload[0].sha256, 32) == 0);

    /* selection */
    CHECK_EQ_INT(fwh_select(&f, "rp2350", "rp2350-nologo-usb", 8, 1980, 1, 1980 * 1024, why, sizeof why), 0);
    CHECK_EQ_INT(fwh_select(&f, "rp2040", "rp2350-nologo-usb", 8, 1980, 1, 1980 * 1024, why, sizeof why), -1);
    CHECK_EQ_STR(why, "file is for chip rp2350, this is rp2040");
    CHECK_EQ_INT(fwh_select(&f, "rp2350", "other-board", 8, 1980, 1, 1980 * 1024, why, sizeof why), -1);
    CHECK_EQ_INT(fwh_select(&f, "rp2350", "rp2350-nologo-usb", 8, 1976, 1, 1980 * 1024, why, sizeof why), -1);
    CHECK_EQ_INT(fwh_select(&f, "rp2350", "rp2350-nologo-usb", 8, 1980, 2, 1980 * 1024, why, sizeof why), -1);
    CHECK_EQ_STR(why, "no image for this slot in the file");
    CHECK_EQ_INT(fwh_select(&f, "rp2350", "rp2350-nologo-usb", 8, 1980, 1, 512, why, sizeof why), -1);

    /* every header byte is covered by the hash */
    uint8_t h[512];
    int caught = 0;
    for (int i = 0; i < 512; i++) {
        memcpy(h, file, 512);
        h[i] ^= 0x40;
        caught += !parses(h);
    }
    CHECK_EQ_INT(caught, 512);

    /* rehashed but wrong: the checks behind the hash */
    memcpy(h, file, 512); put32(h + 8, 2); rehash(h); CHECK(!parses(h));            /* format */
    memcpy(h, file, 512); put32(h + 384, 1); rehash(h); CHECK(!parses(h));          /* signed */
    memcpy(h, file, 512); put32(h + 184, 0); rehash(h); CHECK(!parses(h));          /* no payload */
    memcpy(h, file, 512); put32(h + 184, 5); rehash(h); CHECK(!parses(h));          /* too many */
    memcpy(h, file, 512); put32(h + 192 + 4, 100); rehash(h); CHECK(!parses(h));    /* inside header */
    memcpy(h, file, 512); put32(h + 16, (uint32_t)n + 1); rehash(h); CHECK(!parses(h));  /* gap at end */
    memcpy(h, file, 512); put32(h + 192 + 8, 0xFFFFFF00u); rehash(h); CHECK(!parses(h)); /* overflow */
    memcpy(h, file, 512); memset(h + 72, 0, 32); rehash(h); CHECK(!parses(h));      /* empty app */
    memcpy(h, file, 512); h[104] = '"'; rehash(h); CHECK(!parses(h));               /* quote in text */
    memcpy(h, file, 512); memset(h + 40, 'x', 32); rehash(h); CHECK(!parses(h));    /* unterminated */
    memcpy(h, file, 512); h[24 + 7] = 'z'; rehash(h); CHECK(!parses(h));            /* junk after NUL */
    UTEST_MAIN_END();
}
