/* DTLS-SRTP, see dtls.h. */
#include "dtls.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include "media_clock.h"
#include <mbedtls/x509_crt.h>

#if defined(MBEDTLS_ENTROPY_HARDWARE_ALT)
/* the camera's build has no platform entropy source of its own */
int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen)
{
    (void)data;
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, out, len) : -1;
    if (fd >= 0) close(fd);
    *olen = n > 0 ? (size_t)n : 0;
    return n > 0 ? 0 : -1;
}
#endif

static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_pk_context key;
static mbedtls_x509_crt cert;
static mbedtls_ssl_config conf;
static char fingerprint[16 + 3 * 32];
static int ready;

static void sha256(const uint8_t *b, size_t n, uint8_t out[32]) { mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), b, n, out); }

int dtls_global_init(void)
{
    if (ready) return 0;
    static uint8_t der[1024];
    mbedtls_entropy_init(&entropy); mbedtls_ctr_drbg_init(&drbg); mbedtls_pk_init(&key); mbedtls_x509_crt_init(&cert);
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const uint8_t *)"hk3 dtls", 8)) return -1;
    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) ||
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), mbedtls_ctr_drbg_random, &drbg)) return -1;
    mbedtls_x509write_cert w; mbedtls_x509write_crt_init(&w);
    uint8_t serial[8]; mbedtls_ctr_drbg_random(&drbg, serial, sizeof serial); serial[0] &= 0x7f;
    mbedtls_x509write_crt_set_subject_key(&w, &key); mbedtls_x509write_crt_set_issuer_key(&w, &key);
    int r = mbedtls_x509write_crt_set_subject_name(&w, "CN=hk3") || mbedtls_x509write_crt_set_issuer_name(&w, "CN=hk3") ||
            mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof serial) ||
            mbedtls_x509write_crt_set_validity(&w, "20250101000000", "20450101000000");
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    int n = r ? -1 : mbedtls_x509write_crt_der(&w, der, sizeof der, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_crt_free(&w);
    if (n <= 0 || mbedtls_x509_crt_parse_der(&cert, der + sizeof der - n, (size_t)n)) return -1;
    uint8_t h[32]; sha256(cert.raw.p, cert.raw.len, h);
    int k = snprintf(fingerprint, sizeof fingerprint, "sha-256 ");
    for (int i = 0; i < 32; i++) k += snprintf(fingerprint + k, sizeof fingerprint - (size_t)k, i ? ":%02X" : "%02X", h[i]);

    mbedtls_ssl_config_init(&conf);
    if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT)) return -1;
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    if (mbedtls_ssl_conf_own_cert(&conf, &cert, &key)) return -1;
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);      /* the peer's certificate is checked by its fingerprint */
    mbedtls_ssl_conf_ca_chain(&conf, &cert, 0);                         /* mbedTLS wants some chain; verify() decides */
    static const mbedtls_ssl_srtp_profile profiles[] = { MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET };
    if (mbedtls_ssl_conf_dtls_srtp_protection_profiles(&conf, profiles)) return -1;
    ready = 1;
    return 0;
}

const char *dtls_fingerprint(void) { return ready ? fingerprint : ""; }

struct dtls {
    mbedtls_ssl_context ssl;
    uint64_t timer_us; uint32_t intermediate_ms, final_ms;
    dtls_send_fn send; void *ctx;
    uint8_t in[2048]; size_t in_n; int has_in;
    int done, failed, have_secret;
    uint8_t want[32], master[48], randoms[64];
    mbedtls_tls_prf_types prf;
    char why[120];
};

static int bio_send(void *p, const unsigned char *b, size_t n)
{
    struct dtls *d = p;
    return d->send(d->ctx, b, n) < 0 ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : (int)n;
}

static int bio_recv(void *p, unsigned char *b, size_t n)
{
    struct dtls *d = p;
    if (!d->has_in) return MBEDTLS_ERR_SSL_WANT_READ;
    size_t c = d->in_n < n ? d->in_n : n;
    memcpy(b, d->in, c); d->has_in = 0;
    return (int)c;
}

static void on_keys(void *p, mbedtls_ssl_key_export_type type, const unsigned char *secret, size_t n,
                    const unsigned char client_random[32], const unsigned char server_random[32], mbedtls_tls_prf_types prf)
{
    struct dtls *d = p;
    if (type != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET || n != 48) return;
    memcpy(d->master, secret, 48); memcpy(d->randoms, client_random, 32); memcpy(d->randoms + 32, server_random, 32);
    d->prf = prf; d->have_secret = 1;
}

