/*
 *  arch/linux/aarch64/net_relay_tcp.c
 *
 *  connect-anywhere SLICE 3 — PLAIN-TCP relay fallback backend.
 *
 *  A sibling of net_relay.c that joins the SAME relay mesh over a TCP
 *  stream, for networks that block UDP entirely (corporate/cafe/some
 *  carriers). It speaks the IDENTICAL Phase B v2 wire (magic/ver/type/
 *  src/dst/nonce/HMAC — see docs/phase_b_relay.md) reused VERBATIM; the
 *  ONLY addition is a 2-byte big-endian length prefix per packet on the
 *  stream (relay/tcp_frame.h), because TCP has no datagram boundaries and
 *  a naive socat tunnel mis-splits concatenated frames.
 *
 *  Exposes the same 4 symbols net_dispatch.c dispatches through:
 *    net_relay_tcp_init / _send / _recv / _node_id
 *  selected by PKERNEL_RELAY_TCP=1 (net_dispatch.c). When unset, behaviour
 *  is exactly as today (UDP net_relay backend).
 *
 *  Scope of THIS slice: a single TCP relay endpoint (the first entry of
 *  PKERNEL_RELAY, or PKERNEL_RELAY_HOST/PORT, or the first PKERNEL_SEED).
 *  Multi-relay HA over TCP and the §4 happy-eyeballs ladder are later work.
 *  NO TLS, NO 443 here — that is a later sub-slice.
 *
 *  HOSTED-ONLY: never linked into a bare-metal image (crown-safe by
 *  construction). T-Kernel headers are NOT included (same rule as
 *  net_unix.c / net_relay.c); we avoid <stdint.h> so this TU coexists with
 *  the T-Kernel stdint shadow it is built under.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
/* NOT <netinet/tcp.h>: on glibc it includes <stdint.h>, which (with -Iinclude)
 * resolves to the T-Kernel stdint shadow and conflicts with the glibc int64_t
 * already pulled by <stdlib.h>. We need only two universal constants from it. */
#ifndef IPPROTO_TCP
#define IPPROTO_TCP  6
#endif
#ifndef TCP_NODELAY
#define TCP_NODELAY  1
#endif
#include <arpa/inet.h>

#include "pk_nosw.h"
#include "relay_misdeliver.h"   /* test-holes H20: a one-node frame for another node */
#include "sha256.h"      /* same canonical relay/ HMAC-SHA256 as net_relay.c */
#include "tcp_frame.h"   /* the shared [u16 len][pkt] de-framer (load-bearing) */

typedef unsigned char      u8;
typedef unsigned int       u32;
typedef unsigned long long u64;

/* errno shim (T-Kernel placeholder shadows the system one). */
extern int *__errno_location(void) __attribute__((__const__));
#define errno (*__errno_location())
extern char *strerror(int);

/* The T-Kernel build shadows <errno.h>, so the few errno constants this TU
 * needs are defined locally (asm-generic values, identical on aarch64 and
 * x86_64) — the same pattern as galaxy_posix.c (EAGAIN) / selfc_proc.c (EINTR). */
#ifndef EINTR
#define EINTR        4
#endif
#ifndef EAGAIN
#define EAGAIN       11
#endif
#ifndef EWOULDBLOCK
#define EWOULDBLOCK  EAGAIN
#endif
#ifndef EINPROGRESS
#define EINPROGRESS  115
#endif

/* N-0: stable, distinct per-install default id (arch/linux/node_id.c). */
extern int pkernel_default_node_id(void);

#define RELAY_MAGIC        0x52454C59U   /* "RELY" little-endian */
#define RELAY_VER_V1       1
#define RELAY_VER_V2       2
#define RELAY_VER_V3       3   /* v2 + high bytes of src, dst in 8, 9 (N2b), as net_relay.c */
#define HEAD_LEN           12
#define AUTH_LEN           24            /* nonce(8) + hmac16(16) */
#define HMAC_TRUNC_LEN     16
#define KEY_LEN            32
#define MAX_PAYLOAD        1380
#define MAX_PKT            (HEAD_LEN + AUTH_LEN + MAX_PAYLOAD)
#define DEFAULT_PORT       7400
#define KEEPALIVE_SEC      15            /* mirror net_relay.c (slice 1)       */
#define CONNECT_TMO_MS     3000          /* bounded TCP connect wait           */
#define ECHO_TMO_MS        30000         /* a keepalive unanswered this long: the stream is dead */
#define RETRY_MIN_MS       1000          /* reconnect back-off, doubled per failure */
#define RETRY_MAX_MS       30000

