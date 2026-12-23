/*
 * relay_xport_test.c — [relay-xport]: the relay-UDP / relay-TCP pair behind
 * net_dispatch.c, against a relay of our own in this process. The three real
 * files (net_dispatch.c, net_relay.c, net_relay_tcp.c) are compiled as they are
 * and linked here (run_relay_xport.sh); clock_gettime, time and nanosleep are
 * wrapped, so minutes of the 5 s heartbeat pass in milliseconds.
 *
 * The relay does what relay.c does and what matters here: one replay window per
 * node id over both transports, the route of a node = the link its last
 * accepted frame came on, keepalives echoed on that link. Every second the node
 * sends one frame, and one frame from node 9 goes to the node's route.
 *
 *   X1  connect() that takes 1 s, under a 100 Hz SIGALRM
 *   X2  a full send buffer for 300 ms, under a 100 Hz SIGALRM
 *   X3  UDP goes out but no answer comes back: TCP is adopted and works, and
 *       the UDP probes of the next minutes do not shut it out
 *   X4  one single UDP answer does not end a working TCP link
 *   X5  steady UDP is taken back after 20 s; when it dies, TCP again
 *   X6  the relay closes the stream (restart): the node comes back (auto)
 *   X7  the same with PKERNEL_RELAY_TCP=1
 *   X8  no relay at boot, later only TCP answers
 *   X9  no usable relay address: the loopback with the node's own id
 *   X10 PKERNEL_RELAY_STRICT=1 drops a v1 frame from the stream
 *   X11 contact and NAT mapping expire when the relay goes silent
 *   X12 the stream dies without a FIN: a new one is opened
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "sha256.h"
#include "tcp_frame.h"

typedef unsigned long long u64;

/* --- the code under test ------------------------------------------------- */
int  arch_linux_net_init(void);
int  arch_linux_net_send(const void *f, int len);
int  arch_linux_net_recv(void *b, int max);
int  arch_linux_net_node_id(void);
void net_xport_reeval(void);
void net_relay_heartbeat(void);
void net_relay_reflexive_probe(void);
int  net_relay_reflexive_count(void);
int  net_relay_contacted(void);
int  net_relay_tcp_init(void);
int  net_relay_tcp_send(const void *f, int len);

/* what it takes from the rest of the hosted build */
unsigned int net_my_ip;
int pkernel_default_node_id(void) { return 3; }
int pk_node_wide_id(void) { return 0; }
int net_unix_init(void) { return atoi(getenv("PKERNEL_NODE_ID")); }
int net_unix_send(const void *f, int n) { (void)f; return n; }
int net_unix_recv(void *b, int n) { (void)b; (void)n; return 0; }
int net_unix_node_id(void) { return net_unix_init(); }
int net_lan_init(void) { return -1; }
int net_lan_send(const void *f, int n) { (void)f; (void)n; return -1; }
int net_lan_recv(void *b, int n) { (void)b; (void)n; return 0; }
int net_lan_node_id(void) { return 0; }

/* --- the clock ----------------------------------------------------------- */
static int  real_clock;
static long fake_ms;
int __real_clock_gettime(clockid_t c, struct timespec *t);
int __wrap_clock_gettime(clockid_t c, struct timespec *t)
{
    if (real_clock) return __real_clock_gettime(c, t);
    long ms = fake_ms + (c == CLOCK_REALTIME ? 1700000000000L : 5000000L);
    t->tv_sec = ms / 1000; t->tv_nsec = (ms % 1000) * 1000000L;
    return 0;
}
time_t __wrap_time(time_t *p)
{
    struct timespec t;
    __wrap_clock_gettime(CLOCK_REALTIME, &t);
    if (p) *p = t.tv_sec;
    return t.tv_sec;
}
static void relay_step(void);
int __wrap_nanosleep(const struct timespec *t, struct timespec *r)
{
    (void)r;
    fake_ms += t->tv_sec * 1000 + t->tv_nsec / 1000000;
    relay_step();
    return 0;
}

