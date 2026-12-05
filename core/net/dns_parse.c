/* SPDX-License-Identifier: Apache-2.0 */
#include "dns_parse.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Compression pointers are not valid in a question. */
int dns_read_qname(const uint8_t *msg, int len, int off, char *out, int outmax) {
    int o = 0;
    for (;;) {
        if (off >= len) return -1;
        uint8_t l = msg[off++];
        if (l == 0) break;
        if (l & 0xC0) return -1;
        if (off + l > len || o + l + 1 >= outmax) return -1;
        if (o) out[o++] = '.';
        /* lower case; any byte outside [a-z0-9_-] (control bytes, quotes,
         * a '.' inside a label, ...) becomes '?': the name goes into the log,
         * the flight recorder and /api/info, and can never match an own name */
        for (int i = 0; i < l; i++) {
            int c = tolower(msg[off + i]);
            out[o++] = ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
                       ? (char)c : '?';
        }
        off += l;
    }
    out[o] = 0;
    return off;
}

bool dns_parse_query(const uint8_t *msg, int len, dns_query_t *q) {
    if (len < 12) return false;
    uint16_t flags = (uint16_t)((msg[2] << 8) | msg[3]);
    if (flags & 0x8000) return false;              /* a response: ignore */

    q->qdcount = (uint16_t)((msg[4] << 8) | msg[5]);
    q->qend = -1;
    q->qtype = q->qclass = 0;
    q->name[0] = 0;
    if (q->qdcount == 1 && ((flags >> 11) & 0xF) == 0) {
        int qend = dns_read_qname(msg, len, 12, q->name, sizeof q->name);
        if (qend > 0 && qend + 4 <= len) {
            q->qtype = (uint16_t)((msg[qend] << 8) | msg[qend + 1]);
            q->qclass = (uint16_t)((msg[qend + 2] << 8) | msg[qend + 3]);
            q->qend = qend + 4;
        }
    }
    return true;
}

bool dns_is_own_name(const char *name, const char *hostname, const char *alias) {
    char full[48];
    snprintf(full, sizeof full, "%s.usb", hostname);
    if (strcmp(name, full) == 0 || strcmp(name, alias) == 0) return true;
    /* Windows also asks unicast DNS for .local names before using mDNS;
     * answering here avoids a multi-second NXDOMAIN-then-mDNS fallback. */
    snprintf(full, sizeof full, "%s.local", hostname);
    return strcmp(name, full) == 0;
}

int dns_build_reply(uint8_t *msg, const dns_query_t *q, uint8_t rcode, int ancount,
                    const uint8_t ip[4]) {
    int n = q->qend < 0 ? 12 : q->qend;
    uint16_t qdcount = q->qend < 0 ? 0 : q->qdcount;
    msg[2] = (uint8_t)(0x84 | (msg[2] & 0x79));   /* QR=1, AA=1, keep opcode+RD */
    msg[3] = rcode;                               /* RA=0 */
    msg[4] = 0; msg[5] = (uint8_t)qdcount;
    msg[6] = 0; msg[7] = (uint8_t)ancount;
    memset(&msg[8], 0, 4);                        /* NS, AR */
    if (ancount) {
        uint8_t ans[16] = {0xC0, 0x0C, 0, DNS_T_A, 0, DNS_C_IN, 0, 0, 0, 60, 0, 4,
                           ip[0], ip[1], ip[2], ip[3]};
        memcpy(&msg[n], ans, sizeof ans);
        n += sizeof ans;
    }
    return n;
}