/* Accepts the peer's certificate if and only if its SHA-256 is the SDP answer's fingerprint */
static int verify(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    struct dtls *d = p;
    uint8_t h[32];
    if (depth) { *flags = 0; return 0; }
    sha256(crt->raw.p, crt->raw.len, h);
    *flags = memcmp(h, d->want, 32) ? MBEDTLS_X509_BADCERT_NOT_TRUSTED : 0;
    if (*flags) snprintf(d->why, sizeof d->why, "the peer's certificate is not the one in the SDP answer");
    return 0;
}

static int parse_fingerprint(const char *s, uint8_t out[32])
{
    if (strncasecmp(s, "sha-256 ", 8)) return -1;
    s += 8;
    for (int i = 0; i < 32; i++) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) return -1;
        out[i] = (uint8_t)v; s += 2;
        if (i < 31) { if (*s != ':') return -1; s++; }
    }
    return 0;
}

static void set_delay(void *ctx, uint32_t intermediate, uint32_t final)
{
    struct dtls *d = ctx;
    d->timer_us = now_us(); d->intermediate_ms = intermediate; d->final_ms = final;
}
static int get_delay(void *ctx)
{
    struct dtls *d = ctx;
    if (!d->final_ms) return -1;
    uint64_t ms = (now_us() - d->timer_us) / 1000;
    return ms >= d->final_ms ? 2 : ms >= d->intermediate_ms ? 1 : 0;
}

struct dtls *dtls_new(const char *fp, dtls_send_fn send, void *ctx)
{
    if (!ready) return 0;
    struct dtls *d = calloc(1, sizeof *d);
    if (!d) return 0;
    d->send = send; d->ctx = ctx;
    if (parse_fingerprint(fp, d->want)) { free(d); return 0; }
    mbedtls_ssl_init(&d->ssl);
    if (mbedtls_ssl_setup(&d->ssl, &conf)) { mbedtls_ssl_free(&d->ssl); free(d); return 0; }
    mbedtls_ssl_set_bio(&d->ssl, d, bio_send, bio_recv, 0);
    mbedtls_ssl_set_timer_cb(&d->ssl, d, set_delay, get_delay);
    mbedtls_ssl_set_export_keys_cb(&d->ssl, on_keys, d);
    mbedtls_ssl_set_verify(&d->ssl, verify, d);
    return d;
}

void dtls_free(struct dtls *d)
{
    if (!d) return;
    mbedtls_ssl_free(&d->ssl);
    memset(d, 0, sizeof *d); free(d);
}

static int fail(struct dtls *d, const char *what, int r)
{
    if (!d->why[0] || !r) snprintf(d->why, sizeof d->why, "%s", what);
    if (r) snprintf(d->why + strlen(d->why), sizeof d->why - strlen(d->why), " (-0x%04x)", (unsigned)-r);
    d->failed = 1;
    return -1;
}

static int step(struct dtls *d)
{
    if (d->failed) return -1;
    if (d->done) {
        uint8_t junk[512];
        int r = mbedtls_ssl_read(&d->ssl, junk, sizeof junk);    /* nothing is sent over DTLS itself; this sees alerts */
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return fail(d, "the peer closed DTLS", 0);
        return 1;
    }
    int r = mbedtls_ssl_handshake(&d->ssl);
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE || r == MBEDTLS_ERR_SSL_TIMEOUT) return 0;
    if (r) return fail(d, "handshake failed", r);
    if (!mbedtls_ssl_get_peer_cert(&d->ssl)) return fail(d, "the peer sent no certificate", 0);
    mbedtls_dtls_srtp_info srtp;
    mbedtls_ssl_get_dtls_srtp_negotiation_result(&d->ssl, &srtp);
    if (srtp.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile) != MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80) return fail(d, "no SRTP profile in common", 0);
    if (!d->have_secret) return fail(d, "no master secret exported", 0);
    d->done = 1;
    return 1;
}

int dtls_feed(struct dtls *d, const uint8_t *b, size_t n)
{
    if (n > sizeof d->in) return d->done ? 1 : 0;
    memcpy(d->in, b, n); d->in_n = n; d->has_in = 1;
    int r = step(d);
    d->has_in = 0;
    return r;
}

int dtls_tick(struct dtls *d) { return d->done ? 1 : step(d); }

int dtls_srtp_keys(struct dtls *d, uint8_t own_key[16], uint8_t own_salt[14], uint8_t peer_key[16], uint8_t peer_salt[14])
{
    uint8_t out[60];
    if (!d->done || mbedtls_ssl_tls_prf(d->prf, d->master, 48, "EXTRACTOR-dtls_srtp", d->randoms, 64, out, sizeof out)) return -1;
    memcpy(peer_key, out, 16); memcpy(own_key, out + 16, 16);           /* client key, server key, client salt, server salt */
    memcpy(peer_salt, out + 32, 14); memcpy(own_salt, out + 46, 14);
    return 0;
}

const char *dtls_error(struct dtls *d) { return d->why; }