#define REL_REGISTER       1
#define REL_DATA           2
#define REL_KEEPALIVE      3
#define REL_BROADCAST      4

static int tcp_fd        = -1;
static int my_node_id    = 1;
static int wire_version  = RELAY_VER_V1;   /* upgraded to V2 if key loaded */
static u8  key[KEY_LEN];
static struct sockaddr_in relay_addr;
static time_t last_send_ts = 0;

/* connect-anywhere SLICE 4 — relay-transport auto-fallback hooks.
 * relay_contacted == 1 once the FIRST complete, authenticated framed packet is
 * popped from the stream (the relay echoing our keepalive length-framed) — a
 * bare connect() that never speaks the v2 wire does NOT count. connect_tmo_ms
 * is the bounded connect wait; the selector lowers it to RACE_CONNECT_TMO_MS
 * during the UDP/TCP race so a dead relay can't stretch the adopt window. */
static int relay_contacted = 0;
static int connect_tmo_ms  = CONNECT_TMO_MS;

/* The replay window is per node id at the relay, not per transport: one counter
 * for both links (net_relay.c). */
extern unsigned long long net_relay_nonce(void);
extern void net_relay_nonce_start(int clock);

/* G4 inbound-auth policy, as in net_relay.c */
static int relay_strict     = 0;    /* PKERNEL_RELAY_STRICT: drop v1 in */
static int v1_permit_warned = 0;

/* A lost stream is opened again from tcp_reconnect_step(), without blocking. */
static int tcp_ready    = 0;        /* the settings below are parsed and good    */
static int tcp_want     = 0;        /* this link should be up                    */
static int conn_fd      = -1;       /* connect() in progress                     */
static u64 conn_t0      = 0;        /* when it started                           */
static u64 retry_at     = 0;        /* not before this                           */
static int retry_ms     = RETRY_MIN_MS;
static u64 echo_wait_ms = 0;        /* first keepalive since the last frame came in; 0 = none */

static u64 now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000ULL + (u64)(ts.tv_nsec / 1000000L);
}

/* Low-stack logger for the task paths (see rl_append in net_relay.c): text and,
 * if e != 0, the errno number. */
static void tcp_log(const char *s, int e)
{
    static char t[192];
    size_t n = 16, l = strlen(s);
    PK_NOSW_ENTER();
    memcpy(t, "[net_relay_tcp] ", 16);
    if (l > sizeof(t) - 40) l = sizeof(t) - 40;
    memcpy(t + n, s, l); n += l;
    if (e > 0) {
        char d[12]; int k = 0;
        while (e) { d[k++] = (char)('0' + e % 10); e /= 10; }
        memcpy(t + n, " (errno ", 8); n += 8;
        while (k > 0) t[n++] = d[--k];
        t[n++] = ')';
    }
    t[n++] = '\n';
    (void)!write(2, t, n);
    PK_NOSW_LEAVE();
}

/* The stream is gone (or can no longer be trusted): close it and let
 * tcp_reconnect_step() open the next one. */
static void tcp_drop(const char *why, int e)
{
    int fd;
    PK_NOSW_ENTER();
    fd = tcp_fd;
    tcp_fd = -1;
    if (fd >= 0) {
        close(fd);
        relay_contacted = 0;
        retry_at = now_ms() + (u64)retry_ms;
        retry_ms = (retry_ms * 2 > RETRY_MAX_MS) ? RETRY_MAX_MS : retry_ms * 2;
        tcp_log(why, e);
    }
    PK_NOSW_LEAVE();
}

/* Wait until fd can be written, at most ms. The kernel's 100 Hz SIGALRM ends
 * every poll() with EINTR (SA_RESTART does not cover poll), so an interrupted
 * wait goes on until the deadline. >0 ready, 0 time is up, <0 error. */
static int wait_writable(int fd, int ms)
{
    u64 end = now_ms() + (u64)ms;
    for (;;) {
        u64 now = now_ms();
        struct pollfd p = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int r = poll(&p, 1, now < end ? (int)(end - now) : 0);
        if (r > 0) return r;
        if (r < 0 && errno != EINTR) return r;
        if (now >= end) return 0;
    }
}

/* Per-connection reassembler for the single relay stream. STATIC — never on
 * a task stack (see feedback_hosted_relay_stack_overflow). */
static TcpReasm rx_reasm;

/* Receive-side replay window, identical logic to net_relay.c (N2: ids above 255
 * take a slot of their own, the first 256 seen). */