/* --- the relay ----------------------------------------------------------- */
static const char KEY_HEX[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static unsigned char KEY[32];
static int port, us = -1, ls = -1, ts = -1;
static int udp_in = 1, udp_reply = 1, tcp_reply = 1;   /* the network */
static struct sockaddr_in upeer;
static TcpReasm rr;
static u64 win_max, win_bits, peer_nonce = 1;
static int armed, route;                               /* 0 none, 3 UDP, 4 TCP */
static int n_replay, n_from_udp, n_from_tcp, n_accepts;

static int fresh(u64 n)
{
    if (!armed) { armed = 1; win_max = n; win_bits = 1; return 1; }
    if (n > win_max) {
        u64 s = n - win_max;
        win_bits = (s >= 64 ? 0 : win_bits << s) | 1; win_max = n; return 1;
    }
    u64 d = win_max - n;
    if (d >= 64 || (win_bits >> d & 1)) return 0;
    win_bits |= 1ULL << d;
    return 1;
}
static void out(const unsigned char *p, int n)
{
    if (route == 3 && udp_reply)
        sendto(us, p, (size_t)n, 0, (struct sockaddr *)&upeer, sizeof(upeer));
    if (route == 4 && ts >= 0 && tcp_reply) {
        unsigned char f[2048];
        int t = tcp_frame_encode(f, p, n);
        if (send(ts, f, (size_t)t, MSG_NOSIGNAL) != t) { close(ts); ts = -1; }
    }
}
static void take(unsigned char *p, int n, int link)
{
    u64 nonce = 0;
    if (n < 36) return;
    for (int i = 0; i < 8; i++) nonce |= (u64)p[12 + i] << (8 * i);
    if (!fresh(nonce)) { n_replay++; return; }
    route = link;
    if (p[5] == 3) {                                   /* keepalive: echo */
        if (link == 3 && n >= 40 && memcmp(p + 36, "REF1", 4) == 0) {
            memcpy(p + n, &upeer.sin_addr.s_addr, 4);
            memcpy(p + n + 4, &upeer.sin_port, 2);
            n += 6;
        }
        out(p, n);
    } else if (p[5] != 1) {
        if (link == 3) n_from_udp++; else n_from_tcp++;
    }
}
static void relay_step(void)
{
    static unsigned char b[4096], p[2048];
    socklen_t l = sizeof(upeer);
    struct sockaddr_in from;
    ssize_t n;
    if (real_clock) return;
    while ((n = recvfrom(us, b, 1500, MSG_DONTWAIT, (struct sockaddr *)&from, &l)) > 0) {
        if (udp_in) { upeer = from; take(b, (int)n, 3); }
        l = sizeof(upeer);
    }
    if (ls >= 0) {
        int c;
        while ((c = accept(ls, NULL, NULL)) >= 0) {
            if (ts >= 0) close(ts);
            ts = c; tcp_reasm_init(&rr); n_accepts++;
        }
    }
    while (ts >= 0 && (n = recv(ts, b, 2048, MSG_DONTWAIT)) >= 0) {
        if (n == 0) { close(ts); ts = -1; break; }
        tcp_reasm_push(&rr, b, (int)n);
        int k;
        while ((k = tcp_reasm_next(&rr, p, sizeof(p))) > 0) take(p, k, 4);
    }
}
static void tcp_listen(int backlog)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((unsigned short)port) };
    int one = 1;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, backlog)) { perror("listen"); exit(2); }
    fcntl(ls, F_SETFL, O_NONBLOCK);
}
static void relay_up(int tcp)
{
    struct sockaddr_in a = { .sin_family = AF_INET };
    socklen_t l = sizeof(a);
    char s[32];
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    us = socket(AF_INET, SOCK_DGRAM, 0);
    if (bind(us, (struct sockaddr *)&a, sizeof(a))) { perror("bind"); exit(2); }
    getsockname(us, (struct sockaddr *)&a, &l);
    port = ntohs(a.sin_port);
    if (tcp) tcp_listen(8);
    for (int i = 0; i < 32; i++) { unsigned v; sscanf(KEY_HEX + 2 * i, "%2x", &v); KEY[i] = (unsigned char)v; }
    snprintf(s, sizeof(s), "127.0.0.1:%d", port);
    setenv("PKERNEL_RELAY", s, 1);
    setenv("PKERNEL_RELAY_KEY", KEY_HEX, 1);
    setenv("PKERNEL_NODE_ID", "5", 1);
}

