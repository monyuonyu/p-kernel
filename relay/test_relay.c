/*
 *  relay/test_relay.c — v2 relay test harness.
 *
 *  Six sequential scenarios drive ./relay through a 32-byte test key:
 *    1. happy        — A→B and B→A DATA round-trip with valid HMAC
 *    2. bad_hmac     — DATA with corrupted MAC is dropped by relay
 *    3. replay       — DATA with reused nonce is dropped
 *    4. out_of_window— DATA with nonce << max is dropped
 *    5. missing_key  — relay refuses to start with no key + no --insecure
 *    6. insecure_v1  — relay started with --insecure forwards v1 packets
 *                      (backward-compat path used by the existing single-
 *                      host pmesh demos)
 *
 *  Scenarios 1..4 share a single relay child (spawned once at top); the
 *  parent opens two sockets, registers them, and orchestrates each test
 *  by sendto+recv with timeouts. Scenarios 5 and 6 each spawn their own
 *  relay on a different port.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <stdint.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>

#include "sha256.h"
#include "tcp_frame.h"   /* SLICE 3: the shared [u16 len][pkt] de-framer */

#define MAGIC       0x52454C59U
#define VER_V1      1
#define VER_V2      2
#define HEAD        12
#define AUTH        24
#define HMAC16      16
#define PORT        27400
#define REL_REG     1
#define REL_DATA    2
#define REL_KA      3

/* Test key — 32 bytes, all 0xA5 so it's recognisable in any hex dump. */
static const uint8_t TEST_KEY[32] = {
    0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,
    0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,
    0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,
    0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,0xa5,
};
static const char TEST_KEY_HEX[] =
    "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5"
    "a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5";

/* --- packet helpers ------------------------------------------------------ */

static void store_u64_le(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (i * 8)) & 0xff);
}

/* Build a v2 packet with valid HMAC. Returns total length. */
static int pkt_make_v2(unsigned char *buf,
                       unsigned type, unsigned src, unsigned dst,
                       uint64_t nonce,
                       const void *payload, int plen)
{
    /* HEAD(12) */
    buf[0] = (uint8_t)(MAGIC      & 0xff);
    buf[1] = (uint8_t)((MAGIC>>8) & 0xff);
    buf[2] = (uint8_t)((MAGIC>>16)& 0xff);
    buf[3] = (uint8_t)((MAGIC>>24)& 0xff);
    buf[4] = VER_V2;
    buf[5] = (uint8_t)type;
    buf[6] = (uint8_t)src;
    buf[7] = (uint8_t)dst;
    buf[8] = buf[9] = buf[10] = buf[11] = 0;

    /* AUTH(24) — nonce + hmac16. MAC covers ver||type||src||dst||nonce||payload. */
    store_u64_le(buf + HEAD, nonce);

    uint8_t preamble[12];
    preamble[0] = VER_V2;
    preamble[1] = (uint8_t)type;
    preamble[2] = (uint8_t)src;
    preamble[3] = (uint8_t)dst;
    store_u64_le(preamble + 4, nonce);

    sha256_ctx c;
    uint8_t k[SHA256_BLOCK_SIZE];
    uint8_t ipad[SHA256_BLOCK_SIZE];
    uint8_t opad[SHA256_BLOCK_SIZE];
    uint8_t inner[SHA256_DIGEST_SIZE];
    uint8_t outer[SHA256_DIGEST_SIZE];
    memcpy(k, TEST_KEY, sizeof(TEST_KEY));
    memset(k + sizeof(TEST_KEY), 0, SHA256_BLOCK_SIZE - sizeof(TEST_KEY));
    for (int i = 0; i < SHA256_BLOCK_SIZE; i++) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    sha256_init(&c);
    sha256_update(&c, ipad, SHA256_BLOCK_SIZE);
    sha256_update(&c, preamble, sizeof(preamble));
    if (plen > 0) sha256_update(&c, payload, (size_t)plen);
    sha256_final(&c, inner);
    sha256_init(&c);
    sha256_update(&c, opad, SHA256_BLOCK_SIZE);
    sha256_update(&c, inner, SHA256_DIGEST_SIZE);
    sha256_final(&c, outer);

    memcpy(buf + HEAD + 8, outer, HMAC16);

    if (payload && plen > 0) memcpy(buf + HEAD + AUTH, payload, (size_t)plen);
    return HEAD + AUTH + plen;
}

/* --- socket helpers ----------------------------------------------------- */

static int open_client_socket(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) { perror("socket"); return -1; }
    struct sockaddr_in any = {0};
    any.sin_family = AF_INET;
    if (bind(s, (struct sockaddr *)&any, sizeof(any)) < 0) {
        perror("bind"); close(s); return -1;
    }
    return s;
}

static void relay_addr(struct sockaddr_in *out)
{
    memset(out, 0, sizeof(*out));
    out->sin_family      = AF_INET;
    out->sin_addr.s_addr = htonl(0x7F000001);
    out->sin_port        = htons(PORT);
}

/* Send packet to relay. */
static int send_to_relay(int s, const unsigned char *buf, int len)
{
    struct sockaddr_in to;
    relay_addr(&to);
    return (int)sendto(s, buf, (size_t)len, 0,
                       (struct sockaddr *)&to, sizeof(to));
}

/* Receive with timeout. Returns payload length, -1 on timeout, -2 on error. */
static int recv_with_timeout(int s, unsigned char *buf, int buflen, int ms)
{
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ssize_t n = recv(s, buf, (size_t)buflen, 0);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
        return -2;
    }
    return (int)n;
}

/* Drain any leftover packets so a previous test doesn't bleed into the next. */
static void drain(int s)
{
    unsigned char buf[1500];
    for (;;) {
        int r = recv_with_timeout(s, buf, sizeof(buf), 50);
        if (r < 0) return;
    }
}

/* --- scenarios ---------------------------------------------------------- */