#define RX_NODE_MAX 256
#define RX_WIDE_MAX 256
static u64 rx_nonce_max[RX_NODE_MAX + RX_WIDE_MAX];
static u64 rx_nonce_win[RX_NODE_MAX + RX_WIDE_MAX];
static u8  rx_nonce_armed[RX_NODE_MAX + RX_WIDE_MAX];
static unsigned rx_wide_id[RX_WIDE_MAX];

static int rx_replay_ok(unsigned id, u64 nonce)
{
    unsigned src = id;
    if (id >= RX_NODE_MAX) {
        int w;
        for (w = 0; w < RX_WIDE_MAX; w++) {
            if (rx_wide_id[w] == id) break;
            if (rx_wide_id[w] == 0) { rx_wide_id[w] = id; break; }
        }
        if (w == RX_WIDE_MAX) return 0;
        src = RX_NODE_MAX + (unsigned)w;
    }
    if (!rx_nonce_armed[src]) {
        rx_nonce_max[src]   = nonce;
        rx_nonce_win[src]   = 1;
        rx_nonce_armed[src] = 1;
        return 1;
    }
    if (nonce > rx_nonce_max[src]) {
        u64 shift = nonce - rx_nonce_max[src];
        rx_nonce_win[src] = (shift >= 64) ? 0 : (rx_nonce_win[src] << shift);
        rx_nonce_win[src] |= 1;
        rx_nonce_max[src]  = nonce;
        return 1;
    }
    u64 diff = rx_nonce_max[src] - nonce;
    if (diff >= 64) return 0;
    u64 bit = 1ULL << diff;
    if (rx_nonce_win[src] & bit) return 0;
    rx_nonce_win[src] |= bit;
    return 1;
}

/* --- helpers (reused VERBATIM from net_relay.c) ------------------------- */

