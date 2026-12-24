/*
 * netstack_unit_test.c — udp_bind / DNS / TCP receive (arch/common/netstack.c is
 * included whole; the NIC and the tk_* calls below are stand-ins).
 * Run: tests/host/run_net_rx_unit.sh
 */
#include "../../arch/common/netstack.c"
#include <stdio.h>
#include <string.h>

pk_node_t drpc_my_node = 0;
static int sem_cnt[8], nsem;
static void (*on_wait)(void);           /* what the net task does during a wait */
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
void rtl8139_get_mac(UB m[6]) { memset(m, 2, 6); }
static UB tx[1600]; static int txn;
static int n_arp, n_syn; static UB tx_first_flags; static UH tx_first_len;
INT  rtl8139_send(const UB *b, UH n)
{
    memcpy(tx, b, n); txn = n;
    if (((const ETH_HDR *)b)->type == ETH_TYPE_ARP) n_arp++;
    else if (((const IP_HDR *)(b + 14))->proto == IP_PROTO_TCP) {
        const TCP_HDR *t = (const TCP_HDR *)(b + 34);
        if (t->flags == TCP_SYN) n_syn++;
        if (n > tx_first_len) { tx_first_len = n; tx_first_flags = t->flags; }
    }
    return 0;
}
static int nosw_depth;
static void (*on_switch)(void);         /* another task runs just before a region begins */
void pk_nosw_enter(void) { if (!nosw_depth && on_switch) { void (*f)(void) = on_switch; on_switch = 0; f(); } nosw_depth++; }
void pk_nosw_leave(void) { nosw_depth--; }
ID   tk_cre_sem(const T_CSEM *c) { sem_cnt[++nsem] = c->isemcnt; return nsem; }
ER   tk_del_sem(ID s) { (void)s; return E_OK; }
ER   tk_sig_sem(ID s, INT n) { sem_cnt[s] += n; if (s == dns_sem && sem_cnt[s] > 1) sem_cnt[s] = 1; return E_OK; }
ER   tk_wai_sem(ID s, INT n, TMO t)
{
    if (sem_cnt[s] < n && t != TMO_POL && on_wait) { void (*f)(void) = on_wait; on_wait = 0; f(); }
    if (sem_cnt[s] < n) return E_TMOUT;
    sem_cnt[s] -= n; return E_OK;
}
ER   tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }

static int fails;
static void check(const char *what, int ok)
{
    printf("[net-unit] %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* ---- udp_bind ---- */
static int got_a, got_b;
static void rx_a(UW i, UH p, const UB *d, UH n) { (void)i; (void)p; (void)d; (void)n; got_a++; }
static void rx_b(UW i, UH p, const UB *d, UH n) { (void)i; (void)p; (void)d; (void)n; got_b++; }
static void udp_to(UH port, UW dst)
{
    UB s[12] = { 0 }; IP_HDR ip; memset(&ip, 0, sizeof ip); ip.dst = dst;
    UDP_HDR *u = (UDP_HDR *)s; u->dst_port = htons(port); u->length = htons(12);
    got_a = got_b = 0;
    udp_input(&ip, s, 12);
}
static int nullfn(void)
{
    for (int i = 0; i < UDP_MAX_SOCKS; i++) if (udp_socks[i].active && !udp_socks[i].fn) return 1;
    return 0;
}
static void t_udp(void)
{
    memset(udp_socks, 0, sizeof udp_socks);
    int r = 0;
    for (int i = 0; i < 20; i++) { r |= udp_bind(5000, rx_a); udp_bind(5000, NULL); }
    check("a socket opened and closed 20 times still opens", r == 0);
    check("a closed socket leaves no empty handler", !nullfn());
    memset(udp_socks, 0, sizeof udp_socks);
    udp_bind(5000, rx_a); udp_bind(5000, NULL); udp_bind(5001, rx_a);
    udp_to(5000, NET_MY_IP);
    check("a closed port delivers nothing", got_a == 0);
    memset(udp_socks, 0, sizeof udp_socks);
    udp_bind(5000, rx_a);
    check("a port in use is refused (plibc.h sys_udp_bind)", udp_bind(5000, rx_b) == -1);
    check("the same handler again is fine", udp_bind(5000, rx_a) == 0);
    udp_to(5000, NET_MY_IP);
    check("the first owner keeps the port", got_a == 1 && got_b == 0);
}

/* ---- DNS ---- */
static UB q_id[2]; static UB ans_last;
static void dns_answer(const UB id[2], UB last)
{
    UB a[64]; int n = 0; memset(a, 0, sizeof a);
    a[0] = id[0]; a[1] = id[1]; a[2] = 0x81; a[3] = 0x80; a[5] = 1; a[7] = 1; n = 12;
    a[n++] = 1; a[n++] = 'x'; a[n++] = 0; a[n + 1] = 1; a[n + 3] = 1; n += 4;
    a[n++] = 0xC0; a[n++] = 12; a[n + 1] = 1; a[n + 3] = 1; a[n + 9] = 4; n += 10;
    a[n++] = 10; a[n++] = 0; a[n++] = 0; a[n++] = last;
    dns_recv_cb(0, 53, a, (UH)n);
}
static void remember_id(void) { q_id[0] = tx[42]; q_id[1] = tx[43]; }
static void answer_now(void) { remember_id(); dns_answer(q_id, ans_last); }
static void t_dns(void)
{
    UB mac[6] = { 2, 2, 2, 2, 2, 2 }; UW ip = 0;
    arp_seed(NET_DNS_IP, mac); arp_seed(NET_GW_IP, mac);
    netstack_start();
    on_wait = remember_id;
    check("dns: no answer is an error", dns_query("a", &ip) != 0);
    UB old[2] = { q_id[0], q_id[1] };
    dns_answer(old, 1);                          /* the first answer, too late */
    on_wait = answer_now; ans_last = 2; ip = 0;
    INT r = dns_query("b", &ip);
    check("dns: a late answer does not spoil the next query", r == 0 && ip == IP4(10, 0, 0, 2));
}
static UB stale_id[2];
static void stale_then_real(void) { remember_id(); dns_answer(stale_id, 1); if (!sem_cnt[dns_sem]) dns_answer(q_id, 3); }
static void t_dns2(void)
{
    UW ip = 0;
    stale_id[0] = q_id[0]; stale_id[1] = q_id[1];
    sem_cnt[dns_sem] = 0;
    on_wait = stale_then_real;
    INT r = dns_query("c", &ip);
    check("dns: an answer to another query is not taken", r == 0 && ip == IP4(10, 0, 0, 3));
}

/* ---- TCP ---- */
static void t_tcp(void)
{
    static UB s[20 + 100];
    IP_HDR ip; memset(&ip, 0, sizeof ip); ip.src = IP4(10, 0, 2, 2); ip.dst = NET_MY_IP;
    struct tcp_conn *c = &tcp_pool[0]; memset(c, 0, sizeof *c);
    T_CSEM cs = { 0 }; c->sem = tk_cre_sem(&cs);
    c->active = 1; c->state = TCP_ESTABLISHED; c->remote_ip = ip.src;
    c->remote_port = 80; c->local_port = 1000; c->rcv_nxt = 5000;
    c->rx_len = TCP_RX_BUF - 40;                 /* 40 bytes free */
    TCP_HDR *t = (TCP_HDR *)s;
    t->src_port = htons(80); t->dst_port = htons(1000); t->seq = htonl(5000);
    t->data_off = 0x50; t->flags = TCP_ACK | TCP_FIN;
    t->checksum = tcp_cksum(ip.src, ip.dst, s, sizeof s);
    tcp_input(&ip, s, sizeof s);
    check("tcp: a FIN behind bytes that did not fit is not taken",
          c->state == TCP_ESTABLISHED && c->rcv_nxt == 5040);
}

static void ack_now(void) { tcp_send_raw(&tcp_pool[0], TCP_ACK, NULL, 0); }
static void t_tcp_write(void)                    /* the net task's ACK inside a tcp_write */
{
    static UB d[100]; memset(d, 'x', sizeof d);
    struct tcp_conn *c = &tcp_pool[0]; memset(c, 0, sizeof *c);
    UB mac[6] = { 2, 2, 2, 2, 2, 2 }; arp_seed(NET_GW_IP, mac);
    c->active = 1; c->state = TCP_ESTABLISHED; c->remote_ip = NET_GW_IP; c->remote_port = 80; c->local_port = 1000;
    tx_first_len = 0; on_switch = ack_now;
    tcp_write(c, d, sizeof d);
    check("tcp: an ACK sent by the net task does not overwrite a segment being sent",
          tx_first_len == 14 + 20 + 20 + 100 && tx_first_flags == (TCP_PSH | TCP_ACK));
}

static void arp_answer(void) { UB m[6] = { 2, 2, 2, 2, 2, 9 }; arp_seed(IP4(10, 0, 2, 9), m); }
static void t_tcp_syn(void)
{
    TCP_CONN *c = 0; memset(tcp_pool, 0, sizeof tcp_pool);
    n_syn = n_arp = 0; on_wait = arp_answer;
    INT r = tcp_connect(IP4(10, 0, 2, 9), 80, &c);
    check("tcp: a SYN dropped for the pending ARP is sent again", r == -1 && n_arp == 1 && n_syn >= 5 && n_syn <= 12);
    check("tcp: every SYN has the same sequence number",
          ntohl(((TCP_HDR *)(tx + 34))->seq) == 0x19700101u);
}

int main(void)
{
    t_udp(); t_dns(); t_dns2(); t_tcp(); t_tcp_write(); t_tcp_syn();
    printf("[net-unit] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
