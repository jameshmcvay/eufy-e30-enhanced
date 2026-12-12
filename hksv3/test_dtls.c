/* test_dtls: dtls.c as the server against an mbedTLS DTLS client in memory (handshake, both
 * fingerprints, the SRTP keys on both sides, a wrong fingerprint, a lost flight), and with
 *   test_dtls serve PORT PEER_FINGERPRINT
 * a UDP server that prints its fingerprint, then the SRTP keys, for test_dtls.py to check against
 * OpenSSL's s_client. Built with mbedtls.sh mac. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/ssl.h>
#include <mbedtls/timing.h>
#include <mbedtls/x509_crt.h>
#include "dtls.h"

static int failures;
static void expect(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void hex(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", b[i]); }

/* ---- datagram queues between the two ends ---- */
struct queue { uint8_t d[64][2048]; size_t n[64]; int head, tail; };
static struct queue to_server, to_client;
static int drop_server;              /* datagrams from the server to lose */
static void push(struct queue *q, const uint8_t *b, size_t n) { memcpy(q->d[q->tail % 64], b, n); q->n[q->tail % 64] = n; q->tail++; }
static int server_send(void *ctx, const uint8_t *b, size_t n)
{
    (void)ctx;
    if (drop_server > 0) { drop_server--; return 0; }
    push(&to_client, b, n); return 0;
}
static int client_send(void *ctx, const unsigned char *b, size_t n) { (void)ctx; push(&to_server, b, n); return (int)n; }
static int client_recv(void *ctx, unsigned char *b, size_t n)
{
    (void)ctx;
    if (to_client.head == to_client.tail) return MBEDTLS_ERR_SSL_WANT_READ;
    size_t c = to_client.n[to_client.head % 64]; if (c > n) c = n;
    memcpy(b, to_client.d[to_client.head % 64], c); to_client.head++;
    return (int)c;
}

/* ---- the client: its own key and certificate, the server checked against dtls_fingerprint() ---- */
static mbedtls_entropy_context entropy;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_pk_context ckey;
static mbedtls_x509_crt ccert;
static char cfp[16 + 3 * 32];
static uint8_t c_master[48], c_randoms[64]; static mbedtls_tls_prf_types c_prf;

static void fingerprint_of(const mbedtls_x509_crt *c, char *out, size_t cap)
{
    uint8_t h[32]; int k = snprintf(out, cap, "sha-256 ");
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), c->raw.p, c->raw.len, h);
    for (int i = 0; i < 32; i++) k += snprintf(out + k, cap - (size_t)k, i ? ":%02X" : "%02X", h[i]);
}

static int client_verify(void *p, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    (void)p; char fp[16 + 3 * 32];
    if (depth) { *flags = 0; return 0; }
    fingerprint_of(crt, fp, sizeof fp);
    *flags = strcmp(fp, dtls_fingerprint()) ? MBEDTLS_X509_BADCERT_NOT_TRUSTED : 0;
    return 0;
}

static void client_keys(void *p, mbedtls_ssl_key_export_type t, const unsigned char *s, size_t n,
                        const unsigned char cr[32], const unsigned char sr[32], mbedtls_tls_prf_types prf)
{
    (void)p;
    if (t != MBEDTLS_SSL_KEY_EXPORT_TLS12_MASTER_SECRET || n != 48) return;
    memcpy(c_master, s, 48); memcpy(c_randoms, cr, 32); memcpy(c_randoms + 32, sr, 32); c_prf = prf;
}