static int hex_nibble(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_decode(const char *hex, u8 *out, size_t out_len)
{
    size_t hl = strlen(hex);
    if (hl != out_len * 2) return -1;
    for (size_t i = 0; i < out_len; i++) {
        int hi = hex_nibble((unsigned char)hex[i*2]);
        int lo = hex_nibble((unsigned char)hex[i*2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (u8)((hi << 4) | lo);
    }
    return 0;
}

static void store_u64_le(u8 *p, u64 v)
{
    for (int i = 0; i < 8; i++) p[i] = (u8)((v >> (i * 8)) & 0xff);
}

static u64 load_u64_le(const u8 *p)
{
    u64 v = 0;
    for (int i = 0; i < 8; i++) v |= (u64)p[i] << (i * 8);
    return v;
}

static int ct_eq(const u8 *a, const u8 *b, int n)
{
    u8 d = 0;
    for (int i = 0; i < n; i++) d |= (u8)(a[i] ^ b[i]);
    return d == 0;
}

/* HMAC-SHA256 over (ver, type, src, dst, nonce, payload), truncated to 16 B.
 * Byte-identical to net_relay.c / relay.c so a TCP node and a UDP node share
 * one authenticated wire through the relay. */
static void compute_mac(unsigned version, unsigned type, unsigned src,
                        unsigned dst, u64 nonce,
                        const void *payload, int plen,
                        u8 out[HMAC_TRUNC_LEN])
{
    u8 preamble[14];
    size_t preamble_len = 12;
    preamble[0] = (u8)version;
    preamble[1] = (u8)type;
    preamble[2] = (u8)src;
    preamble[3] = (u8)dst;
    store_u64_le(preamble + 4, nonce);
    if (version == RELAY_VER_V3) {           /* N2: the high bytes, under the MAC */
        preamble[12] = (u8)(src >> 8);
        preamble[13] = (u8)(dst >> 8);
        preamble_len = 14;
    }

    u8 k[SHA256_BLOCK_SIZE];
    u8 ipad[SHA256_BLOCK_SIZE], opad[SHA256_BLOCK_SIZE];
    u8 inner[SHA256_DIGEST_SIZE], outer[SHA256_DIGEST_SIZE];
    memcpy(k, key, KEY_LEN);
    memset(k + KEY_LEN, 0, SHA256_BLOCK_SIZE - KEY_LEN);
    for (int i = 0; i < SHA256_BLOCK_SIZE; i++) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, ipad, SHA256_BLOCK_SIZE);
    sha256_update(&c, preamble, preamble_len);
    if (plen > 0) sha256_update(&c, payload, (size_t)plen);
    sha256_final(&c, inner);
    sha256_init(&c);
    sha256_update(&c, opad, SHA256_BLOCK_SIZE);
    sha256_update(&c, inner, SHA256_DIGEST_SIZE);
    sha256_final(&c, outer);
    memcpy(out, outer, HMAC_TRUNC_LEN);
}

/* Build a v1/v2 packet into buf. Returns total length (the v2 packet body,
 * WITHOUT the TCP length prefix — the prefix is added at write time). */
static int build_packet(unsigned char *buf,
                        unsigned type, unsigned src, unsigned dst,
                        const void *payload, int plen)
{
    if (plen < 0) plen = 0;
    if (plen > MAX_PAYLOAD) plen = MAX_PAYLOAD;

    /* N2 ("まだ" 6): the same rule as net_relay.c's build_packet. v3 only for an
     * id v2 cannot carry, never without the key; a v1/v2 frame says "I read v3"
     * in byte 10 (outside the v2 MAC), or the relay never forwards a wide frame
     * here. -DN2_NC_TCP_NO_READS_V3: byte 10 stays 0 (the old TCP frame). */
    int wide = (src > 254 || dst > 255);
    if (wide && wire_version == RELAY_VER_V1) return 0;

    buf[0] = (u8)(RELAY_MAGIC      & 0xff);
    buf[1] = (u8)((RELAY_MAGIC>>8) & 0xff);
    buf[2] = (u8)((RELAY_MAGIC>>16)& 0xff);
    buf[3] = (u8)((RELAY_MAGIC>>24)& 0xff);
    buf[4] = wide ? (u8)RELAY_VER_V3 : (u8)wire_version;
    buf[5] = (u8)type;
    buf[6] = (u8)src;
    buf[7] = (u8)dst;
    buf[8] = wide ? (u8)(src >> 8) : 0;
    buf[9] = wide ? (u8)(dst >> 8) : 0;
#ifndef N2_NC_TCP_NO_READS_V3
    buf[10] = wide ? 0 : RELAY_VER_V3;
#else
    buf[10] = 0;
#endif
    buf[11] = 0;

    if (wire_version == RELAY_VER_V1) {
        if (payload && plen > 0) memcpy(buf + HEAD_LEN, payload, (size_t)plen);
        return HEAD_LEN + plen;
    }
    u64 nonce = net_relay_nonce();
    store_u64_le(buf + HEAD_LEN, nonce);
    compute_mac(wide ? RELAY_VER_V3 : RELAY_VER_V2, type, src, dst, nonce, payload, plen,
                buf + HEAD_LEN + 8);
    if (payload && plen > 0) {
        memcpy(buf + HEAD_LEN + AUTH_LEN, payload, (size_t)plen);
    }
    return HEAD_LEN + AUTH_LEN + plen;
}

/* Resolve a NUMERIC-ONLY host:port into *out (same crash-safe contract as
 * net_relay.c's resolve_relay — no in-task getaddrinfo). 0 on success. */
static int resolve_numeric(const char *host, int port, struct sockaddr_in *out)
{
    memset(out, 0, sizeof(*out));
    out->sin_family = AF_INET;
    out->sin_port   = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &out->sin_addr) == 1) return 0;
    dprintf(2, "[net_relay_tcp] unresolvable host '%s' (numeric IP required) "
               "— skipping\n", host);
    return -1;
}

/* Pick the relay endpoint: first entry of PKERNEL_RELAY / PKERNEL_SEED, else
 * PKERNEL_RELAY_HOST[:PKERNEL_RELAY_PORT]. Returns 0 on success. */
static int pick_endpoint(struct sockaddr_in *out)
{
    const char *list = getenv("PKERNEL_RELAY");
    const char *seed = getenv("PKERNEL_SEED");
    const char *host = getenv("PKERNEL_RELAY_HOST");
    const char *port_s = getenv("PKERNEL_RELAY_PORT");

    const char *spec = NULL;
    if (seed && *seed)      spec = seed;
    else if (list && *list) spec = list;

    if (spec) {
        char work[256];
        size_t sl = strlen(spec);
        if (sl == 0 || sl >= sizeof(work)) return -1;
        memcpy(work, spec, sl + 1);
        /* first comma-separated entry only (single TCP endpoint this slice) */
        char *comma = strchr(work, ',');
        if (comma) *comma = '\0';
        char *tok = work;
        while (*tok == ' ') tok++;
        int port = DEFAULT_PORT;
        char *colon = strrchr(tok, ':');
        if (colon) {
            *colon = '\0';
            port = atoi(colon + 1);
            if (port <= 0 || port > 65535) port = DEFAULT_PORT;
        }
        if (!*tok) return -1;
        return resolve_numeric(tok, port, out);
    }
    if (host && *host) {
        int port = port_s ? atoi(port_s) : DEFAULT_PORT;
        if (port <= 0 || port > 65535) port = DEFAULT_PORT;
        return resolve_numeric(host, port, out);
    }
    dprintf(2, "[net_relay_tcp] no PKERNEL_RELAY/SEED/HOST set\n");
    return -1;
}