static int test_happy(int sa, int sb)
{
    unsigned char buf[1500];
    int n;

    /* REGISTER both with non-overlapping nonces. */
    n = pkt_make_v2(buf, REL_REG, 1, 0, 1, NULL, 0);
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto A REG"); return 1; }
    n = pkt_make_v2(buf, REL_REG, 2, 0, 1, NULL, 0);
    if (send_to_relay(sb, buf, n) < 0) { perror("sendto B REG"); return 1; }
    usleep(150 * 1000);

    const char *msg_ab = "hello from A";
    n = pkt_make_v2(buf, REL_DATA, 1, 2, 2, msg_ab, (int)strlen(msg_ab));
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto A DATA"); return 1; }

    int got = recv_with_timeout(sb, buf, sizeof(buf), 1000);
    if (got < HEAD + AUTH + (int)strlen(msg_ab)) {
        fprintf(stderr, "[happy] B receive failed (got=%d)\n", got);
        return 1;
    }
    if (memcmp(buf + HEAD + AUTH, msg_ab, strlen(msg_ab)) != 0) {
        fprintf(stderr, "[happy] B payload mismatch\n");
        return 1;
    }

    const char *msg_ba = "hello from B";
    n = pkt_make_v2(buf, REL_DATA, 2, 1, 2, msg_ba, (int)strlen(msg_ba));
    if (send_to_relay(sb, buf, n) < 0) { perror("sendto B DATA"); return 1; }

    got = recv_with_timeout(sa, buf, sizeof(buf), 1000);
    if (got < HEAD + AUTH + (int)strlen(msg_ba)) {
        fprintf(stderr, "[happy] A receive failed (got=%d)\n", got);
        return 1;
    }
    if (memcmp(buf + HEAD + AUTH, msg_ba, strlen(msg_ba)) != 0) {
        fprintf(stderr, "[happy] A payload mismatch\n");
        return 1;
    }
    fprintf(stderr, "[happy] PASS — A↔B round-trip with valid HMAC\n");
    return 0;
}

static int test_bad_hmac(int sa, int sb)
{
    unsigned char buf[1500];
    const char *msg = "should not arrive";

    /* Build a valid packet, then flip one HMAC byte. Use a fresh nonce so
     * replay isn't the reason for the drop. */
    int n = pkt_make_v2(buf, REL_DATA, 1, 2, 10, msg, (int)strlen(msg));
    buf[HEAD + 8] ^= 0x01;   /* corrupt first MAC byte */

    if (send_to_relay(sa, buf, n) < 0) { perror("sendto bad-mac"); return 1; }

    int got = recv_with_timeout(sb, buf, sizeof(buf), 500);
    if (got >= 0) {
        fprintf(stderr, "[bad_hmac] B received %d B — should have been dropped\n", got);
        return 1;
    }
    fprintf(stderr, "[bad_hmac] PASS — corrupted MAC dropped\n");
    return 0;
}

static int test_replay(int sa, int sb)
{
    unsigned char buf[1500];
    const char *msg = "first send only";

    int n = pkt_make_v2(buf, REL_DATA, 1, 2, 20, msg, (int)strlen(msg));

    /* Send #1 — should arrive. */
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto replay #1"); return 1; }
    int got = recv_with_timeout(sb, buf, sizeof(buf), 1000);
    if (got < HEAD + AUTH + (int)strlen(msg)) {
        fprintf(stderr, "[replay] B missed legit send (got=%d)\n", got);
        return 1;
    }

    /* Send #2 — identical packet, replay. Must be dropped. */
    n = pkt_make_v2(buf, REL_DATA, 1, 2, 20, msg, (int)strlen(msg));
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto replay #2"); return 1; }
    got = recv_with_timeout(sb, buf, sizeof(buf), 500);
    if (got >= 0) {
        fprintf(stderr, "[replay] B received replayed packet — should drop\n");
        return 1;
    }
    fprintf(stderr, "[replay] PASS — duplicate nonce dropped\n");
    return 0;
}

static int test_out_of_window(int sa, int sb)
{
    unsigned char buf[1500];
    const char *msg = "high water mark";

    /* Advance the window with a high nonce. */
    int n = pkt_make_v2(buf, REL_DATA, 1, 2, 1000, msg, (int)strlen(msg));
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto OoW #1"); return 1; }
    int got = recv_with_timeout(sb, buf, sizeof(buf), 1000);
    if (got < HEAD + AUTH + (int)strlen(msg)) {
        fprintf(stderr, "[out_of_window] B missed high-nonce send (got=%d)\n", got);
        return 1;
    }

    /* Now send with a nonce far below max-64. Must be dropped. */
    const char *late = "ancient";
    n = pkt_make_v2(buf, REL_DATA, 1, 2, 100, late, (int)strlen(late));
    if (send_to_relay(sa, buf, n) < 0) { perror("sendto OoW #2"); return 1; }
    got = recv_with_timeout(sb, buf, sizeof(buf), 500);
    if (got >= 0) {
        fprintf(stderr, "[out_of_window] B received out-of-window packet (got=%d)\n", got);
        return 1;
    }
    fprintf(stderr, "[out_of_window] PASS — nonce << max dropped\n");
    return 0;
}

/* --- scenario 5: missing_key startup refusal ---------------------------- */

static int test_missing_key(void)
{
    pid_t pid = fork();
    if (pid < 0) { perror("fork mk"); return 1; }
    if (pid == 0) {
        /* Child: unset key, no --insecure, expect immediate exit(2). */
        unsetenv("PKERNEL_RELAY_KEY");
        /* Redirect stderr to /dev/null to keep test output clean. */
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, 2); close(devnull); }
        execl("./relay", "./relay", "-p", "27490", (char *)NULL);
        _exit(127);
    }
    int st = 0;
    /* Give it up to 1s to refuse. */
    for (int i = 0; i < 20; i++) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) break;
        usleep(50 * 1000);
    }
    if (!WIFEXITED(st)) {
        kill(pid, SIGKILL); waitpid(pid, NULL, 0);
        fprintf(stderr, "[missing_key] FAIL — relay did not exit promptly\n");
        return 1;
    }
    if (WEXITSTATUS(st) != 2) {
        fprintf(stderr, "[missing_key] FAIL — wrong exit code %d (want 2)\n",
                WEXITSTATUS(st));
        return 1;
    }
    fprintf(stderr, "[missing_key] PASS — relay refused to start without key\n");
    return 0;
}

/* --- scenario 6: --insecure + v1 wire ---------------------------------- */