static void make_client_cert(void)
{
    static uint8_t der[1024];
    mbedtls_entropy_init(&entropy); mbedtls_ctr_drbg_init(&drbg);
    mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const uint8_t *)"test", 4);
    mbedtls_pk_init(&ckey); mbedtls_pk_setup(&ckey, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(ckey), mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_cert w; mbedtls_x509write_crt_init(&w);
    uint8_t serial[1] = { 1 };
    mbedtls_x509write_crt_set_subject_key(&w, &ckey); mbedtls_x509write_crt_set_issuer_key(&w, &ckey);
    mbedtls_x509write_crt_set_subject_name(&w, "CN=peer"); mbedtls_x509write_crt_set_issuer_name(&w, "CN=peer");
    mbedtls_x509write_crt_set_serial_raw(&w, serial, 1);
    mbedtls_x509write_crt_set_validity(&w, "20250101000000", "20450101000000");
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    int n = mbedtls_x509write_crt_der(&w, der, sizeof der, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_x509write_crt_free(&w);
    mbedtls_x509_crt_init(&ccert); mbedtls_x509_crt_parse_der(&ccert, der + sizeof der - n, (size_t)n);
    fingerprint_of(&ccert, cfp, sizeof cfp);
}

/* One handshake between a fresh client and a dtls.c session given this fingerprint for the client.
 * Returns the server's final dtls_feed/dtls_tick result; *client_ok is the client's. */
static int run(const char *fp_for_server, int drop, int *client_ok, struct dtls **out)
{
    mbedtls_ssl_config cc; mbedtls_ssl_context c; mbedtls_timing_delay_context t;
    memset(&to_server, 0, sizeof to_server); memset(&to_client, 0, sizeof to_client); drop_server = drop;
    mbedtls_ssl_config_init(&cc);
    mbedtls_ssl_config_defaults(&cc, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_rng(&cc, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_conf_own_cert(&cc, &ccert, &ckey); mbedtls_ssl_conf_ca_chain(&cc, &ccert, 0);
    mbedtls_ssl_conf_authmode(&cc, MBEDTLS_SSL_VERIFY_REQUIRED); mbedtls_ssl_conf_verify(&cc, client_verify, 0);
    static const mbedtls_ssl_srtp_profile profiles[] = { MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET };
    mbedtls_ssl_conf_dtls_srtp_protection_profiles(&cc, profiles);
    mbedtls_ssl_init(&c); mbedtls_ssl_setup(&c, &cc);
    mbedtls_ssl_set_bio(&c, 0, client_send, client_recv, 0);
    mbedtls_ssl_set_timer_cb(&c, &t, mbedtls_timing_set_delay, mbedtls_timing_get_delay);
    mbedtls_ssl_set_export_keys_cb(&c, client_keys, 0);
    struct dtls *d = dtls_new(fp_for_server, server_send, 0);
    int sr = 0, cr = 1;
    struct timeval start, now; gettimeofday(&start, 0);
    for (;;) {
        if (cr) {
            cr = mbedtls_ssl_handshake(&c);
            if (cr == MBEDTLS_ERR_SSL_WANT_READ || cr == MBEDTLS_ERR_SSL_TIMEOUT) cr = 1;
            else if (cr) cr = -1;
        }
        while (to_server.head != to_server.tail) {
            sr = dtls_feed(d, to_server.d[to_server.head % 64], to_server.n[to_server.head % 64]); to_server.head++;
        }
        if (!sr) sr = dtls_tick(d);
        if ((cr <= 0 && sr) || sr < 0) break;
        gettimeofday(&now, 0);
        if (now.tv_sec - start.tv_sec > 8) break;
        usleep(2000);
    }
    *client_ok = cr == 0;
    mbedtls_ssl_free(&c); mbedtls_ssl_config_free(&cc);
    if (out) *out = d; else dtls_free(d);
    return sr;
}

static int udp = -1;
static int send_to(void *ctx, const uint8_t *b, size_t n)
{
    return sendto(udp, b, n, 0, (struct sockaddr *)ctx, sizeof(struct sockaddr_in)) < 0 ? -1 : 0;
}

static int serve(int port, const char *peer_fp)
{
    int s = udp = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) }, from;
    if (bind(s, (struct sockaddr *)&a, sizeof a)) return 1;
    printf("%s\n", dtls_fingerprint()); fflush(stdout);
    static struct sockaddr_in peer;
    struct dtls *d = 0;
    struct timeval tv = { 0, 50000 }; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (int i = 0; i < 400; i++) {
        uint8_t b[2048]; socklen_t fl = sizeof from;
        ssize_t n = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
        int r = 0;
        if (n > 0 && dtls_is(b, (size_t)n)) {
            if (!d) { peer = from; d = dtls_new(peer_fp, send_to, &peer); }
            r = dtls_feed(d, b, (size_t)n);
        } else if (d) r = dtls_tick(d);
        if (r < 0) { printf("failed: %s\n", dtls_error(d)); return 1; }
        if (r > 0) {
            uint8_t ok[16], os[14], pk[16], ps[14];
            dtls_srtp_keys(d, ok, os, pk, ps);
            hex(pk, 16); hex(ok, 16); hex(ps, 14); hex(os, 14); printf("\n"); fflush(stdout);
            for (int j = 0; j < 20; j++) {           /* answer retransmissions until the client is done */
                n = recvfrom(s, b, sizeof b, 0, (struct sockaddr *)&from, &fl);
                if (n > 0) dtls_feed(d, b, (size_t)n);
            }
            return 0;
        }
    }
    printf("timed out\n");
    return 1;
}

int main(int argc, char **argv)
{
    if (dtls_global_init()) { printf("FAIL dtls_global_init\n"); return 1; }
    if (argc == 4 && !strcmp(argv[1], "serve")) return serve(atoi(argv[2]), argv[3]);
    make_client_cert();
    expect(!strncmp(dtls_fingerprint(), "sha-256 ", 8) && strlen(dtls_fingerprint()) == 8 + 95, "the camera's fingerprint has the SDP form");

    int cok; struct dtls *d;
    int sr = run(cfp, 0, &cok, &d);
    expect(sr == 1 && cok, "handshake: both ends finish and accept each other's fingerprint");
    uint8_t ok[16], os[14], pk[16], ps[14], want[60];
    mbedtls_ssl_tls_prf(c_prf, c_master, 48, "EXTRACTOR-dtls_srtp", c_randoms, 64, want, sizeof want);
    expect(sr == 1 && !dtls_srtp_keys(d, ok, os, pk, ps) && !memcmp(pk, want, 16) && !memcmp(ok, want + 16, 16) &&
           !memcmp(ps, want + 32, 14) && !memcmp(os, want + 46, 14), "SRTP keys: the server's match the client's export, sides the right way round");
    dtls_free(d);

    char lower[sizeof cfp]; for (size_t i = 0; i < sizeof cfp; i++) lower[i] = (char)(cfp[i] >= 'A' && cfp[i] <= 'F' ? cfp[i] + 32 : cfp[i]);
    sr = run(lower, 0, &cok, 0);
    expect(sr == 1 && cok, "a lower-case fingerprint in the answer works too");

    char wrong[sizeof cfp]; memcpy(wrong, cfp, sizeof cfp); wrong[8] = wrong[8] == 'A' ? 'B' : 'A';
    sr = run(wrong, 0, &cok, &d);
    expect(sr == -1 && !cok && strstr(dtls_error(d), "SDP answer"), "a certificate that is not the one in the answer is refused");
    dtls_free(d);

    sr = run(cfp, 1, &cok, 0);
    expect(sr == 1 && cok, "the server's first datagram lost: retransmission recovers");
    expect(!dtls_new("sha-256 zz", server_send, 0), "a malformed fingerprint is refused at the start");
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