/* Write all `len` bytes of buf to the (non-blocking) TCP socket, flushing
 * partial writes with a bounded POLLOUT wait. Returns 0 on success, -1 on a
 * hard error / disconnect. */
static int write_all(const unsigned char *buf, int len)
{
    int off = 0;
    while (off < len) {
        ssize_t w = send(tcp_fd, buf + off, (size_t)(len - off), MSG_NOSIGNAL);
        if (w > 0) { off += (int)w; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_writable(tcp_fd, 1000) <= 0) return -1;
            continue;
        }
        if (w < 0 && errno == EINTR) continue;
        return -1;   /* EPIPE / ECONNRESET / etc. */
    }
    return 0;
}

/* Frame one v2 packet ([u16 len][pkt]) and write it. */
static void send_framed(const unsigned char *pkt, int pktlen)
{
    if (tcp_fd < 0 || pktlen <= 0) return;   /* 0: build_packet made no frame */
    static unsigned char out[TCP_FRAME_LENPFX + MAX_PKT];
    int total = tcp_frame_encode(out, pkt, pktlen);
    if (total < 0) return;
    if (write_all(out, total) < 0)
        tcp_drop("stream write failed — closing", errno);
}

/* pk_nosw.h: the three senders below fill a static buf, take the shared
 * next_nonce and write one frame to the shared stream through send_framed's
 * static out; a switch in the middle could interleave two frames' bytes on
 * the stream, which the relay's de-framer cannot recover from */
static void send_register(void)
{
    PK_NOSW_ENTER();
    static unsigned char buf[MAX_PKT];
    int n = build_packet(buf, REL_REGISTER, (unsigned)my_node_id, 0, NULL, 0);
    send_framed(buf, n);
    last_send_ts = time(NULL);
    PK_NOSW_LEAVE();
}

static void send_keepalive(void)
{
    PK_NOSW_ENTER();
    static unsigned char buf[MAX_PKT];
    int n = build_packet(buf, REL_KEEPALIVE, (unsigned)my_node_id, 0, NULL, 0);
    send_framed(buf, n);
    last_send_ts = time(NULL);
    if (echo_wait_ms == 0) echo_wait_ms = now_ms();   /* the relay echoes it */
    PK_NOSW_LEAVE();
}

/* Hold the TCP/proxy/NAT stream state open with a steady keepalive frame,
 * the TCP analogue of slice 1's UDP heartbeat. Cheap; runs off send/recv. */
static void tcp_tick(void)
{
    if (tcp_fd < 0) return;
    if (time(NULL) - last_send_ts >= KEEPALIVE_SEC) send_keepalive();
}

/* --- public API --------------------------------------------------------- */

/* Read the settings (no socket). After it returned > 0, net_relay_tcp_open()
 * can bring the link up at any time. */