/* a frame of node 9 for the node: ver 2 with its MAC, or a bare v1 */
static int from9(unsigned char *p, int ver)
{
    static const unsigned char h[12] = { 0x59, 0x4c, 0x45, 0x52, 0, 4, 9, 0 };
    unsigned char m[12 + 8], d[32];
    int n = 12;
    memcpy(p, h, 12); p[4] = (unsigned char)ver;
    if (ver == 2) {
        m[0] = 2; m[1] = 4; m[2] = 9; m[3] = 0;
        for (int i = 0; i < 8; i++) p[12 + i] = m[4 + i] = (unsigned char)(peer_nonce >> (8 * i));
        peer_nonce++;
        memcpy(m + 12, "FRAMEOF9", 8);
        hmac_sha256(KEY, 32, m, sizeof(m), d, 32);
        memcpy(p + 20, d, 16);
        n = 36;
    }
    memcpy(p + n, "FRAMEOF9", 8);
    return n + 8;
}

/* --- the node's life ----------------------------------------------------- */
static int got9, sent9;
static long life_ms;
static void live(int secs)
{
    static const unsigned char f[60] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
    unsigned char b[2048];
    for (int i = 0; i < secs * 10; i++) {
        life_ms += 100; fake_ms += 100;
        if (life_ms % 5000 == 0) {                     /* net_heartbeat_task */
            net_relay_heartbeat(); net_xport_reeval(); net_relay_reflexive_probe();
        }
        if (life_ms % 1000 == 300) arch_linux_net_send(f, 60);
        relay_step();
        if (life_ms % 1000 == 600) { sent9++; out(b, from9(b, 2)); }
        while (arch_linux_net_recv(b, sizeof(b)) > 0) got9++;
        relay_step();
    }
}
static void count0(void) { n_replay = n_from_udp = n_from_tcp = got9 = sent9 = 0; }

static int bad;
static void ck(int ok, const char *what)
{
    printf("[relay-xport] %s %s (from node: udp=%d tcp=%d replay=%d; to node: %d/%d)\n",
           ok ? "PASS" : "FAIL", what, n_from_udp, n_from_tcp, n_replay, got9, sent9);
    if (!ok) bad = 1;
}

static void on_alrm(int s) { (void)s; }
static void tick_100hz(void)
{
    struct sigaction sa = { .sa_handler = on_alrm, .sa_flags = SA_RESTART };
    struct itimerval it = { { 0, 10000 }, { 0, 10000 } };
    sigaction(SIGALRM, &sa, NULL);
    setitimer(ITIMER_REAL, &it, NULL);
}
static void *late(void *a)
{
    unsigned char b[65536];
    sigset_t m; sigfillset(&m); pthread_sigmask(SIG_BLOCK, &m, NULL);
    if (a) {                                           /* X1: room in the backlog after 0.5 s */
        usleep(500000);
        for (;;) { int c = accept(ls, NULL, NULL); if (c < 0) usleep(10000); }
    }
    usleep(300000);                                    /* X2: read after 0.3 s */
    while (recv(ts, b, sizeof(b), 0) > 0) ;
    return NULL;
}

