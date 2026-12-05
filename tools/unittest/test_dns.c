/* SPDX-License-Identifier: Apache-2.0 */
/* core/net/dns_parse.c: DNS query parser and reply builder. */
#include <stdlib.h>
#include <stdint.h>

#include "dns_parse.h"
#include "utest.h"

static int mkquery(uint8_t *m, const char *name, uint16_t qtype, uint16_t flags, uint16_t qd) {
    uint8_t h[12] = {0x12, 0x34, (uint8_t)(flags >> 8), (uint8_t)flags, (uint8_t)(qd >> 8), (uint8_t)qd};
    memcpy(m, h, 12);
    int o = 12;
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        int l = dot ? (int)(dot - p) : (int)strlen(p);
        m[o++] = (uint8_t)l;
        memcpy(m + o, p, (size_t)l);
        o += l;
        p += l + (dot ? 1 : 0);
    }
    m[o++] = 0;
    m[o++] = (uint8_t)(qtype >> 8); m[o++] = (uint8_t)qtype;
    m[o++] = 0; m[o++] = 1;
    return o;
}

static int parse_exact(const uint8_t *m, int len, dns_query_t *q) {
    uint8_t *h = malloc(len ? (size_t)len : 1);
    memcpy(h, m, (size_t)len);
    int r = dns_parse_query(h, len, q);
    free(h);
    return r;
}

