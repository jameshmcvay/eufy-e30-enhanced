/* STUN, see stun.h. */
#include "stun.h"
#include <string.h>
#include <mbedtls/md.h>

#define COOKIE 0x2112a442u

static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void w32(uint8_t *p, uint32_t v) { w16(p, v >> 16); w16(p + 2, v); }
static uint32_t r16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t r32(const uint8_t *p) { return r16(p) << 16 | r16(p + 2); }

static uint32_t crc32(const uint8_t *b, size_t n)
{
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= b[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void hmac_sha1(const char *key, size_t kn, const uint8_t *b, size_t n, uint8_t out[20])
{
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), (const uint8_t *)key, kn, b, n, out);
}

void stun_begin(struct stun_msg *m, uint8_t *buf, size_t cap, uint16_t type, const uint8_t tid[12])
{
    m->b = buf; m->cap = cap; m->n = 20; m->err = cap < 20;
    if (m->err) return;
    w16(buf, type); w16(buf + 2, 0); w32(buf + 4, COOKIE); memcpy(buf + 8, tid, 12);
}

void stun_attr(struct stun_msg *m, uint16_t type, const void *v, size_t n, uint8_t pad)
{
    size_t padded = (n + 3) & ~(size_t)3;
    if (m->err || m->n + 4 + padded > m->cap || n > 0xffff) { m->err = 1; return; }
    w16(m->b + m->n, type); w16(m->b + m->n + 2, (uint32_t)n);
    if (n) memcpy(m->b + m->n + 4, v, n);
    memset(m->b + m->n + 4 + n, pad, padded - n);
    m->n += 4 + padded;
    w16(m->b + 2, (uint32_t)(m->n - 20));
}

void stun_attr32(struct stun_msg *m, uint16_t type, uint32_t v) { uint8_t b[4]; w32(b, v); stun_attr(m, type, b, 4, 0); }
void stun_attr64(struct stun_msg *m, uint16_t type, uint64_t v) { uint8_t b[8]; w32(b, (uint32_t)(v >> 32)); w32(b + 4, (uint32_t)v); stun_attr(m, type, b, 8, 0); }

void stun_xor_address(struct stun_msg *m, uint32_t ip, uint16_t port)
{
    uint8_t b[8] = { 0, 1 };
    w16(b + 2, port ^ (COOKIE >> 16)); w32(b + 4, ip ^ COOKIE);
    stun_attr(m, STUN_XOR_MAPPED_ADDRESS, b, 8, 0);
}

/* RFC 5389 15.4: HMAC-SHA1 over the message so far, its length counting the attribute being added */
void stun_integrity(struct stun_msg *m, const char *pwd, size_t n)
{
    uint8_t mac[20];
    if (m->err || m->n + 24 > m->cap) { m->err = 1; return; }
    w16(m->b + 2, (uint32_t)(m->n + 24 - 20));
    hmac_sha1(pwd, n, m->b, m->n, mac);
    stun_attr(m, STUN_MESSAGE_INTEGRITY, mac, 20, 0);
}

/* RFC 5389 15.5: CRC-32 of the message so far, length counting it, XOR 0x5354554e */
void stun_fingerprint(struct stun_msg *m)
{
    if (m->err || m->n + 8 > m->cap) { m->err = 1; return; }
    w16(m->b + 2, (uint32_t)(m->n + 8 - 20));
    stun_attr32(m, STUN_FINGERPRINT, crc32(m->b, m->n) ^ 0x5354554eu);
}

size_t stun_end(struct stun_msg *m) { return m->err ? 0 : m->n; }

int stun_is(const uint8_t *b, size_t n)
{
    return n >= 20 && (b[0] & 0xc0) == 0 && r32(b + 4) == COOKIE && 20 + r16(b + 2) <= n && (r16(b + 2) & 3) == 0;
}

uint16_t stun_type(const uint8_t *b) { return (uint16_t)r16(b); }

/* offset of the first attribute of this type, or 0. After MESSAGE-INTEGRITY only FINGERPRINT
 * counts (RFC 5389 15.4): anything else there is not covered by the password. */
static size_t attr_at(const uint8_t *b, size_t n, uint16_t type)
{
    size_t end = 20 + r16(b + 2);
    int after_mi = 0;
    if (end > n) return 0;
    for (size_t at = 20; at + 4 <= end; ) {
        size_t len = r16(b + at + 2);
        uint16_t t = (uint16_t)r16(b + at);
        if (at + 4 + len > end) return 0;
        if (t == type && (!after_mi || t == STUN_FINGERPRINT)) return at;
        if (t == STUN_MESSAGE_INTEGRITY) after_mi = 1;
        at += 4 + ((len + 3) & ~(size_t)3);
    }
    return 0;
}

const uint8_t *stun_find(const uint8_t *b, size_t n, uint16_t type, uint16_t *len)
{
    size_t at = stun_is(b, n) ? attr_at(b, n, type) : 0;
    if (!at) return 0;
    *len = (uint16_t)r16(b + at + 2);
    return b + at + 4;
}

int stun_verify(const uint8_t *b, size_t n, const char *pwd, size_t pn)
{
    if (!stun_is(b, n)) return 0;
    static uint8_t copy[1500];
    size_t end = 20 + r16(b + 2), mi = attr_at(b, n, STUN_MESSAGE_INTEGRITY), fp = attr_at(b, n, STUN_FINGERPRINT);
    if (end > sizeof copy || !mi || r16(b + mi + 2) != 20) return 0;
    if (fp && (r16(b + fp + 2) != 4 || fp + 8 != end || fp < mi)) return 0;   /* FINGERPRINT: four bytes, last */
    memcpy(copy, b, end);
    if (fp) {
        w16(copy + 2, (uint32_t)(fp + 8 - 20));
        if ((crc32(copy, fp) ^ 0x5354554eu) != r32(b + fp + 4)) return 0;
    }
    uint8_t mac[20];
    w16(copy + 2, (uint32_t)(mi + 24 - 20));
    hmac_sha1(pwd, pn, copy, mi, mac);
    return !memcmp(mac, b + mi + 4, 20);
}

int stun_mapped(const uint8_t *b, size_t n, uint32_t *ip, uint16_t *port)
{
    uint16_t len; const uint8_t *v = stun_find(b, n, STUN_XOR_MAPPED_ADDRESS, &len);
    if (!v || len < 8 || v[1] != 1) return -1;
    *port = (uint16_t)(r16(v + 2) ^ (COOKIE >> 16)); *ip = r32(v + 4) ^ COOKIE;
    return 0;
}