/* Build a v1 packet (no AUTH block). Returns total length. */
static int pkt_make_v1(unsigned char *buf,
                       unsigned type, unsigned src, unsigned dst,
                       const void *payload, int plen)
{
    buf[0] = (uint8_t)(MAGIC      & 0xff);
    buf[1] = (uint8_t)((MAGIC>>8) & 0xff);
    buf[2] = (uint8_t)((MAGIC>>16)& 0xff);
    buf[3] = (uint8_t)((MAGIC>>24)& 0xff);
    buf[4] = VER_V1;
    buf[5] = (uint8_t)type;
    buf[6] = (uint8_t)src;
    buf[7] = (uint8_t)dst;
    buf[8] = buf[9] = buf[10] = buf[11] = 0;
    if (payload && plen > 0) memcpy(buf + HEAD, payload, (size_t)plen);
    return HEAD + plen;
}

static int test_insecure_v1(void)
{
    const int port = 27410;
    pid_t pid = fork();
    if (pid < 0) { perror("fork v1"); return 1; }
    if (pid == 0) {
        unsetenv("PKERNEL_RELAY_KEY");
        char p[16]; snprintf(p, sizeof(p), "%d", port);
        execl("./relay", "./relay", "--insecure", "-p", p, "-v", (char *)NULL);
        _exit(127);
    }
    usleep(400 * 1000);

    int sa = open_client_socket();
    int sb = open_client_socket();
    if (sa < 0 || sb < 0) {
        kill(pid, SIGTERM); waitpid(pid, NULL, 0);
        return 1;
    }

    /* Override default relay_addr port for this test by sendto-ing manually. */
    struct sockaddr_in to = {0};
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = htonl(0x7F000001);
    to.sin_port        = htons(port);

    unsigned char buf[1500];
    int n;
    int rv = 0;

    n = pkt_make_v1(buf, REL_REG, 1, 0, NULL, 0);
    if (sendto(sa, buf, (size_t)n, 0, (struct sockaddr*)&to, sizeof(to)) < 0) goto fail;
    n = pkt_make_v1(buf, REL_REG, 2, 0, NULL, 0);
    if (sendto(sb, buf, (size_t)n, 0, (struct sockaddr*)&to, sizeof(to)) < 0) goto fail;
    usleep(150 * 1000);

    const char *msg = "v1 plaintext";
    n = pkt_make_v1(buf, REL_DATA, 1, 2, msg, (int)strlen(msg));
    if (sendto(sa, buf, (size_t)n, 0, (struct sockaddr*)&to, sizeof(to)) < 0) goto fail;

    int got = recv_with_timeout(sb, buf, sizeof(buf), 1000);
    if (got < HEAD + (int)strlen(msg)
        || memcmp(buf + HEAD, msg, strlen(msg)) != 0) {
        fprintf(stderr, "[insecure_v1] B did not receive v1 payload (got=%d)\n", got);
        rv = 1;
    } else {
        fprintf(stderr, "[insecure_v1] PASS — v1 packet forwarded in --insecure mode\n");
    }

    goto cleanup;
fail:
    perror("insecure_v1 sendto");
    rv = 1;
cleanup:
    close(sa); close(sb);
    kill(pid, SIGTERM); waitpid(pid, NULL, 0);
    return rv;
}

/* --- SLICE 3 scenario 7: de-framer unit cert ---------------------------- */
/*
 *  The load-bearing claim of tcp_frame.h: a length-prefixed TCP byte stream
 *  re-splits into the EXACT original packets no matter how TCP chops the
 *  stream, because the 2-byte length prefix carries the boundary a raw byte
 *  stream lacks. This cert proves it AND its falsifier: a naive concat with
 *  NO length prefix mis-reads the boundary and the recovery fails.
 */

/* Feed `stream` (length slen) through a TcpReasm in `chunk`-byte bites
 * (chunk<=0 = all at once) and return 1 iff it recovers EXACTLY the two
 * expected payloads, byte-identical. */
static int deframe_recovers(const unsigned char *stream, int slen, int chunk,
                            const unsigned char *e1, int l1,
                            const unsigned char *e2, int l2)
{
    TcpReasm r;
    tcp_reasm_init(&r);
    unsigned char got[2][2048];
    int gotlen[2] = { -1, -1 };
    int ngot = 0;
    int off  = 0;
    while (off < slen) {
        int take = (chunk <= 0) ? (slen - off) : chunk;
        if (take > slen - off) take = slen - off;
        int pushed = tcp_reasm_push(&r, stream + off, take);
        off += pushed;
        if (pushed < take) break;                  /* reasm buffer full        */
        for (;;) {
            unsigned char out[2048];
            int plen = tcp_reasm_next(&r, out, (int)sizeof(out));
            if (plen == 0) break;                  /* need more bytes          */
            if (plen < 0)  return 0;               /* frame > out cap          */
            if (ngot < 2) { memcpy(got[ngot], out, (size_t)plen); gotlen[ngot] = plen; }
            ngot++;
        }
    }
    if (ngot != 2) return 0;
    if (gotlen[0] != l1 || memcmp(got[0], e1, (size_t)l1) != 0) return 0;
    if (gotlen[1] != l2 || memcmp(got[1], e2, (size_t)l2) != 0) return 0;
    return 1;
}