int main(void) {
    uint8_t m[DNS_MAX_MSG + 16];
    dns_query_t q;
    int len;
    const uint8_t ip[4] = {192, 168, 7, 1};

    /* well-formed A query, upper case folded */
    len = mkquery(m, "FPGA-Probe-44ea.USB", DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len, &q));
    CHECK_EQ_INT(q.qend, len);
    CHECK_EQ_STR(q.name, "fpga-probe-44ea.usb");
    CHECK_EQ_INT(q.qtype, DNS_T_A);
    CHECK_EQ_INT(q.qclass, DNS_C_IN);

    /* reply: header flags, echoed question, one A record */
    int n = dns_build_reply(m, &q, DNS_RCODE_OK, 1, ip);
    CHECK_EQ_INT(n, len + 16);
    CHECK_EQ_INT(m[0], 0x12); CHECK_EQ_INT(m[1], 0x34);
    CHECK_EQ_INT(m[2], 0x85);            /* QR, AA, RD kept */
    CHECK_EQ_INT(m[3], 0);               /* RA=0, rcode 0 */
    CHECK_EQ_INT(m[5], 1); CHECK_EQ_INT(m[7], 1);
    CHECK_EQ_INT(m[9], 0); CHECK_EQ_INT(m[11], 0);
    static const uint8_t ans[16] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 7, 1};
    CHECK(memcmp(m + len, ans, 16) == 0);

    /* REFUSED: question echoed, no answer */
    len = mkquery(m, "example.com", DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len, &q));
    n = dns_build_reply(m, &q, DNS_RCODE_REFUSED, 0, ip);
    CHECK_EQ_INT(n, len);
    CHECK_EQ_INT(m[3], 5);
    CHECK_EQ_INT(m[7], 0);

    /* not to be answered at all: short, or a response */
    CHECK(!parse_exact(m, 11, &q));
    len = mkquery(m, "a.usb", DNS_T_A, 0x8100, 1);
    CHECK(!parse_exact(m, len, &q));

    /* FORMERR cases: qend < 0, reply is the bare header */
    len = mkquery(m, "a.usb", DNS_T_A, 0x0100, 2);            /* two questions */
    CHECK(parse_exact(m, len, &q)); CHECK(q.qend < 0);
    len = mkquery(m, "a.usb", DNS_T_A, 0x2900, 1);            /* opcode 5 (UPDATE) */
    CHECK(parse_exact(m, len, &q)); CHECK(q.qend < 0);
    len = mkquery(m, "a.usb", DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len - 1, &q)); CHECK(q.qend < 0);    /* class truncated */
    CHECK(parse_exact(m, 14, &q)); CHECK(q.qend < 0);         /* name truncated */
    m[12] = 0xC0; m[13] = 0x0C;                               /* compression pointer */
    CHECK(parse_exact(m, len, &q)); CHECK(q.qend < 0);
    n = dns_build_reply(m, &q, DNS_RCODE_FORMERR, 0, ip);
    CHECK_EQ_INT(n, 12);
    CHECK_EQ_INT(m[3], 1); CHECK_EQ_INT(m[5], 0);

    /* names longer than the 128-byte buffer are rejected, not truncated */
    char longname[200];
    for (int i = 0; i < 3; i++) memset(longname + i * 51, 'a', 50), longname[i * 51 + 50] = '.';
    strcpy(longname + 153, "usb");
    len = mkquery(m, longname, DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len, &q)); CHECK(q.qend < 0);
    /* 127 characters still fit (labels of 60 + 62 + 3) */
    memset(longname, 'b', 60); longname[60] = '.';
    memset(longname + 61, 'c', 62); strcpy(longname + 123, ".usb");
    len = mkquery(m, longname, DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len, &q)); CHECK_EQ_INT((int)strlen(q.name), 127);
    /* label length bytes >= 64 have the 0x40/0x80 bits set: rejected */
    memset(longname, 'd', 64); strcpy(longname + 64, ".usb");
    len = mkquery(m, longname, DNS_T_A, 0x0100, 1);
    CHECK(parse_exact(m, len, &q)); CHECK(q.qend < 0);

    /* unsafe bytes inside labels become '?' (log, recorder, /api/info) */
    {
        /* labels: [a"b\\c] [x\ny] [probe.usb]  (raw, length-prefixed) */
        static const uint8_t raw[] = {5, 'a', '"', 'b', '\\', 'C', 3, 'x', '\n', 'y',
                                      9, 'p', 'r', 'o', 'b', 'e', '.', 'u', 's', 'b', 0};
        char nm[128];
        CHECK_EQ_INT(dns_read_qname(raw, sizeof raw, 0, nm, sizeof nm), (int)sizeof raw);
        CHECK_EQ_STR(nm, "a?b?c.x?y.probe?usb");
        static const uint8_t dot[] = {9, 'p', 'r', 'o', 'b', 'e', '.', 'u', 's', 'b', 0};
        CHECK(dns_read_qname(dot, sizeof dot, 0, nm, sizeof nm) > 0);
        CHECK(!dns_is_own_name(nm, "fpga-probe-44ea", "probe.usb"));   /* one label, not ours */
        static const uint8_t hi[] = {3, 0xC3, 0xA4, 0x7F, 1, 0x00, 0};
        CHECK(dns_read_qname(hi, sizeof hi, 0, nm, sizeof nm) > 0);
        CHECK_EQ_STR(nm, "???.?");
        static const uint8_t ok[] = {4, 'a', '_', 'B', '-', 2, '0', '9', 0};
        CHECK(dns_read_qname(ok, sizeof ok, 0, nm, sizeof nm) > 0);
        CHECK_EQ_STR(nm, "a_b-.09");
    }

    /* own names */
    CHECK(dns_is_own_name("fpga-probe-44ea.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(dns_is_own_name("fpga-probe-44ea.local", "fpga-probe-44ea", "probe.usb"));
    CHECK(dns_is_own_name("probe.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("fpga-probe-44eb.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("fpga-probe-44ea.usb.evil", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("", "fpga-probe-44ea", "probe.usb"));
    /* foreign names with the DHCP search domain "usb" appended (Android) */
    CHECK(!dns_is_own_name("connectivitycheck.gstatic.com.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("www.google.com.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("probe.usb.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("fpga-probe-44ea.usb.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("xfpga-probe-44ea.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("a.fpga-probe-44ea.usb", "fpga-probe-44ea", "probe.usb"));
    CHECK(!dns_is_own_name("probe.local", "fpga-probe-44ea", "probe.usb"));

    /* random packets: parse and reply in place must stay in bounds (ASan) */
    srand(2);
    for (int it = 0; it < 200000; it++) {
        int l = rand() % 2 ? mkquery(m, "x.fpga-probe-44ea.usb", DNS_T_A, 0x0100, 1) : 12 + rand() % 60;
        if (l == 12 + 0) l = 12;
        for (int k = rand() % 4; k >= 0; k--) m[rand() % l] = (uint8_t)rand();
        if (rand() % 4 == 0) l = rand() % (l + 1);
        uint8_t *h = malloc(DNS_MAX_MSG + 16);
        memcpy(h, m, (size_t)l);
        if (dns_parse_query(h, l, &q)) {
            CHECK(q.qend <= l);
            int r = dns_build_reply(h, &q, DNS_RCODE_REFUSED, q.qend > 0, ip);
            CHECK(r <= DNS_MAX_MSG + 16);
        }
        free(h);
    }
    UTEST_MAIN_END();
}