int net_relay_tcp_prepare(void)
{
    const char *env_id  = getenv("PKERNEL_NODE_ID");
    const char *env_key = getenv("PKERNEL_RELAY_KEY");
    int by_clock = 0;

    tcp_ready = 0;

    if (env_id) my_node_id = atoi(env_id);
    else {   /* N2c stage 3: the same wide id as net_relay.c (node_ident.c) */
        extern int pk_node_wide_id(void);
        my_node_id = pk_node_wide_id();
#ifndef N2C_NC_NONCE_COUNT
        by_clock = (my_node_id != 0);
#endif
        if (!my_node_id) my_node_id = pkernel_default_node_id();
    }
    /* N2 ("まだ" 6): a wide id speaks v3 here too, as on UDP, but a v3 frame
     * needs the MAC: without the key a wide id is refused (it must not turn
     * into node 1 and take node 1's place in the relay's table). An old relay
     * refuses a wide id itself (v3 is unknown there), as on UDP. */
    int wide_id = (my_node_id > 256 && my_node_id <= 65534);
#ifdef N2_NC_TCP_WIDE_REFUSE
    if (wide_id) {                       /* falsifier: the old rule (no v3 on TCP) */
        dprintf(2, "[net_relay_tcp] PKERNEL_NODE_ID=%d is a wide id: not on TCP\n",
                my_node_id);
        return -1;
    }
#endif
    if (wide_id && !(env_key && *env_key)) {
        dprintf(2, "[net_relay_tcp] PKERNEL_NODE_ID=%d is a wide id: not on TCP "
                   "without PKERNEL_RELAY_KEY (v3 needs the MAC)\n", my_node_id);
        return -1;
    }
    if (wide_id) {
        dprintf(2, "[net_relay_tcp] PKERNEL_NODE_ID=%d is a wide id: v3 on TCP\n",
                my_node_id);
    } else if (my_node_id < 1 || my_node_id > 255) {
        dprintf(2, "[net_relay_tcp] PKERNEL_NODE_ID=%d out of range (1..255) "
                   "— defaulting to 1\n", my_node_id);
        my_node_id = 1;
    }

    if (env_key && *env_key) {
        if (hex_decode(env_key, key, KEY_LEN) < 0) {
            dprintf(2, "[net_relay_tcp] PKERNEL_RELAY_KEY must be %d hex chars\n",
                    KEY_LEN * 2);
            return -1;
        }
        wire_version = RELAY_VER_V2;
    } else {
        wire_version = RELAY_VER_V1;
        dprintf(2, "[net_relay_tcp] WARNING: no PKERNEL_RELAY_KEY — using v1 "
                   "wire (relay must run with --insecure)\n");
    }

    {
        const char *env_strict = getenv("PKERNEL_RELAY_STRICT");
        relay_strict = (env_strict && *env_strict && env_strict[0] != '0');
    }

    if (pick_endpoint(&relay_addr) < 0) return -1;
    net_relay_nonce_start(by_clock);
    tcp_ready = 1;
    return my_node_id;
}

/* A new non-blocking socket with connect() under way (or done, on loopback).
 * -1 = failed at once, errno says why. */
static int connect_start(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    /* TCP_NODELAY: our frames are small and latency-sensitive. */
    { int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)); }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&relay_addr, sizeof(relay_addr)) < 0 &&
        errno != EINPROGRESS) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

/* connect() on fd has ended: 0 = connected, else the errno. */
static int connect_result(int fd)
{
    int soerr = 0; socklen_t sl = sizeof(soerr);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) < 0) return errno;
    return soerr;
}

static void stream_begin(int fd)
{
    tcp_reasm_init(&rx_reasm);
    relay_contacted = 0;
    echo_wait_ms    = 0;
    tcp_fd          = fd;
    send_register();
}

/* While the link should be up but is not: start a connect, or look whether the
 * one under way has ended. Never blocks; called from recv and from the
 * heartbeat's probe, so it is one no-switch region. */
static void tcp_reconnect_step(void)
{
    if (tcp_fd >= 0 || !tcp_want) return;
    PK_NOSW_ENTER();
    if (tcp_fd < 0 && tcp_want) {
        u64 now = now_ms();
        int failed = 0;
        if (conn_fd < 0) {
            if (now >= retry_at) {
                conn_fd = connect_start();
                conn_t0 = now;
                failed  = (conn_fd < 0);
            }
        } else {
            struct pollfd p = { .fd = conn_fd, .events = POLLOUT, .revents = 0 };
            if (poll(&p, 1, 0) > 0) {
                int fd = conn_fd;
                conn_fd = -1;
                if (connect_result(fd) == 0) {
                    tcp_log("connected to the relay again", 0);
                    stream_begin(fd);
                    send_keepalive();        /* its echo is the contact */
                } else {
                    close(fd);
                    failed = 1;
                }
            } else if (now - conn_t0 >= CONNECT_TMO_MS) {
                close(conn_fd);
                conn_fd = -1;
                failed = 1;
            }
        }
        if (failed) {
            retry_at = now + (u64)retry_ms;
            retry_ms = (retry_ms * 2 > RETRY_MAX_MS) ? RETRY_MAX_MS : retry_ms * 2;
        }
    }
    PK_NOSW_LEAVE();
}

int net_relay_tcp_init(void)
{
    if (net_relay_tcp_prepare() < 0) return -1;

    /* Non-blocking connect with a bounded POLLOUT wait so a dead relay never
     * hangs the task indefinitely. */
    int fd = connect_start();
    if (fd < 0) {
        dprintf(2, "[net_relay_tcp] connect: %s\n", strerror(errno));
        return -1;
    }
    if (wait_writable(fd, connect_tmo_ms) <= 0) {
        dprintf(2, "[net_relay_tcp] connect timed out\n");
        close(fd); return -1;
    }
    int soerr = connect_result(fd);
    if (soerr != 0) {
        dprintf(2, "[net_relay_tcp] connect failed: %s\n", strerror(soerr));
        close(fd); return -1;
    }

    {
        char ipbuf[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &relay_addr.sin_addr, ipbuf, sizeof(ipbuf));
        dprintf(2, "[net_relay_tcp] node %d -> %s:%d (TCP, wire v%d)\n",
                my_node_id, ipbuf, (int)ntohs(relay_addr.sin_port),
                wire_version);
    }

    tcp_want = 1;
    retry_ms = RETRY_MIN_MS;
    stream_begin(fd);
    return my_node_id;
}