static int test_deframer(void)
{
    /* Two distinct payloads with DIFFERENT lengths. p1's first two bytes are
     * forced to 0x00 0x05 so a NAIVE concat (no length prefix) mis-reads the
     * frame length as 5 and mis-splits — giving the falsifier real teeth. */
    unsigned char p1[19], p2[37];
    for (int i = 0; i < (int)sizeof(p1); i++) p1[i] = (unsigned char)(0x41 + (i % 26));
    for (int i = 0; i < (int)sizeof(p2); i++) p2[i] = (unsigned char)(0x80 ^ (i * 7));
    p1[0] = 0x00; p1[1] = 0x05;

    /* Correctly framed stream: [len p1][p1][len p2][p2]. */
    unsigned char framed[2 * TCP_FRAME_LENPFX + sizeof(p1) + sizeof(p2)];
    int o = 0;
    o += tcp_frame_encode(framed + o, p1, (int)sizeof(p1));
    o += tcp_frame_encode(framed + o, p2, (int)sizeof(p2));

    int ok_1 = deframe_recovers(framed, o, 1, p1, sizeof(p1), p2, sizeof(p2));
    int ok_3 = deframe_recovers(framed, o, 3, p1, sizeof(p1), p2, sizeof(p2));
    int ok_7 = deframe_recovers(framed, o, 7, p1, sizeof(p1), p2, sizeof(p2));
    int ok_all = deframe_recovers(framed, o, 0, p1, sizeof(p1), p2, sizeof(p2));

    /* FALSIFIER: a naive concat with NO length prefix must FAIL to recover —
     * proving the length prefix is load-bearing, not decoration. */
    unsigned char naive[sizeof(p1) + sizeof(p2)];
    memcpy(naive, p1, sizeof(p1));
    memcpy(naive + sizeof(p1), p2, sizeof(p2));
    int falsifier_recovers =
        deframe_recovers(naive, (int)sizeof(naive), 1, p1, sizeof(p1), p2, sizeof(p2));

    if (!(ok_1 && ok_3 && ok_7 && ok_all) || falsifier_recovers) {
        fprintf(stderr, "[deframer] FAIL — 1=%d 3=%d 7=%d all=%d falsifier_recovers=%d\n",
                ok_1, ok_3, ok_7, ok_all, falsifier_recovers);
        return 1;
    }
    fprintf(stderr, "[deframer] PASS — length-framed stream re-splits to the exact "
                    "2 payloads under 1/3/7/all-byte chunking\n");
    fprintf(stderr, "[deframer] FALSIFIER FAILS as required — naive concat (no length "
                    "prefix) does NOT recover the payloads (recovered=%d, want 0)\n",
                    falsifier_recovers);
    return 0;
}

/* --- SLICE 3 scenario 8: relay TCP↔UDP round-trip ----------------------- */

/* Write one length-framed packet to a TCP stream (blocking, drains partials). */
static int tcp_send_framed_test(int fd, const unsigned char *pkt, int len)
{
    unsigned char out[TCP_FRAME_LENPFX + 2048];
    int total = tcp_frame_encode(out, pkt, len);
    if (total < 0) return -1;
    int off = 0;
    while (off < total) {
        ssize_t w = send(fd, out + off, (size_t)(total - off), MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        off += (int)w;
    }
    return 0;
}

/* Receive ONE length-framed packet with timeout, reassembling across reads. */
static int tcp_recv_framed_test(int fd, TcpReasm *r,
                                unsigned char *out, int outcap, int ms)
{
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    for (;;) {
        int plen = tcp_reasm_next(r, out, outcap);
        if (plen > 0) return plen;
        if (plen < 0) return -2;
        unsigned char tmp[2048];
        ssize_t k = recv(fd, tmp, sizeof(tmp), 0);
        if (k == 0) return -3;
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return -1;
            return -2;
        }
        tcp_reasm_push(r, tmp, (int)k);
    }
}

