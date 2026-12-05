/* SPDX-License-Identifier: Apache-2.0 */
/* DNS query parsing and reply building for the own-name DNS server.
 * Pure logic (no lwIP): shared by the firmware and the unit tests. */
#ifndef DNS_PARSE_H
#define DNS_PARSE_H

#include <stdbool.h>
#include <stdint.h>

#define DNS_MAX_MSG   512
#define DNS_T_A       1
#define DNS_T_AAAA    28
#define DNS_C_IN      1
#define DNS_RCODE_OK       0
#define DNS_RCODE_FORMERR  1
#define DNS_RCODE_REFUSED  5

typedef struct {
    char     name[128];     /* dotted, lower case */
    uint16_t qdcount;
    uint16_t qtype, qclass;
    int      qend;          /* offset after the question, -1 if malformed */
} dns_query_t;

/* Decode the QNAME at msg[off] as dotted lower case; bytes outside
 * [a-z0-9_-] within a label become '?'. Returns the offset after the name,
 * or -1 (truncated, too long for out, or a compression pointer). */
int dns_read_qname(const uint8_t *msg, int len, int off, char *out, int outmax);

/* Parse a query. Returns false if msg is not a query to answer at all
 * (shorter than a header, or a response). Otherwise true; q->qend < 0
 * means "answer FORMERR". Only standard queries with one question parse. */
bool dns_parse_query(const uint8_t *msg, int len, dns_query_t *q);

/* name == "<hostname>.usb", "<hostname>.local" or alias */
bool dns_is_own_name(const char *name, const char *hostname, const char *alias);

/* Turn msg (the query, at least DNS_MAX_MSG + 16 bytes) into the reply in
 * place: header + echoed question, plus one A record (TTL 60) if ancount.
 * Returns the reply length. */
int dns_build_reply(uint8_t *msg, const dns_query_t *q, uint8_t rcode, int ancount,
                    const uint8_t ip[4]);

#endif