/* N1: one node's MAC -> REL_DATA dst=N, else REL_BROADCAST. The same rule
 * as relay_frame_dst in net_relay.c (read the comment there). */
static int tcp_frame_dst(const unsigned char *f, int len)
{
    const char *e = getenv("PKERNEL_RELAY_UNICAST");
    if (e && e[0] == '0') return 0;
    if (len < 6) return 0;
    if (f[0] != 0x52 || f[1] != 0x54 || f[2] != 0x00 || f[3] != 0x00)
        return 0;
#ifndef N2_NC_TCP_DST_LOW_BYTE
    int dst = (f[4] << 8) | f[5];   /* N2: 300 is 52:54:00:00:01:2c, as net_relay.c */
#else
    int dst = f[5];                 /* H20 negative: the high byte left out ([n2-tcp] T5 red) */
#endif
    if (dst == 0 || dst == my_node_id) return 0;
    return dst;
}

int net_relay_tcp_send(const void *frame, int len)
{
    if (tcp_fd < 0 || len <= 0 || len > MAX_PAYLOAD) return -1;
    tcp_tick();
    static unsigned char buf[MAX_PKT];
    int dst = tcp_frame_dst((const unsigned char *)frame, len);
    PK_NOSW_ENTER();                         /* see send_register */
    int n = build_packet(buf, dst ? REL_DATA : REL_BROADCAST, (unsigned)my_node_id,
                         (unsigned)dst, frame, len);
    send_framed(buf, n);
    PK_NOSW_LEAVE();
    return len;
}

int net_relay_tcp_recv(void *out, int maxlen)
{
    if (tcp_fd < 0) { tcp_reconnect_step(); return 0; }
    tcp_tick();

    static unsigned char pkt[MAX_PKT];
    static unsigned char chunk[2048];

    for (;;) {
        /* 1. Try to pop a complete frame already buffered. */
        int flen = tcp_reasm_next(&rx_reasm, pkt, (int)sizeof(pkt));
        if (flen < 0) {
            /* Framed length exceeds our packet buffer — corrupt/hostile peer.
             * Drop the stream rather than desync forever. */
            tcp_drop("oversized frame — closing stream", 0);
            return 0;
        }
        if (flen == 0) {
            /* 2. Need more bytes: non-blocking read of the next chunk. */
            ssize_t n = recv(tcp_fd, chunk, sizeof(chunk), MSG_DONTWAIT);
            if (n == 0) {                       /* peer closed the stream */
                tcp_drop("relay closed stream", 0);
                return 0;
            }
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    /* Everything read and still no echo: the path died without
                     * a FIN (NAT drop, network change). */
                    if (echo_wait_ms != 0 && now_ms() - echo_wait_ms >= ECHO_TMO_MS)
                        tcp_drop("no answer from the relay — closing stream", 0);
                    return 0;
                }
                if (errno == EINTR) continue;
                tcp_drop("recv failed — closing", errno);
                return 0;
            }
            tcp_reasm_push(&rx_reasm, chunk, (int)n);
            continue;   /* loop back and try to pop a frame */
        }

        /* 3. We have one complete v2 packet in pkt[0..flen). Parse it the
         *    same way net_relay_recv does. */
        if (flen < HEAD_LEN) continue;
        if (pkt[0] != (u8)(RELAY_MAGIC      & 0xff) ||
            pkt[1] != (u8)((RELAY_MAGIC>>8) & 0xff) ||
            pkt[2] != (u8)((RELAY_MAGIC>>16)& 0xff) ||
            pkt[3] != (u8)((RELAY_MAGIC>>24)& 0xff)) continue;

        unsigned ver  = pkt[4];
        unsigned type = pkt[5];
        int hdr = (ver == RELAY_VER_V2 || ver == RELAY_VER_V3) ? (HEAD_LEN + AUTH_LEN) : HEAD_LEN;
        if (flen < hdr) continue;
        if (ver == RELAY_VER_V3 && wire_version != RELAY_VER_V2) continue;   /* no key, no check */
        unsigned rx_src = pkt[6], rx_dst = pkt[7];
        if (ver == RELAY_VER_V3) {                   /* N2: the high bytes */
            rx_src |= (unsigned)pkt[8] << 8;
            rx_dst |= (unsigned)pkt[9] << 8;
        }

        u64 rx_nonce = 0;
        int rx_have_nonce = 0;

        if (wire_version == RELAY_VER_V2 && (ver == RELAY_VER_V2 || ver == RELAY_VER_V3)) {
            u64 nonce = load_u64_le(pkt + HEAD_LEN);
            int plen  = flen - hdr;
            u8 want[HMAC_TRUNC_LEN];
            compute_mac(ver, pkt[5], rx_src, rx_dst, nonce,
                        pkt + hdr, plen, want);
            if (!ct_eq(want, pkt + HEAD_LEN + 8, HMAC_TRUNC_LEN)) continue;
            rx_nonce = nonce;
            rx_have_nonce = 1;
        } else if (wire_version == RELAY_VER_V2) {
            /* v1 frame while we hold a key: unauthenticated (as net_relay.c) */
            if (relay_strict) continue;
            if (!v1_permit_warned) {
                v1_permit_warned = 1;
                tcp_log("WARNING: permissive mode accepted an unauthenticated v1 "
                        "frame (set PKERNEL_RELAY_STRICT=1 to drop)", 0);
            }
        }

        /* SLICE 4: the FIRST complete, authenticated framed packet popped off
         * the stream (the relay echoing our keepalive length-framed) IS "TCP
         * contact". Set it HERE — before the control-frame filter below — so a
         * keepalive echo (a control frame, which continues past the next line)
         * still counts: a quiet mesh that only echoes keepalives must still be
         * able to adopt TCP. A bare connect() never reaches this point. */
        relay_contacted = 1;
        echo_wait_ms    = 0;
        retry_ms        = RETRY_MIN_MS;

        /* Control frames (keepalive echoes, stray REGISTERs) never carry data
         * and must not consume a data nonce slot. */
        if (type != REL_DATA && type != REL_BROADCAST) continue;

        if (rx_have_nonce && !rx_replay_ok(rx_src, rx_nonce)) continue;

        int payload_len = flen - hdr;
        if (payload_len > maxlen) payload_len = maxlen;
        if (payload_len > 0) memcpy(out, pkt + hdr, (size_t)payload_len);
        if (type == REL_DATA)                    /* H20: observation only */
            relay_note_misdelivered("net_relay_tcp", my_node_id, pkt + hdr, flen - hdr);
        return payload_len;
    }
}