static int test_tcp_roundtrip(void)
{
    const int port = 27420;
    pid_t pid = fork();
    if (pid < 0) { perror("fork tcp"); return 1; }
    if (pid == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        char p[16]; snprintf(p, sizeof(p), "%d", port);
        execl("./relay", "./relay", "-p", p, "-v", (char *)NULL);
        _exit(127);
    }
    usleep(500 * 1000);   /* let relay bind UDP + TCP */

    int rv  = 1;
    int udp = open_client_socket();
    int tcp = socket(AF_INET, SOCK_STREAM, 0);
    unsigned char buf[1500];
    TcpReasm rr;
    tcp_reasm_init(&rr);

    struct sockaddr_in to = {0};
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = htonl(0x7F000001);
    to.sin_port        = htons(port);

    if (udp < 0 || tcp < 0) goto done;
    if (connect(tcp, (struct sockaddr *)&to, sizeof(to)) < 0) {
        perror("[tcp_roundtrip] connect"); goto done;
    }

    /* Register: UDP node 2 via sendto, TCP node 3 via the length-framed stream. */
    int n = pkt_make_v2(buf, REL_REG, 2, 0, 1, NULL, 0);
    sendto(udp, buf, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
    n = pkt_make_v2(buf, REL_REG, 3, 0, 1, NULL, 0);
    if (tcp_send_framed_test(tcp, buf, n) < 0) goto done;
    usleep(200 * 1000);

    /* TCP(3) -> UDP(2): the UDP peer must receive the de-framed payload. */
    const char *msg_tu = "tcp->udp via relay";
    n = pkt_make_v2(buf, REL_DATA, 3, 2, 2, msg_tu, (int)strlen(msg_tu));
    if (tcp_send_framed_test(tcp, buf, n) < 0) goto done;
    int got = recv_with_timeout(udp, buf, sizeof(buf), 1500);
    if (got < HEAD + AUTH + (int)strlen(msg_tu) ||
        memcmp(buf + HEAD + AUTH, msg_tu, strlen(msg_tu)) != 0) {
        fprintf(stderr, "[tcp_roundtrip] UDP node missed TCP->UDP payload (got=%d)\n", got);
        goto done;
    }

    /* UDP(2) -> TCP(3): the TCP peer must receive it length-framed. */
    const char *msg_ut = "udp->tcp via relay";
    n = pkt_make_v2(buf, REL_DATA, 2, 3, 2, msg_ut, (int)strlen(msg_ut));
    sendto(udp, buf, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
    unsigned char rxp[2048];
    int plen = tcp_recv_framed_test(tcp, &rr, rxp, sizeof(rxp), 1500);
    if (plen < HEAD + AUTH + (int)strlen(msg_ut) ||
        memcmp(rxp + HEAD + AUTH, msg_ut, strlen(msg_ut)) != 0) {
        fprintf(stderr, "[tcp_roundtrip] TCP node missed UDP->TCP payload (plen=%d)\n", plen);
        goto done;
    }

    fprintf(stderr, "[tcp_roundtrip] PASS — TCP node and UDP node exchanged A↔B "
                    "through the relay (one TCP, one UDP, same node table)\n");
    rv = 0;
done:
    if (tcp >= 0) close(tcp);
    if (udp >= 0) close(udp);
    kill(pid, SIGTERM); waitpid(pid, NULL, 0);
    return rv;
}

/* --- scenario 12: a TCP client that stops reading ----------------------- */
/*
 * The relay gives up on a write after 1 s. If part of a frame is already in the
 * stream by then, the next frame would land in the middle of it and every frame
 * after that would be cut in the wrong place. So a connection whose write failed
 * must end: the client sees whole frames, then EOF, never a torn one.
 */
static int test_tcp_slow_reader(void)
{
    const int port = 27426;
    pid_t pid = fork();
    if (pid < 0) { perror("fork slow"); return 1; }
    if (pid == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        char p[16]; snprintf(p, sizeof(p), "%d", port);
        execl("./relay", "./relay", "-p", p, (char *)NULL);
        _exit(127);
    }
    usleep(500 * 1000);

    int rv = 1, udp = open_client_socket(), tcp = socket(AF_INET, SOCK_STREAM, 0);
    static unsigned char buf[2048];
    unsigned char body[1300];
    memset(body, 0xAB, sizeof(body));
    struct sockaddr_in to = {0};
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = htonl(0x7F000001);
    to.sin_port        = htons(port);
    TcpReasm rr;
    tcp_reasm_init(&rr);
    int small = 4096, frames = 0, plen = 0, n;
    if (udp < 0 || tcp < 0) goto done;
    setsockopt(tcp, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
    if (connect(tcp, (struct sockaddr *)&to, sizeof(to)) < 0) { perror("[tcp_slow] connect"); goto done; }
    n = pkt_make_v2(buf, REL_REG, 3, 0, 1, NULL, 0);
    if (tcp_send_framed_test(tcp, buf, n) < 0) goto done;
    usleep(200 * 1000);

    /* 6 MB to a client that does not read: the relay's send buffer fills up */
    uint64_t nonce = 1;
    for (int i = 0; i < 4800; i++) {
        n = pkt_make_v2(buf, REL_DATA, 2, 3, nonce++, body, (int)sizeof(body));
        sendto(udp, buf, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
        if (i % 50 == 0) usleep(1000);
    }
    usleep(2000 * 1000);                     /* the 1 s write limit passes */

    /* it wakes up, says it is still there, and reads on */
    n = pkt_make_v2(buf, REL_REG, 3, 0, 2, NULL, 0);
    (void)tcp_send_framed_test(tcp, buf, n);
    for (int i = 0; i < 6000; i++) {
        if (i < 200) {                       /* more traffic while it reads */
            n = pkt_make_v2(buf, REL_DATA, 2, 3, nonce++, body, (int)sizeof(body));
            sendto(udp, buf, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
        }
        errno = 0;
        plen = tcp_recv_framed_test(tcp, &rr, buf, sizeof(buf), 1500);
        if (plen <= 0) break;
        if (plen < HEAD || buf[0] != 0x59 || buf[1] != 0x4C || buf[2] != 0x45 || buf[3] != 0x52) {
            fprintf(stderr, "[tcp_slow] torn stream after %d whole frames (len=%d)\n", frames, plen);
            goto done;
        }
        frames++;
    }
    /* the connection must end: -3 = EOF, or a reset (we wrote after the relay
     * closed). -2 without a reset is a length no frame can have. */
    if (frames == 0 || !(plen == -3 || errno == ECONNRESET)) {
        fprintf(stderr, "[tcp_slow] no clean end after %d frames (plen=%d)\n", frames, plen);
        goto done;
    }
    fprintf(stderr, "[tcp_slow] PASS — %d whole frames, then %s\n",
            frames, plen == -3 ? "EOF" : "a reset");
    rv = 0;
done:
    if (tcp >= 0) close(tcp);
    if (udp >= 0) close(udp);
    kill(pid, SIGTERM); waitpid(pid, NULL, 0);
    return rv;
}

/* --- scenario 13: TCP streams that say nothing ------------------------- */
/*
 * A phone that changes networks leaves its stream open without a FIN, and
 * anybody can connect and say nothing. (a) all slots taken by silent streams: a
 * node still gets in. (b) a node's stream that went silent is closed after the
 * idle time, and one that sends keepalives is not.
 */
static int tcp_to(int port)
{
    struct sockaddr_in to = {0};
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = htonl(0x7F000001);
    to.sin_port        = htons(port);
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s >= 0 && connect(s, (struct sockaddr *)&to, sizeof(to)) < 0) { close(s); s = -1; }
    return s;
}

/* one keepalive; 1 = its echo came back */
static int tcp_echo(int s, TcpReasm *rr, int node, uint64_t nonce)
{
    unsigned char b[256], rx[256];
    int n = pkt_make_v2(b, 3 /* KEEPALIVE */, node, 0, nonce, NULL, 0);
    if (s < 0 || tcp_send_framed_test(s, b, n) < 0) return 0;
    return tcp_recv_framed_test(s, rr, rx, sizeof(rx), 1500) == n && memcmp(rx, b, (size_t)n) == 0;
}

static int test_tcp_idle(void)
{
    const int port = 27427;
    pid_t pid = fork();
    if (pid < 0) { perror("fork idle"); return 1; }
    if (pid == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        setenv("PKERNEL_RELAY_IDLE", "2", 1);
        char p[16]; snprintf(p, sizeof(p), "%d", port);
        execl("./relay", "./relay", "-p", p, (char *)NULL);
        _exit(127);
    }
    usleep(500 * 1000);

    int rv = 1, silent[64], a = -1, b = -1;
    static TcpReasm ra, rb;
    unsigned char rx[256];
    tcp_reasm_init(&ra); tcp_reasm_init(&rb);
    for (int i = 0; i < 64; i++) silent[i] = tcp_to(port);
    usleep(200 * 1000);
    a = tcp_to(port);
    if (!tcp_echo(a, &ra, 5, 1)) {
        fprintf(stderr, "[tcp_idle] 64 silent streams keep a node out\n"); goto done;
    }
    b = tcp_to(port);
    if (!tcp_echo(b, &rb, 6, 1)) { fprintf(stderr, "[tcp_idle] no second node\n"); goto done; }
    for (int i = 0; i < 10; i++) {              /* 5 s: a beats, b is silent */
        usleep(500 * 1000);
        if (!tcp_echo(a, &ra, 5, 2 + (uint64_t)i)) {
            fprintf(stderr, "[tcp_idle] a beating stream was closed\n"); goto done;
        }
    }
    if (tcp_recv_framed_test(b, &rb, rx, sizeof(rx), 500) != -3) {
        fprintf(stderr, "[tcp_idle] a stream idle for 5 s (limit 2) is still open\n"); goto done;
    }
    fprintf(stderr, "[tcp_idle] PASS — a node gets past 64 silent streams, an idle stream is closed\n");
    rv = 0;
done:
    for (int i = 0; i < 64; i++) if (silent[i] >= 0) close(silent[i]);
    if (a >= 0) close(a);
    if (b >= 0) close(b);
    kill(pid, SIGTERM); waitpid(pid, NULL, 0);
    return rv;
}

/* --- main --------------------------------------------------------------- */

/* --- N2b scenario 9: relay v3, 16-bit node ids -------------------------- */
/*
 * research/n2-wire16.md: v3 = v2 with the high bytes of src and dst in the
 * header's reserved bytes 8 and 9, and in the MAC. Byte 10 of a v1/v2 frame
 * says "I read v3"; a v3 frame only goes to nodes that said so (an old node
 * would take it for an unauthenticated v1 frame).
 */
#define PORT9       27402
#define PORT10      27403
#define PORT11      27404
#define REL_BCAST   4
static int port9 = PORT9;

static int pkt_make_v3(unsigned char *buf, unsigned type, unsigned src,
                       unsigned dst, uint64_t nonce,
                       const void *payload, int plen)
{
    buf[0] = (uint8_t)(MAGIC      & 0xff);
    buf[1] = (uint8_t)((MAGIC>>8) & 0xff);
    buf[2] = (uint8_t)((MAGIC>>16)& 0xff);
    buf[3] = (uint8_t)((MAGIC>>24)& 0xff);
    buf[4] = 3;
    buf[5] = (uint8_t)type;
    buf[6] = (uint8_t)(src & 0xff);
    buf[7] = (uint8_t)(dst & 0xff);
    buf[8] = (uint8_t)(src >> 8);
    buf[9] = (uint8_t)(dst >> 8);
    buf[10] = buf[11] = 0;
    store_u64_le(buf + HEAD, nonce);

    uint8_t preamble[14];
    preamble[0] = 3;
    preamble[1] = (uint8_t)type;
    preamble[2] = buf[6];
    preamble[3] = buf[7];
    store_u64_le(preamble + 4, nonce);
    preamble[12] = buf[8];
    preamble[13] = buf[9];

    sha256_ctx c;
    uint8_t k[SHA256_BLOCK_SIZE], ipad[SHA256_BLOCK_SIZE], opad[SHA256_BLOCK_SIZE];
    uint8_t inner[SHA256_DIGEST_SIZE], outer[SHA256_DIGEST_SIZE];
    memcpy(k, TEST_KEY, sizeof(TEST_KEY));
    memset(k + sizeof(TEST_KEY), 0, SHA256_BLOCK_SIZE - sizeof(TEST_KEY));
    for (int i = 0; i < SHA256_BLOCK_SIZE; i++) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    sha256_init(&c);
    sha256_update(&c, ipad, SHA256_BLOCK_SIZE);
    sha256_update(&c, preamble, sizeof(preamble));
    if (plen > 0) sha256_update(&c, payload, (size_t)plen);
    sha256_final(&c, inner);
    sha256_init(&c);
    sha256_update(&c, opad, SHA256_BLOCK_SIZE);
    sha256_update(&c, inner, SHA256_DIGEST_SIZE);
    sha256_final(&c, outer);
    memcpy(buf + HEAD + 8, outer, HMAC16);
    if (payload && plen > 0) memcpy(buf + HEAD + AUTH, payload, (size_t)plen);
    return HEAD + AUTH + plen;
}

static void send_p9(int s, const unsigned char *buf, int len)
{
    struct sockaddr_in to;
    relay_addr(&to);
    to.sin_port = htons(port9);
    sendto(s, buf, (size_t)len, 0, (struct sockaddr *)&to, sizeof(to));
}

/* A connected TCP client of the relay on port9, or -1. */
static int tcp_p9(void)
{
    struct sockaddr_in to = {0};
    int t = socket(AF_INET, SOCK_STREAM, 0);
    to.sin_family      = AF_INET;
    to.sin_addr.s_addr = htonl(0x7F000001);
    to.sin_port        = htons(port9);
    if (t >= 0 && connect(t, (struct sockaddr *)&to, sizeof(to)) < 0) {
        close(t);
        return -1;
    }
    return t;
}

static pid_t spawn_p9(int port, const char *idle, const char *delay)
{
    pid_t rp = fork();
    if (rp == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        if (idle)  setenv("PKERNEL_RELAY_IDLE", idle, 1);
        if (delay) setenv("RELAY_DELAY_MS", delay, 1);
        char p[16]; snprintf(p, sizeof(p), "%d", port);
        execl("./relay", "./relay", "-p", p, (char *)NULL);
        _exit(127);
    }
    port9 = port;
    usleep(500 * 1000);
    return rp;
}

/* 1 if s receives a frame within ms and its payload starts with `tag`. */
static int got(int s, const char *tag, int hdr, int ms)
{
    unsigned char b[1500];
    int r = recv_with_timeout(s, b, sizeof(b), ms);
    return r >= hdr + 2 && memcmp(b + hdr, tag, 2) == 0;
}

#define V9(name, cond) do { \
        if (cond) fprintf(stderr, "  v3 %s ok\n", name); \
        else { fprintf(stderr, "  v3 %s FAIL\n", name); fails++; } \
    } while (0)

static int test_v3_wide(void)
{
    fprintf(stderr, "\n=== scenario 9: relay v3 (16-bit ids) ===\n");
    pid_t rp = fork();
    if (rp < 0) return 1;
    if (rp == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        char p[16]; snprintf(p, sizeof(p), "%d", PORT9);
        execl("./relay", "./relay", "-p", p, "-v", (char *)NULL);
        _exit(127);
    }
    usleep(500 * 1000);
    int a = open_client_socket(), b = open_client_socket();   /* new 1, old 2 */
    int w = open_client_socket(), x = open_client_socket();   /* 300, 556: same low byte */
    unsigned char p[1500];
    int fails = 0, n;
    uint64_t na = 1000, nb = 2000, nw = 3000, nx = 4000;

    n = pkt_make_v2(p, REL_REG, 1, 0, na++, NULL, 0); p[10] = 3; send_p9(a, p, n);
    n = pkt_make_v2(p, REL_REG, 2, 0, nb++, NULL, 0);            send_p9(b, p, n);
    n = pkt_make_v3(p, REL_REG, 300, 0, nw++, NULL, 0);          send_p9(w, p, n);
    n = pkt_make_v3(p, REL_REG, 556, 0, nx++, NULL, 0);          send_p9(x, p, n);
    usleep(100 * 1000);

    /* a wide broadcast reaches the v3 readers, never the old node */
    n = pkt_make_v3(p, REL_BCAST, 300, 0, nw++, "W1", 2);
    send_p9(w, p, n);
    V9("bcast to new narrow", got(a, "W1", HEAD + AUTH, 300));
    V9("bcast to other wide", got(x, "W1", HEAD + AUTH, 300));
    V9("bcast not to old", recv_with_timeout(b, p, sizeof(p), 200) == -1);

    /* unicast: 300 and 556 share the low byte and must not alias */
    n = pkt_make_v3(p, REL_DATA, 1, 300, na++, "D1", 2);
    send_p9(a, p, n);
    V9("unicast to 300", got(w, "D1", HEAD + AUTH, 300));
    V9("unicast not to 556", recv_with_timeout(x, p, sizeof(p), 200) == -1);
    n = pkt_make_v3(p, REL_DATA, 1, 44, na++, "D0", 2);        /* low byte of 300 */
    send_p9(a, p, n);
    V9("id 44 is not 300", recv_with_timeout(w, p, sizeof(p), 200) == -1);

    /* the high bytes are under the MAC */
    n = pkt_make_v3(p, REL_BCAST, 300, 0, nw++, "T1", 2);
    p[8] ^= 1;
    send_p9(w, p, n);
    V9("tampered high byte dropped", recv_with_timeout(a, p, sizeof(p), 200) == -1);

    /* a replay of a wide src is dropped; the window is per wide id */
    n = pkt_make_v3(p, REL_BCAST, 300, 0, 5000, "R1", 2);
    send_p9(w, p, n);
    V9("first of the pair", got(a, "R1", HEAD + AUTH, 300));
    drain(x);
    send_p9(w, p, n);
    V9("replay dropped", recv_with_timeout(a, p, sizeof(p), 200) == -1);
    n = pkt_make_v3(p, REL_BCAST, 556, 0, 5000, "R2", 2);
    send_p9(x, p, n);
    V9("same nonce, other wide id", got(a, "R2", HEAD + AUTH, 300));
    drain(w);

    /* old frames reach everybody */
    n = pkt_make_v2(p, REL_BCAST, 2, 0, nb++, "O1", 2);
    send_p9(b, p, n);
    V9("old bcast to new", got(a, "O1", HEAD + AUTH, 300));
    V9("old bcast to wide", got(w, "O1", HEAD + AUTH, 300));
    V9("old bcast to wide 2", got(x, "O1", HEAD + AUTH, 300));

    /* no lease over v3 */
    n = pkt_make_v3(p, REL_REG, 0, 0, 7000, NULL, 0);
    int z = open_client_socket();
    send_p9(z, p, n);
    V9("no lease over v3", recv_with_timeout(z, p, sizeof(p), 200) == -1);

    /* a wide id needs the MAC too: v3 with a bad MAC does not register */
    n = pkt_make_v3(p, REL_REG, 700, 0, 7100, NULL, 0);
    p[HEAD + 8] ^= 1;
    send_p9(z, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_DATA, 1, 700, na++, "B1", 2);
    send_p9(a, p, n);
    V9("bad MAC does not register", recv_with_timeout(z, p, sizeof(p), 200) == -1);

    /* audit-107 from here: each of these was green with its code removed. */
    nw = nx = 6000;                 /* past the 5000 of the replay pair */

    /* the claim follows the last frame: an old binary, same id, takes it back */
    n = pkt_make_v2(p, REL_REG, 1, 0, na++, NULL, 0);
    send_p9(a, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_BCAST, 300, 0, nw++, "S1", 2);
    send_p9(w, p, n);
    V9("a frame without byte 10 takes it back", recv_with_timeout(a, p, sizeof(p), 200) == -1);
    drain(x);
    n = pkt_make_v2(p, REL_REG, 1, 0, na++, NULL, 0); p[10] = 3;
    send_p9(a, p, n);
    usleep(100 * 1000);

    /* 0xFFFF is "not a node" (research/n2-wire16.md 8) */
    n = pkt_make_v3(p, REL_REG, 0xFFFF, 0, 7200, NULL, 0);
    send_p9(z, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_DATA, 1, 0xFFFF, na++, "F1", 2);
    send_p9(a, p, n);
    V9("0xFFFF is not a node", recv_with_timeout(z, p, sizeof(p), 200) == -1);

    /* a wide route over TCP dies with the connection: the fd's next owner gets nothing */
    {
        int t1 = tcp_p9(), t2;
        unsigned char rx[1500];
        TcpReasm rr;
        tcp_reasm_init(&rr);
        n = pkt_make_v3(p, REL_REG, 5000, 0, 1, NULL, 0);
        tcp_send_framed_test(t1, p, n);
        usleep(100 * 1000);
        close(t1);
        usleep(200 * 1000);
        t2 = tcp_p9();
        n = pkt_make_v2(p, REL_REG, 3, 0, 8000, NULL, 0); p[10] = 3;
        tcp_send_framed_test(t2, p, n);
        usleep(100 * 1000);
        n = pkt_make_v3(p, REL_DATA, 1, 5000, na++, "T2", 2);
        send_p9(a, p, n);
        V9("a closed wide route is gone", tcp_recv_framed_test(t2, &rr, rx, sizeof(rx), 300) <= 0);
        close(t2);
    }

    /* a frame to an id nobody holds takes no slot */
    for (int i = 0; i < 768; i++) {
        n = pkt_make_v3(p, REL_DATA, 1, 10000 + (unsigned)i, na++, "U", 1);
        send_p9(a, p, n);
        if (i % 32 == 31) usleep(2000);
    }
    usleep(200 * 1000);
    n = pkt_make_v3(p, REL_REG, 3000, 0, 1, NULL, 0);
    send_p9(z, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_DATA, 1, 3000, na++, "C1", 2);
    send_p9(a, p, n);
    V9("a frame to nobody takes no slot", got(z, "C1", HEAD + AUTH, 300));

    /* the table of wide ids ends at 768: 300, 556, 5000, 3000 and 764 more */
    for (int i = 0; i < 764; i++) {
        n = pkt_make_v3(p, REL_REG, 20000 + (unsigned)i, 0, 1, NULL, 0);
        send_p9(z, p, n);
        if (i % 32 == 31) usleep(2000);
    }
    usleep(200 * 1000);
    int y = open_client_socket();
    n = pkt_make_v3(p, REL_REG, 40000, 0, 1, NULL, 0);
    send_p9(y, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_DATA, 1, 40000, na++, "M1", 2);
    send_p9(a, p, n);
    V9("the 769th wide id gets no slot", recv_with_timeout(y, p, sizeof(p), 200) == -1);
    n = pkt_make_v3(p, REL_BCAST, 556, 0, nx++, "M2", 2);
    send_p9(x, p, n);
    V9("a full table still works", got(a, "M2", HEAD + AUTH, 300));
    close(y);

    close(a); close(b); close(w); close(x); close(z);
    kill(rp, SIGTERM);
    waitpid(rp, NULL, 0);
    return fails;
}

/* Scenario 10 (audit-107): an evicted id goes to the next lease holder without
 * the old holder's "I read v3". */
static int test_v3_lease(void)
{
    fprintf(stderr, "\n=== scenario 10: a leased id, its next holder ===\n");
    pid_t rp = spawn_p9(PORT10, "1", NULL);
    int a = open_client_socket(), b = open_client_socket(), w = open_client_socket();
    unsigned char p[1500];
    int fails = 0, n, r;

    n = pkt_make_v2(p, REL_REG, 0, 0, 1, NULL, 0); p[10] = 3;
    send_p9(a, p, n);
    r = recv_with_timeout(a, p, sizeof(p), 500);
    int id = r >= HEAD ? p[7] : 0;
    V9("lease granted", id != 0);
    n = pkt_make_v2(p, REL_REG, (unsigned)id, 0, 2, NULL, 0); p[10] = 3;
    send_p9(a, p, n);
    usleep(2300 * 1000);                     /* past PKERNEL_RELAY_IDLE */
    n = pkt_make_v3(p, REL_REG, 300, 0, 1, NULL, 0);
    send_p9(w, p, n);                        /* any frame runs the eviction */
    usleep(100 * 1000);
    n = pkt_make_v2(p, REL_REG, 0, 0, 3, NULL, 0);
    send_p9(b, p, n);                        /* an old node: byte 10 is 0 */
    r = recv_with_timeout(b, p, sizeof(p), 500);
    V9("the next holder has the same id", r >= HEAD && p[7] == id);
    n = pkt_make_v3(p, REL_BCAST, 300, 0, 2, "L1", 2);
    send_p9(w, p, n);
    V9("the next holder gets no v3", recv_with_timeout(b, p, sizeof(p), 200) == -1);

    close(a); close(b); close(w);
    kill(rp, SIGTERM);
    waitpid(rp, NULL, 0);
    return fails;
}

/* Scenario 11 (audit-107): RELAY_DELAY_MS holds a wide destination like any other. */
static int test_v3_delay(void)
{
    fprintf(stderr, "\n=== scenario 11: the delay knob and a wide destination ===\n");
    pid_t rp = spawn_p9(PORT11, NULL, "400");
    int w = open_client_socket(), x = open_client_socket();
    unsigned char p[1500];
    int fails = 0, n;

    n = pkt_make_v3(p, REL_REG, 300, 0, 1, NULL, 0);
    send_p9(w, p, n);
    n = pkt_make_v3(p, REL_REG, 556, 0, 1, NULL, 0);
    send_p9(x, p, n);
    usleep(100 * 1000);
    n = pkt_make_v3(p, REL_BCAST, 300, 0, 2, "P1", 2);
    send_p9(w, p, n);
    V9("not before the delay", recv_with_timeout(x, p, sizeof(p), 150) == -1);
    V9("after the delay", got(x, "P1", HEAD + AUTH, 800));

    close(w); close(x);
    kill(rp, SIGTERM);
    waitpid(rp, NULL, 0);
    return fails;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    /* Spawn relay with key. Verbose stderr alongside ours. */
    pid_t relay_pid = fork();
    if (relay_pid < 0) { perror("fork relay"); return 1; }
    if (relay_pid == 0) {
        setenv("PKERNEL_RELAY_KEY", TEST_KEY_HEX, 1);
        char p[16]; snprintf(p, sizeof(p), "%d", PORT);
        execl("./relay", "./relay", "-p", p, "-v", (char *)NULL);
        perror("execl ./relay");
        _exit(127);
    }
    usleep(500 * 1000);  /* let relay bind */

    int sa = open_client_socket();
    int sb = open_client_socket();
    if (sa < 0 || sb < 0) {
        kill(relay_pid, SIGTERM); waitpid(relay_pid, NULL, 0);
        return 1;
    }

    int fails = 0;
    fails += test_happy(sa, sb);
    drain(sa); drain(sb);
    fails += test_bad_hmac(sa, sb);
    drain(sa); drain(sb);
    fails += test_replay(sa, sb);
    drain(sa); drain(sb);
    fails += test_out_of_window(sa, sb);
    drain(sa); drain(sb);

    close(sa); close(sb);
    kill(relay_pid, SIGTERM);
    waitpid(relay_pid, NULL, 0);

    /* Scenarios 5 and 6 spawn their own relay. */
    fails += test_missing_key();
    fails += test_insecure_v1();

    /* SLICE 3 — scenario 7 (pure de-framer unit cert, no relay) and
     * scenario 8 (TCP↔UDP round-trip, spawns its own relay). */
    fails += test_deframer();
    fails += test_tcp_roundtrip();

    /* N2b — scenario 9: 16-bit ids, spawns its own relay. */
    fails += test_v3_wide();
    fails += test_v3_lease();
    fails += test_v3_delay();

    fails += test_tcp_slow_reader();
    fails += test_tcp_idle();

    fprintf(stderr, "\n[relay-test] %s (%d failure%s)\n",
            fails == 0 ? "PASS — all 13 scenarios green (6 UDP + de-framer + TCP↔UDP + v3 ×3 + slow TCP reader + idle TCP)"
                       : "FAIL",
            fails, fails == 1 ? "" : "s");
    return fails == 0 ? 0 : 1;
}