static void x1(void)
{
    pthread_t t;
    real_clock = 1;
    relay_up(0); tcp_listen(0);
    for (int i = 0; i < 3; i++) {                      /* fill the backlog */
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((unsigned short)port) };
        int c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        (void)!connect(c, (struct sockaddr *)&a, sizeof(a));
    }
    usleep(100000);
    pthread_create(&t, NULL, late, &port);
    tick_100hz();
    ck(net_relay_tcp_init() == 5, "X1 a connect() of about 1 s is waited for");
}
static void x2(void)
{
    static unsigned char f[1380];
    pthread_t t;
    int i;
    real_clock = 1;
    relay_up(1);
    if (net_relay_tcp_init() != 5) { ck(0, "X2 init"); return; }
    usleep(50000);
    ts = accept(ls, NULL, NULL);
    fcntl(ts, F_SETFL, 0);
    pthread_create(&t, NULL, late, NULL);
    tick_100hz();
    for (i = 0; i < 20000 && net_relay_tcp_send(f, sizeof(f)) > 0; i++) ;
    ck(i == 20000, "X2 a relay that reads 0.3 s late does not lose the stream");
}
static void x3(void)
{
    relay_up(1); udp_reply = 0;
    int id = arch_linux_net_init();
    live(10); ck(id == 5 && n_from_tcp >= 9 && !n_from_udp, "X3 one-way UDP: TCP is adopted");
    count0(); live(170);
    ck(!n_from_udp && n_from_tcp >= 165 && n_replay == 0 && got9 >= 160,
       "X3 the UDP probes do not disturb it for 3 minutes");
}
static void x4(void)
{
    relay_up(1); udp_in = 0;
    arch_linux_net_init(); live(31);
    udp_in = 1; live(5); udp_in = 0;                   /* one probe is answered */
    int one = net_relay_contacted();
    count0(); live(120);
    ck(one && !n_from_udp && n_from_tcp >= 115, "X4 one UDP answer does not end the TCP link");
}
static void x5(void)
{
    relay_up(1); udp_in = 0;
    arch_linux_net_init(); live(20); udp_in = 1;
    count0(); live(75);
    ck(n_from_udp >= 15 && got9 >= 65, "X5 steady UDP is taken back");
    udp_in = 0; live(45);
    count0(); live(20);
    ck(n_from_tcp >= 18 && got9 >= 18, "X5 UDP dies: TCP again");
}
static void drop_stream(int secs)
{
    close(ts); close(ls); ts = ls = -1;
    live(secs);
    tcp_listen(8);
}
static void x6(void)
{
    relay_up(1); udp_in = 0;
    arch_linux_net_init(); live(10); drop_stream(20); live(35);
    count0(); live(20);
    ck(n_from_tcp >= 18 && got9 >= 18, "X6 the stream is opened again (auto)");
}
static void x7(void)
{
    setenv("PKERNEL_RELAY_TCP", "1", 1);
    relay_up(1); udp_in = 0;
    arch_linux_net_init(); live(10); drop_stream(20); live(35);
    count0(); live(20);
    ck(n_from_tcp >= 18 && got9 >= 18, "X7 the stream is opened again (PKERNEL_RELAY_TCP=1)");
}
static void x8(void)
{
    relay_up(0); udp_in = 0;
    arch_linux_net_init(); live(20); tcp_listen(8); live(45);
    count0(); live(20);
    ck(n_from_tcp >= 18 && got9 >= 18, "X8 no relay at boot, TCP later");
}
static void x9(void)
{
    relay_up(0);
    setenv("PKERNEL_RELAY", "myrelay.example:7400", 1);
    int id = arch_linux_net_init();
    ck(id == 5 && arch_linux_net_node_id() == 5, "X9 no usable relay: loopback, node 5 stays 5");
}
static void x10(void)
{
    unsigned char b[2048];
    int n[2];
    setenv("PKERNEL_RELAY_TCP", "1", 1);
    setenv("PKERNEL_RELAY_STRICT", "1", 1);
    relay_up(1);
    arch_linux_net_init(); live(1);
    count0();
    for (int v = 1; v <= 2; v++) {
        out(b, from9(b, v)); usleep(1000);
        n[v - 1] = arch_linux_net_recv(b, sizeof(b));
    }
    ck(n[0] == 0 && n[1] == 8, "X10 strict: v1 from the stream is dropped, v2 comes in");
}
static void x11(void)
{
    relay_up(0);
    arch_linux_net_init(); live(20);
    int c = net_relay_contacted(), r = net_relay_reflexive_count();
    udp_in = 0; live(20);
    ck(c == 1 && r == 1 && !net_relay_contacted() && net_relay_reflexive_count() == 0,
       "X11 contact and NAT mapping expire");
}
static void x12(void)
{
    relay_up(1); udp_in = 0;
    arch_linux_net_init(); live(10);
    int a = n_accepts;
    tcp_reply = 0; live(55); tcp_reply = 1;            /* bytes still go out, nothing comes back */
    live(35); count0(); live(20);
    ck(a == 1 && n_accepts > 1 && n_from_tcp >= 18 && got9 >= 18, "X12 a silent stream is replaced");
}

int main(int argc, char **argv)
{
    void (*x[])(void) = { x1, x2, x3, x4, x5, x6, x7, x8, x9, x10, x11, x12 };
    int red = 0;
    for (unsigned i = 0; i < sizeof(x) / sizeof(x[0]); i++) {
        int st = 0;
        if (argc > 1 && atoi(argv[1]) != (int)i + 1) continue;
        fflush(NULL);
        pid_t p = fork();                              /* fresh statics for each */
        if (p == 0) { signal(SIGPIPE, SIG_IGN); alarm(20); x[i](); fflush(NULL); _exit(bad); }
        waitpid(p, &st, 0);
        if (st != 0) { red++; if (!WIFEXITED(st)) printf("[relay-xport] FAIL X%u killed\n", i + 1); }
    }
    printf("[relay-xport] %s (%d red)\n", red ? "RED" : "ALL PASS", red);
    return red ? 1 : 0;
}