int net_relay_tcp_node_id(void) { return my_node_id; }

/* connect-anywhere SLICE 4 — hosted auto-fallback selector hooks (TCP rung).
 *
 * net_relay_tcp_contacted()      : 1 once the stream has delivered its first
 *                                  authenticated framed packet (relay_contacted).
 * net_relay_tcp_open()           : bring the link up from the background (no
 *                                  blocking connect); needs _prepare() once.
 * net_relay_tcp_probe()          : FORCE one keepalive frame NOW so the relay
 *                                  echoes it length-framed and the next
 *                                  net_relay_tcp_recv() pops it -> contact.
 * net_relay_tcp_reregister()     : re-send a REGISTER so the relay's
 *                                  {node->peer} entry + via_tcp settle on TCP.
 * net_relay_tcp_close()          : tear down the stream (the LOSER on a UDP
 *                                  adopt) and clear contact; no-op if closed.
 * net_relay_tcp_set_connect_tmo(): lower the bounded connect wait for the race
 *                                  (RACE_CONNECT_TMO_MS); ignored if ms<=0. */
int  net_relay_tcp_contacted(void) { return relay_contacted; }
void net_relay_tcp_open(void)
{
    if (!tcp_ready) return;
    retry_at = 0;
    retry_ms = RETRY_MIN_MS;
    tcp_want = 1;
    tcp_reconnect_step();
}
void net_relay_tcp_probe(void)
{
    if (tcp_fd >= 0) send_keepalive();
    else             tcp_reconnect_step();
}
void net_relay_tcp_reregister(void) { if (tcp_fd >= 0) send_register(); }
void net_relay_tcp_close(void)
{
    PK_NOSW_ENTER();
    int a = tcp_fd, b = conn_fd;
    tcp_want = 0;
    tcp_fd = conn_fd = -1;
    if (a >= 0) close(a);
    if (b >= 0) close(b);
    relay_contacted = 0;
    PK_NOSW_LEAVE();
}
void net_relay_tcp_set_connect_tmo(int ms) { if (ms > 0) connect_tmo_ms = ms; }
