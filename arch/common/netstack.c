/*
 *  netstack.c (x86)
 *  Minimal Ethernet + ARP + IP + ICMP stack for p-kernel
 *
 *  Handles:
 *    Ethernet  — frame dispatch
 *    ARP       — request/reply, table sized for the whole cluster
 *                (DNODE_MAX+8 entries; see comment at ARP_TABLE_SIZE)
 *    IP        — header checksum, input routing, output build
 *    ICMP      — echo request → reply, echo reply logging
 *
 *  QEMU user networking: guest=10.0.2.15, gateway=10.0.2.2
 */

#include "netstack.h"
#include "rtl8139.h"
#include "drpc.h"      /* DNODE_MAX — ARP table must cover the whole cluster */
#include "kernel.h"
#include "pk_nosw.h"
#include "pk_node.h"   /* pk_node_ip (the onlink self-test) */

/* ------------------------------------------------------------------ */
/* My IP address (settable at runtime by drpc_init)                   */
/* ------------------------------------------------------------------ */

UW net_my_ip = IP4(10, 0, 2, 15);   /* default: QEMU user-mode networking */

/* ------------------------------------------------------------------ */
/* Stats                                                               */
/* ------------------------------------------------------------------ */

volatile UW net_rx_arp      = 0;
volatile UW net_rx_icmp_req = 0;
volatile UW net_rx_icmp_rep = 0;
volatile UW net_tx_arp      = 0;
volatile UW net_tx_icmp     = 0;
volatile UW net_rx_udp      = 0;
volatile UW net_tx_udp      = 0;
volatile UW net_rx_tcp      = 0;
volatile UW net_tx_tcp      = 0;

/* ------------------------------------------------------------------ */
/* Serial output helpers                                               */
/* ------------------------------------------------------------------ */

IMPORT void sio_send_frame(const UB *buf, INT size);

static void ns_puts(const char *s)
{
    INT n = 0;
    while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void ns_putdec(UW v)
{
    char buf[12];
    INT i = 11;
    buf[i] = '\0';
    if (v == 0) { ns_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    ns_puts(&buf[i]);
}


/* Format IP (IP4 format) as "A.B.C.D" */
const char *ip_str(UW ip)
{
    static char buf[16];
    UB a = (UB)(ip & 0xFF);
    UB b = (UB)((ip >> 8) & 0xFF);
    UB c = (UB)((ip >> 16) & 0xFF);
    UB d = (UB)((ip >> 24) & 0xFF);
    /* build string manually */
    INT i = 0;
    UB parts[4] = {a, b, c, d};
    for (INT p = 0; p < 4; p++) {
        if (p) buf[i++] = '.';
        UB v = parts[p];
        if (v >= 100) { buf[i++] = (char)('0' + v/100); v %= 100; }
        if (v >= 10 || parts[p] >= 100) { buf[i++] = (char)('0' + v/10); v %= 10; }
        buf[i++] = (char)('0' + v);
    }
    buf[i] = '\0';
    return buf;
}

/* ------------------------------------------------------------------ */
/* Our MAC address (read from NIC)                                     */
/* ------------------------------------------------------------------ */

static UB my_mac[6];

/* ------------------------------------------------------------------ */
/* ARP table                                                           */
/* ------------------------------------------------------------------ */

/*
 * The table must hold MACs for every cluster peer (DNODE_MAX-1) plus the
 * gateway and DNS, or beacon/heartbeat delivery silently starves at scale.
 *
 * Post-mortem (N=32 world-map 23/32): with 16 slots and 31 peers, passive
 * learning from everyone's broadcast ARP requests filled the table in the
 * first heartbeat round; every later peer then fought over ONE victim slot
 * (the old "overwrite entry 0" policy), being evicted within milliseconds.
 * udp_send() drops on ARP miss (best-effort), so heartbeats AND world
 * beacons toward the thrashing peers — node 1, launched last, was almost
 * always one of them — were silently dropped for the whole run. N=16
 * passed only because 15 peers happened to fit. Two fixes:
 *   1. size the table for the cluster: DNODE_MAX + 8 (gw, DNS, slack);
 *   2. if it ever fills anyway, evict round-robin, not always slot 0,
 *      so no fixed subset of peers is permanently starved.
 */
#ifndef ARP_TABLE_SIZE   /* N5-ARP probe (n5-entry.md §16): -DARP_TABLE_SIZE=8 on 16 nodes */
#define ARP_TABLE_SIZE  (DNODE_MAX + 8)
#endif

typedef struct {
    UW  ip;
    UB  mac[6];
    UB  valid;
} ARP_ENTRY;

static ARP_ENTRY arp_table[ARP_TABLE_SIZE];
static INT       arp_evict_cursor = 0;   /* round-robin victim when full */

static void arp_add(UW ip, const UB mac[6])
{
    /* Update existing entry */
    for (INT i = 0; i < ARP_TABLE_SIZE; i++) {
        if (arp_table[i].valid && arp_table[i].ip == ip) {
            for (INT j = 0; j < 6; j++) arp_table[i].mac[j] = mac[j];
            return;
        }
    }
    /* Add new entry */
    for (INT i = 0; i < ARP_TABLE_SIZE; i++) {
        if (!arp_table[i].valid) {
            arp_table[i].ip    = ip;
            arp_table[i].valid = 1;
            for (INT j = 0; j < 6; j++) arp_table[i].mac[j] = mac[j];
            return;
        }
    }
    /* Table full: evict round-robin so no fixed entry is always the victim
     * (always clobbering slot 0 starved the same set of peers forever). */
    INT v = arp_evict_cursor;
    arp_evict_cursor = (arp_evict_cursor + 1) % ARP_TABLE_SIZE;
    arp_table[v].ip    = ip;
    arp_table[v].valid = 1;
    for (INT j = 0; j < 6; j++) arp_table[v].mac[j] = mac[j];
}

/* Manually seed the ARP table (used by kserve to register kloader's MAC) */
void arp_seed(UW ip, const UB mac[6]) { arp_add(ip, mac); }

/* Dump the ARP table to the kernel console — for shell diagnostics. */
void arp_dump(void)
{
    static const char hex[] = "0123456789ABCDEF";
    ns_puts("[arp] table:\r\n");
    INT n = 0;
    for (INT i = 0; i < ARP_TABLE_SIZE; i++) {
        if (!arp_table[i].valid) continue;
        n++;
        ns_puts("  ");
        ns_puts(ip_str(arp_table[i].ip));
        ns_puts(" -> ");
        for (INT j = 0; j < 6; j++) {
            char buf[3];
            buf[0] = hex[(arp_table[i].mac[j] >> 4) & 0xF];
            buf[1] = hex[arp_table[i].mac[j] & 0xF];
            buf[2] = '\0';
            if (j) ns_puts(":");
            ns_puts(buf);
        }
        ns_puts("\r\n");
    }
    if (n == 0) ns_puts("  (empty)\r\n");
}

INT arp_lookup(UW ip, UB mac_out[6])
{
    for (INT i = 0; i < ARP_TABLE_SIZE; i++) {
        if (arp_table[i].valid && arp_table[i].ip == ip) {
            for (INT j = 0; j < 6; j++) mac_out[j] = arp_table[i].mac[j];
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* IP checksum                                                         */
/* ------------------------------------------------------------------ */

static UH ip_cksum(const void *data, INT byte_len)
{
    const UH *p = (const UH *)data;
    UW sum = 0;
    while (byte_len > 1) { sum += *p++; byte_len -= 2; }
    if (byte_len)         { sum += *(const UB *)p; }
    while (sum >> 16)     { sum = (sum & 0xFFFF) + (sum >> 16); }
    return (UH)(~sum);
}

/* ------------------------------------------------------------------ */
/* TX frame buffer                                                     */
/* ------------------------------------------------------------------ */

static UB tx_buf[1514];

static const UB BCAST_MAC[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
static const UB ZERO_MAC[6]  = {0,0,0,0,0,0};

/* Multicast helper: is the IP in 224.0.0.0/4 range?
 * IP4(a,b,c,d) stores 'a' in the lowest byte, so check (ip & 0xFF). */
#define is_mcast(ip)  (((ip) & 0xFFu) >= 224u && ((ip) & 0xFFu) <= 239u)

/* Build Ethernet multicast MAC from IP4 multicast address.
 * RFC 1112: 01:00:5e + low 23 bits of IP (in network byte order b.c.d). */
static void make_mcast_mac(UW mcast_ip, UB mac[6])
{
    mac[0] = 0x01; mac[1] = 0x00; mac[2] = 0x5E;
    mac[3] = (UB)((mcast_ip >>  8) & 0x7Fu);   /* 2nd octet, bit23 cleared */
    mac[4] = (UB)((mcast_ip >> 16) & 0xFFu);   /* 3rd octet */
    mac[5] = (UB)((mcast_ip >> 24) & 0xFFu);   /* 4th octet */
}

/* ------------------------------------------------------------------ */
/* ARP                                                                 */
/* ------------------------------------------------------------------ */

void arp_request(UW target_ip)
{
    PK_NOSW_ENTER();                 /* pk_nosw.h: tx_buf */
    ETH_HDR *eth = (ETH_HDR *)tx_buf;
    ARP_PKT *arp = (ARP_PKT *)(tx_buf + sizeof(ETH_HDR));

    /* Ethernet header */
    for (INT i = 0; i < 6; i++) { eth->dst[i] = BCAST_MAC[i]; eth->src[i] = my_mac[i]; }
    eth->type = ETH_TYPE_ARP;

    /* ARP payload */
    arp->htype = htons(1);
    arp->ptype = htons(0x0800);
    arp->hlen  = 6;
    arp->plen  = 4;
    arp->oper  = htons(1);          /* request */
    for (INT i = 0; i < 6; i++) { arp->sha[i] = my_mac[i]; arp->tha[i] = ZERO_MAC[i]; }
    arp->spa   = NET_MY_IP;
    arp->tpa   = target_ip;

    rtl8139_send(tx_buf, (UH)(sizeof(ETH_HDR) + sizeof(ARP_PKT)));
    net_tx_arp++;
    PK_NOSW_LEAVE();
}

static void arp_reply(const ARP_PKT *req, const UB *req_src_mac)
{
    PK_NOSW_ENTER();                 /* pk_nosw.h: tx_buf */
    ETH_HDR *eth = (ETH_HDR *)tx_buf;
    ARP_PKT *arp = (ARP_PKT *)(tx_buf + sizeof(ETH_HDR));

    for (INT i = 0; i < 6; i++) { eth->dst[i] = req_src_mac[i]; eth->src[i] = my_mac[i]; }
    eth->type = ETH_TYPE_ARP;

    arp->htype = htons(1);
    arp->ptype = htons(0x0800);
    arp->hlen  = 6;
    arp->plen  = 4;
    arp->oper  = htons(2);          /* reply */
    for (INT i = 0; i < 6; i++) { arp->sha[i] = my_mac[i]; arp->tha[i] = req->sha[i]; }
    arp->spa   = NET_MY_IP;
    arp->tpa   = req->spa;

    rtl8139_send(tx_buf, (UH)(sizeof(ETH_HDR) + sizeof(ARP_PKT)));
    net_tx_arp++;
    PK_NOSW_LEAVE();
}

static void arp_input(const UB *frame, INT len)
{
    if (len < (INT)(sizeof(ETH_HDR) + sizeof(ARP_PKT))) return;

    const ETH_HDR *eth = (const ETH_HDR *)frame;
    const ARP_PKT *arp = (const ARP_PKT *)(frame + sizeof(ETH_HDR));

    if (arp->htype != htons(1))      return;    /* Ethernet only */
    if (arp->ptype != htons(0x0800)) return;    /* IPv4 only     */
    if (arp->hlen != 6 || arp->plen != 4) return;

    /* Learn sender's MAC */
    arp_add(arp->spa, arp->sha);

    UH oper = ntohs(arp->oper);

    if (oper == 1 && arp->tpa == NET_MY_IP) {
        /* ARP request for us → reply */
        ns_puts("[arp] Request from "); ns_puts(ip_str(arp->spa));
        ns_puts(" — sending reply\r\n");
        arp_reply(arp, eth->src);
        net_rx_arp++;
    } else if (oper == 2) {
        /* ARP reply — MAC already learned above */
        ns_puts("[arp] Reply: "); ns_puts(ip_str(arp->spa));
        ns_puts(" is at ");
        for (INT i = 0; i < 6; i++) {
            if (i) ns_puts(":");
            const char *h = "0123456789ABCDEF";
            char buf[3] = { h[arp->sha[i]>>4], h[arp->sha[i]&0xF], '\0' };
            ns_puts(buf);
        }
        ns_puts("\r\n");
        net_rx_arp++;
    }
}

/* ------------------------------------------------------------------ */
/* IP output                                                           */
/* ------------------------------------------------------------------ */

static UH ip_id_ctr = 0x1234;

/* Determine next-hop IP for a given destination */
static UW next_hop(UW dst_ip)
{
#if defined(_TK_HOSTED_LIBC_) && !defined(N2_NC_ONLINK24)
    /* N2: the cluster is 10.1/16 (pk_node_ip puts a wide id's high byte in
     * the third byte), so between two cluster addresses there is no gateway.
     * Elsewhere the /24 below stays. -DN2_NC_ONLINK24 is the falsifier. */
    if ((dst_ip & IP4(255,255,0,0)) == IP4(10,1,0,0) &&
        (NET_MY_IP & IP4(255,255,0,0)) == IP4(10,1,0,0))
        return dst_ip;
#endif
    if ((dst_ip & NET_NETMASK) == (NET_MY_IP & NET_NETMASK))
        return dst_ip;          /* local */
    return NET_GW_IP;           /* default gateway */
}

#if defined(_TK_HOSTED_LIBC_) && !defined(N5ARP_NC_ARP)
/* N5-ARP-OVERFLOW (research/n5-entry.md §16): on hosted, node v's MAC is
 * 52:54:00:00:(v>>8):(v&255) (rtl8139.c) and its address 10.1.(v>>8).(v&255)
 * (pk_node_ip), one to one, so a 10.1/16 peer needs no ARP. With ARP the
 * table (DNODE_MAX+8 = 72) overflowed past 72 peers and the re-ARP broadcasts
 * were 65-68% of a 96-node member's receive (udp_send drops on a miss, so the
 * regions fell apart too). Only when this node is on 10.1/16 as well (the
 * relay / loopback cluster); a LAN keeps ARP. Bare metal (a real NIC) keeps
 * ARP. -DN5ARP_NC_ARP: ARP as before (the negative control). */
static INT hosted_node_mac(UW ip, UB mac[6])
{
    if ((ip & IP4(255,255,0,0)) != IP4(10,1,0,0) ||
        (NET_MY_IP & IP4(255,255,0,0)) != IP4(10,1,0,0)) return 0;
    UB hi = (UB)(ip >> 16), lo = (UB)(ip >> 24);
    if ((!hi && !lo) || (hi == 0xFF && lo == 0xFF)) return 0;
    mac[0] = 0x52; mac[1] = 0x54; mac[2] = 0x00; mac[3] = 0x00; mac[4] = hi; mac[5] = lo;
    return 1;
}
#endif

/*
 * ip_send - build and send an IP packet
 *   dst_ip   : destination (IP4 format)
 *   proto    : IP_PROTO_ICMP / TCP / UDP
 *   payload  : data after IP header
 *   plen     : payload length in bytes
 * Returns 0 on success, -1 if ARP not resolved.
 */
static INT ip_send(UW dst_ip, UB proto, const UB *payload, UH plen)
{
    UB  dst_mac[6];

    if (is_mcast(dst_ip)) {
        /* Multicast: derive Ethernet MAC directly — no ARP needed */
        make_mcast_mac(dst_ip, dst_mac);
    } else if (dst_ip == IP4(255,255,255,255) || dst_ip == NET_BCAST) {
        /* NET-DISCOVERY-STAR (wave-discovery-mesh): IP broadcast maps to the
         * Ethernet broadcast MAC (ff:ff:ff:ff:ff:ff) directly — no ARP, no
         * gateway hop. Previously next_hop() pushed a 255.255.255.255 frame at
         * the (often unresolvable) gateway and ip_send dropped it, so the SWIM
         * discovery beacon could never leave. The relay fan-out and QEMU's
         * virtual switch both deliver a broadcast frame to every node, which is
         * exactly what peer-symmetric membership discovery needs. */
        for (INT i = 0; i < 6; i++) dst_mac[i] = 0xFF;
    } else {
        UW  hop = next_hop(dst_ip);
        INT have = 0;
#if defined(_TK_HOSTED_LIBC_) && !defined(N5ARP_NC_ARP)
        have = hosted_node_mac(hop, dst_mac);
#endif
        if (!have && !arp_lookup(hop, dst_mac)) {
            arp_request(hop);
            return -1;          /* ARP pending — caller should retry */
        }
    }

    PK_NOSW_ENTER();                 /* pk_nosw.h: tx_buf is shared by every sender */
    ETH_HDR *eth = (ETH_HDR *)tx_buf;
    IP_HDR  *ip  = (IP_HDR  *)(tx_buf + sizeof(ETH_HDR));

    for (INT i = 0; i < 6; i++) { eth->dst[i] = dst_mac[i]; eth->src[i] = my_mac[i]; }
    eth->type = ETH_TYPE_IP;

    ip->vhl   = 0x45;
    ip->tos   = 0;
    ip->len   = htons((UH)(20 + plen));
    ip->id    = htons(ip_id_ctr++);
    ip->frag  = 0;
    ip->ttl   = is_mcast(dst_ip) ? 1 : 64;   /* TTL=1 for link-local mcast */
    ip->proto = proto;
    ip->csum  = 0;
    ip->src   = NET_MY_IP;
    ip->dst   = dst_ip;
    ip->csum  = ip_cksum(ip, 20);

    UB *data = tx_buf + sizeof(ETH_HDR) + 20;
    for (UH i = 0; i < plen; i++) data[i] = payload[i];

    rtl8139_send(tx_buf, (UH)(sizeof(ETH_HDR) + 20 + plen));
    PK_NOSW_LEAVE();
    return 0;
}

/* ------------------------------------------------------------------ */
/* TCP                                                                 */
/* ------------------------------------------------------------------ */

#define TCP_MAX_CONN  2
#define TCP_RX_BUF    4096
#define TCP_DATA_MAX  1460   /* max payload per segment (Ethernet MTU) */

struct tcp_conn {
    UB   active;
    UB   state;
    UW   remote_ip;
    UH   local_port;
    UH   remote_port;
    UW   snd_nxt;           /* next sequence number to send         */
    UW   rcv_nxt;           /* next expected sequence from remote   */
    UB   rx_buf[TCP_RX_BUF];
    UW   rx_len;            /* bytes buffered in rx_buf             */
    ID   sem;               /* signaled on state change or new data */
};

static struct tcp_conn tcp_pool[TCP_MAX_CONN];
static UH tcp_port_ctr = 49200;     /* ephemeral port counter        */

/*
 * tcp_cksum — one's complement checksum over pseudo-header + TCP segment.
 * On x86 (little-endian) this produces a value that big-endian receivers
 * correctly verify because the internet checksum is byte-order transparent.
 */
static UH tcp_cksum(UW src_ip, UW dst_ip, const UB *seg, INT tcp_len)
{
    UW sum = 0;
    /* Pseudo-header: src_ip, dst_ip, zero+proto, tcp_len */
    sum += (UH)(src_ip & 0xFFFF);
    sum += (UH)(src_ip >> 16);
    sum += (UH)(dst_ip & 0xFFFF);
    sum += (UH)(dst_ip >> 16);
    sum += htons(IP_PROTO_TCP);
    sum += htons((UH)tcp_len);
    /* TCP segment */
    const UH *p = (const UH *)seg;
    INT n = tcp_len;
    while (n > 1) { sum += *p++; n -= 2; }
    if (n)         { sum += (UH)(*(const UB *)p); }
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (UH)(~sum);
}

/* Build and send a TCP segment; update snd_nxt for SYN/FIN/data */
static void tcp_send_raw(struct tcp_conn *c, UB flags,
                         const UB *data, UH data_len)
{
    static UB tcpbuf[20 + TCP_DATA_MAX];
    TCP_HDR *tcp = (TCP_HDR *)tcpbuf;

    PK_NOSW_ENTER();                 /* pk_nosw.h: tcpbuf and snd_nxt (a writer's task, the net task's ACK) */
    tcp->src_port = htons(c->local_port);
    tcp->dst_port = htons(c->remote_port);
    tcp->seq      = htonl(c->snd_nxt);
    tcp->ack_seq  = (flags & TCP_ACK) ? htonl(c->rcv_nxt) : 0;
    tcp->data_off = 0x50;               /* 5 × 4 = 20-byte header  */
    tcp->flags    = flags;
    tcp->window   = htons((UH)(TCP_RX_BUF - c->rx_len));
    tcp->checksum = 0;
    tcp->urgent   = 0;

    for (UH i = 0; i < data_len; i++) tcpbuf[20 + i] = data[i];
    UH tcp_len = (UH)(20 + data_len);
    tcp->checksum = tcp_cksum(NET_MY_IP, c->remote_ip, tcpbuf, tcp_len);

    ip_send(c->remote_ip, IP_PROTO_TCP, tcpbuf, tcp_len);
    net_tx_tcp++;

    if (flags & TCP_SYN) c->snd_nxt++;  /* SYN occupies one seq num */
    if (flags & TCP_FIN) c->snd_nxt++;  /* FIN occupies one seq num */
    c->snd_nxt += data_len;
    PK_NOSW_LEAVE();
}

/* Called from ip_input when IP proto == TCP */
static void tcp_input(const IP_HDR *iph, const UB *seg, INT seg_len)
{
    if (seg_len < 20) return;

    const TCP_HDR *tcp = (const TCP_HDR *)seg;
    INT hdr_len = (tcp->data_off >> 4) * 4;
    if (hdr_len < 20 || hdr_len > seg_len) return;

    /* Verify checksum */
    if (tcp_cksum(iph->src, iph->dst, seg, seg_len) != 0) return;

    UH  dst_port = ntohs(tcp->dst_port);
    UH  src_port = ntohs(tcp->src_port);
    UW  seq      = ntohl(tcp->seq);
    UW  ack_val  = ntohl(tcp->ack_seq);
    UB  flags    = tcp->flags;
    const UB *data = seg + hdr_len;
    INT data_len   = seg_len - hdr_len;

    /* Find matching connection */
    struct tcp_conn *c = NULL;
    for (INT i = 0; i < TCP_MAX_CONN; i++) {
        struct tcp_conn *t = &tcp_pool[i];
        if (t->active          &&
            t->remote_ip   == iph->src  &&
            t->remote_port == src_port  &&
            t->local_port  == dst_port) {
            c = t; break;
        }
    }
    if (!c) return;

    net_rx_tcp++;

    if (flags & TCP_RST) {
        c->state = TCP_CLOSED_RST;
        tk_sig_sem(c->sem, 1);
        return;
    }

    switch (c->state) {

    case TCP_SYN_SENT:
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK)) {
            c->rcv_nxt = seq + 1;   /* SYN occupies one seq num     */
            c->snd_nxt = ack_val;   /* server confirmed our SYN     */
            c->state   = TCP_ESTABLISHED;
            tcp_send_raw(c, TCP_ACK, NULL, 0);
            ns_puts("[tcp] ESTABLISHED\r\n");
            tk_sig_sem(c->sem, 1);
        }
        break;

    case TCP_ESTABLISHED:
        if (seq == c->rcv_nxt) {
            INT n = 0;
            if (data_len > 0) {
                PK_NOSW_ENTER();         /* rx_buf / rx_len: tcp_read shifts them */
                INT space = TCP_RX_BUF - (INT)c->rx_len;
                n = data_len < space ? data_len : space;
                for (INT i = 0; i < n; i++)
                    c->rx_buf[c->rx_len + i] = data[i];
                c->rx_len  += (UW)n;
                c->rcv_nxt += (UW)n;
                PK_NOSW_LEAVE();
                tcp_send_raw(c, TCP_ACK, NULL, 0);
                tk_sig_sem(c->sem, 1);
            }
            /* the FIN comes after the data: if part of the data did not fit,
             * leave both to the peer's retransmission */
            if ((flags & TCP_FIN) && n == data_len) {
                c->rcv_nxt++;
                c->state = TCP_CLOSE_WAIT;
                tcp_send_raw(c, TCP_ACK, NULL, 0);
                ns_puts("[tcp] CLOSE_WAIT\r\n");
                tk_sig_sem(c->sem, 1);
            }
        } else if (data_len > 0 || (flags & TCP_FIN)) {
            tcp_send_raw(c, TCP_ACK, NULL, 0);  /* re-ACK duplicate */
        }
        (void)ack_val;
        break;

    case TCP_FIN_WAIT_1:
        if (flags & TCP_FIN) {
            c->rcv_nxt++;
            tcp_send_raw(c, TCP_ACK, NULL, 0);
        }
        if (flags & TCP_ACK) {
            c->state = (flags & TCP_FIN) ? TCP_CLOSED : TCP_FIN_WAIT_2;
            tk_sig_sem(c->sem, 1);
        }
        break;

    case TCP_FIN_WAIT_2:
        if (flags & TCP_FIN) {
            c->rcv_nxt++;
            tcp_send_raw(c, TCP_ACK, NULL, 0);
            c->state = TCP_CLOSED;
            tk_sig_sem(c->sem, 1);
        }
        break;

    case TCP_LAST_ACK:
        if (flags & TCP_ACK) {
            c->state = TCP_CLOSED;
            tk_sig_sem(c->sem, 1);
        }
        break;

    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* TCP public API                                                      */
/* ------------------------------------------------------------------ */

INT tcp_connect(UW ip, UH port, TCP_CONN **out)
{
    /* Find free slot */
    struct tcp_conn *c = NULL;
    for (INT i = 0; i < TCP_MAX_CONN; i++) {
        if (!tcp_pool[i].active) { c = &tcp_pool[i]; break; }
    }
    if (!c) return -1;

    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                  .isemcnt = 0, .maxsem = 16 };
    c->sem = tk_cre_sem(&cs);
    if (c->sem < E_OK) return -1;

    c->remote_ip   = ip;
    c->remote_port = port;
    c->local_port  = tcp_port_ctr++;
    c->snd_nxt     = 0x19700101;    /* arbitrary ISN */
    c->rcv_nxt     = 0;
    c->rx_len      = 0;
    c->state       = TCP_SYN_SENT;
    c->active      = 1;
    *out = c;       /* from here on the owner can free it if we are killed */

    tcp_send_raw(c, TCP_SYN, NULL, 0);

    /* Wait up to 10 s for ESTABLISHED */
    for (INT i = 0; i < 100; i++) {
        tk_wai_sem(c->sem, 1, 100);
        if (c->state == TCP_ESTABLISHED) return 0;
        if (c->state == TCP_CLOSED || c->state == TCP_CLOSED_RST) break;
        /* a SYN is lost on the wire, or dropped here while the ARP reply is
         * pending (ip_send): send it again every second */
        if (i % 10 == 9) {
            PK_NOSW_ENTER();         /* the SYN-ACK may arrive in between */
            if (c->state == TCP_SYN_SENT) {
                c->snd_nxt--;
                tcp_send_raw(c, TCP_SYN, NULL, 0);
            }
            PK_NOSW_LEAVE();
        }
    }
    *out = NULL;
    tcp_free(c);
    return -1;
}

INT tcp_write(TCP_CONN *c, const UB *data, UH len)
{
    if (c->state != TCP_ESTABLISHED) return -1;
    if (len == 0) return 0;
    if (len > TCP_DATA_MAX) len = TCP_DATA_MAX;
    tcp_send_raw(c, TCP_PSH | TCP_ACK, data, len);
    return 0;
}

INT tcp_read(TCP_CONN *c, UB *buf, INT maxlen, INT timeout_ms)
{
    INT elapsed = 0;
    while (c->rx_len == 0) {
        if (c->state == TCP_CLOSE_WAIT ||
            c->state == TCP_CLOSED     ||
            c->state == TCP_CLOSED_RST) return 0;
        if (elapsed >= timeout_ms) return 0;
        INT wait = 200;
        if (wait > timeout_ms - elapsed) wait = timeout_ms - elapsed;
        tk_wai_sem(c->sem, 1, (TMO)wait);
        elapsed += wait;
    }
    PK_NOSW_ENTER();                 /* the net task appends to rx_buf (tcp_input) */
    INT n = (INT)c->rx_len;
    if (n > maxlen) n = maxlen;
    for (INT i = 0; i < n; i++) buf[i] = c->rx_buf[i];
    for (INT i = n; i < (INT)c->rx_len; i++) c->rx_buf[i - n] = c->rx_buf[i];
    c->rx_len -= (UW)n;
    PK_NOSW_LEAVE();
    return n;
}

void tcp_close(TCP_CONN *c)
{
    if (c->state == TCP_ESTABLISHED) {
        tcp_send_raw(c, TCP_FIN | TCP_ACK, NULL, 0);
        c->state = TCP_FIN_WAIT_1;
        for (INT i = 0; i < 50; i++) {
            tk_wai_sem(c->sem, 1, 100);
            if (c->state == TCP_CLOSED || c->state == TCP_CLOSED_RST) break;
        }
    } else if (c->state == TCP_CLOSE_WAIT) {
        tcp_send_raw(c, TCP_FIN | TCP_ACK, NULL, 0);
        c->state = TCP_LAST_ACK;
        for (INT i = 0; i < 50; i++) {
            tk_wai_sem(c->sem, 1, 100);
            if (c->state == TCP_CLOSED || c->state == TCP_CLOSED_RST) break;
        }
    }
}

void tcp_free(TCP_CONN *c)
{
    if (c->sem > 0) { tk_del_sem(c->sem); c->sem = 0; }
    c->active = 0;
    c->state  = TCP_CLOSED;
}

/* ------------------------------------------------------------------ */
/* UDP                                                                 */
/* ------------------------------------------------------------------ */

#define UDP_MAX_SOCKS  16   /* the kernel binds 7 at boot, raft 1, net_ssy up to 4 */

static struct {
    UH          port;
    UW          mcast_ip;   /* 0 = unicast-only; != 0 = multicast group joined */
    udp_recv_fn fn;
    UB          active;
} udp_socks[UDP_MAX_SOCKS];

/* fn == NULL releases the port. 0 = ok; -1 = no free slot, or the port is
 * bound to another function. */
INT udp_bind(UH port, udp_recv_fn fn)
{
    for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
        if (udp_socks[i].active && udp_socks[i].port == port) {
            if (!fn) { udp_socks[i].active = 0; return 0; }
            return udp_socks[i].fn == fn ? 0 : -1;
        }
    }
    if (!fn) return 0;
    for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
        if (!udp_socks[i].active) {
            udp_socks[i].port     = port;
            udp_socks[i].mcast_ip = 0;
            udp_socks[i].fn       = fn;
            udp_socks[i].active   = 1;
            return 0;
        }
    }
    return -1;
}

/* Join a multicast group on a previously bound port.
 * Sets mcast_ip so udp_input only dispatches matching multicast packets. */
INT udp_join_group(UH port, UW mcast_ip)
{
    for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
        if (udp_socks[i].active && udp_socks[i].port == port) {
            udp_socks[i].mcast_ip = mcast_ip;
            return 0;
        }
    }
    return -1;
}

/* Leave multicast group (revert to unicast-only for this socket). */
INT udp_leave_group(UH port, UW mcast_ip)
{
    (void)mcast_ip;
    for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
        if (udp_socks[i].active && udp_socks[i].port == port) {
            udp_socks[i].mcast_ip = 0;
            return 0;
        }
    }
    return -1;
}

static void udp_input(const IP_HDR *ip, const UB *seg, INT seg_len)
{
    if (seg_len < (INT)sizeof(UDP_HDR)) return;

    const UDP_HDR *udp   = (const UDP_HDR *)seg;
    UH udp_len  = ntohs(udp->length);
    if (udp_len < 8 || (INT)udp_len > seg_len) return;

    UH dst_port = ntohs(udp->dst_port);
    UH src_port = ntohs(udp->src_port);
    const UB *data   = seg + sizeof(UDP_HDR);
    UH data_len      = (UH)(udp_len - 8);

    net_rx_udp++;

    for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
        if (!udp_socks[i].active || udp_socks[i].port != dst_port) continue;
        /* If socket joined a multicast group, only accept packets to that group */
        if (udp_socks[i].mcast_ip != 0 && udp_socks[i].mcast_ip != ip->dst) continue;
        udp_socks[i].fn(ip->src, src_port, data, data_len);
        return;
    }
}

#if PK_NOSW_ACTIVE
static INT udp_send_nosw(UW dst_ip, UH src_port, UH dst_port,
                         const UB *data, UH data_len);

/* pk_nosw.h: udp_buf and tx_buf (ip_send) are shared by every sender, and
 * the hosted link layer has static buffers of its own */
INT udp_send(UW dst_ip, UH src_port, UH dst_port,
             const UB *data, UH data_len)
{
    PK_NOSW_ENTER();
    INT rc = udp_send_nosw(dst_ip, src_port, dst_port, data, data_len);
    PK_NOSW_LEAVE();
    return rc;
}

static INT udp_send_nosw(UW dst_ip, UH src_port, UH dst_port,
                         const UB *data, UH data_len)
#else
INT udp_send(UW dst_ip, UH src_port, UH dst_port,
             const UB *data, UH data_len)
#endif
{
    if (data_len > 1400) return -1;

    static UB udp_buf[1408];
    UDP_HDR *udp = (UDP_HDR *)udp_buf;
    UH udp_len   = (UH)(8 + data_len);

    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length   = htons(udp_len);
    udp->checksum = 0;              /* optional for IPv4 — 0 = disabled */

    for (UH i = 0; i < data_len; i++) udp_buf[8 + i] = data[i];

    INT r = ip_send(dst_ip, IP_PROTO_UDP, udp_buf, udp_len);
    if (r == 0) net_tx_udp++;

    /* Multicast software loopback: deliver locally to any joined socket */
    if (is_mcast(dst_ip)) {
        for (INT i = 0; i < UDP_MAX_SOCKS; i++) {
            if (udp_socks[i].active       &&
                udp_socks[i].port     == dst_port &&
                udp_socks[i].mcast_ip == dst_ip) {
                udp_socks[i].fn(NET_MY_IP, src_port, data, data_len);
            }
        }
        return 0;   /* multicast always succeeds locally */
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* DNS client (A-record lookup via NET_DNS_IP:53)                     */
/* ------------------------------------------------------------------ */

#define DNS_PORT     53
#define DNS_SRC_PORT 5300

static ID  dns_sem    = 0;
static UW  dns_result = 0;
static UB  dns_ok     = 0;
static UH  dns_id     = 0x1234;     /* ID of the query being waited for */

/*
 * Encode "google.com" → \x06google\x03com\x00
 * Returns bytes written, or -1 on error.
 */
static INT dns_encode_name(const char *name, UB *out, INT maxlen)
{
    INT pos = 0;
    while (*name) {
        const char *dot = name;
        while (*dot && *dot != '.') dot++;
        INT n = (INT)(dot - name);
        if (n == 0 || n > 63 || pos + 1 + n + 1 >= maxlen) return -1;
        out[pos++] = (UB)n;
        for (INT i = 0; i < n; i++) out[pos++] = (UB)name[i];
        name = dot;
        if (*name == '.') name++;
    }
    out[pos++] = 0;     /* root label */
    return pos;
}

/*
 * Skip a DNS name field (labels or compressed pointer).
 * Returns new position, or -1 on error.
 */
static INT dns_skip_name(const UB *d, INT pos, INT len)
{
    while (pos < len) {
        UB b = d[pos];
        if (b == 0)              return pos + 1;
        if ((b & 0xC0) == 0xC0) return pos + 2;   /* compressed pointer */
        pos += 1 + b;
    }
    return -1;
}

/* UDP callback: receives DNS response on port DNS_SRC_PORT */
static void dns_recv_cb(UW src_ip, UH src_port,
                        const UB *data, UH dlen)
{
    (void)src_ip; (void)src_port;

    /* a late answer to an earlier query is not this query's answer */
    if (dlen < 12 || (UH)((data[0] << 8) | data[1]) != dns_id) return;

    {
        UH flags   = (UH)((data[2] << 8) | data[3]);
        UH ancount = (UH)((data[6] << 8) | data[7]);

        /* QR=1 (response) and RCODE=0 (no error) */
        if ((flags & 0x8000) && !(flags & 0x000F) && ancount > 0) {
            INT pos = dns_skip_name(data, 12, dlen); /* skip QNAME */
            if (pos >= 0 && pos + 4 <= dlen) {
                pos += 4;   /* skip QTYPE + QCLASS */

                for (UH i = 0; i < ancount && pos < dlen; i++) {
                    pos = dns_skip_name(data, pos, dlen);
                    if (pos < 0 || pos + 10 > dlen) break;
                    UH rtype = (UH)((data[pos]  << 8) | data[pos+1]);
                    UH rdlen = (UH)((data[pos+8] << 8) | data[pos+9]);
                    pos += 10;
                    if (rtype == 1 && rdlen == 4 && pos + 4 <= dlen) {
                        /* A record: wire bytes [a][b][c][d] */
                        dns_result = IP4(data[pos], data[pos+1],
                                         data[pos+2], data[pos+3]);
                        dns_ok = 1;
                        break;
                    }
                    pos += rdlen;
                }
            }
        }
    }
    tk_sig_sem(dns_sem, 1);
}

INT dns_query(const char *hostname, UW *out_ip)
{
    if (!dns_sem) return -1;

    static UB qbuf[256];
    /* DNS header */
    dns_id++;                      /* from here on an earlier answer is ignored */
    while (tk_wai_sem(dns_sem, 1, TMO_POL) == E_OK) ;   /* and its wakeup dropped */
    qbuf[0]=(UB)(dns_id >> 8); qbuf[1]=(UB)dns_id;
    qbuf[2]=0x01; qbuf[3]=0x00;    /* Flags: QR=0, RD=1 */
    qbuf[4]=0x00; qbuf[5]=0x01;    /* QDCOUNT=1 */
    qbuf[6]=0x00; qbuf[7]=0x00;    /* ANCOUNT=0 */
    qbuf[8]=0x00; qbuf[9]=0x00;    /* NSCOUNT=0 */
    qbuf[10]=0x00; qbuf[11]=0x00;  /* ARCOUNT=0 */

    INT name_len = dns_encode_name(hostname, qbuf + 12, (INT)sizeof(qbuf) - 16);
    if (name_len < 0) return -1;
    INT pos = 12 + name_len;
    qbuf[pos++] = 0x00; qbuf[pos++] = 0x01;  /* QTYPE  = A  */
    qbuf[pos++] = 0x00; qbuf[pos++] = 0x01;  /* QCLASS = IN */

    dns_ok     = 0;
    dns_result = 0;

    /* Retry up to 5× if ARP for DNS server not yet resolved */
    INT r = -1;
    for (INT retry = 0; retry < 5; retry++) {
        r = udp_send(NET_DNS_IP, DNS_SRC_PORT, DNS_PORT, qbuf, (UH)pos);
        if (r == 0) break;
        tk_dly_tsk(200);    /* yield so net_task can process ARP reply */
    }
    if (r < 0) return r;

    /* Block up to 3 s for response */
    ER er = tk_wai_sem(dns_sem, 1, 3000);
    if (er != E_OK) return -1;

    if (dns_ok) { *out_ip = dns_result; return 0; }
    return -1;
}

/* ------------------------------------------------------------------ */
/* ICMP                                                                */
/* ------------------------------------------------------------------ */

#define PING_DATA_LEN  48

static UH ping_seq_ctr = 1;

INT icmp_ping(UW dst_ip, UH id, UH seq)
{
    /* Build ICMP echo request in a local buffer */
    static UB icmp_buf[sizeof(ICMP_HDR) + PING_DATA_LEN];
    ICMP_HDR *icmp = (ICMP_HDR *)icmp_buf;

    PK_NOSW_ENTER();                 /* pk_nosw.h: icmp_buf */
    icmp->type = ICMP_ECHO_REQ;
    icmp->code = 0;
    icmp->csum = 0;
    icmp->id   = htons(id);
    icmp->seq  = htons(seq);

    /* Fill data */
    UB *data = icmp_buf + sizeof(ICMP_HDR);
    for (INT i = 0; i < PING_DATA_LEN; i++) data[i] = (UB)i;

    icmp->csum = ip_cksum(icmp_buf, (INT)sizeof(icmp_buf));

    INT r = ip_send(dst_ip, IP_PROTO_ICMP,
                    icmp_buf, (UH)sizeof(icmp_buf));
    if (r == 0) net_tx_icmp++;
    PK_NOSW_LEAVE();
    return r;
}

static void icmp_send_reply(const IP_HDR *req_ip, const ICMP_HDR *req_icmp,
                            const UB *req_data, UH data_len,
                            const UB *eth_src_mac)
{
    PK_NOSW_ENTER();                 /* pk_nosw.h: icmp_buf and tx_buf */
    static UB icmp_buf[sizeof(ICMP_HDR) + 128];
    ICMP_HDR *rep = (ICMP_HDR *)icmp_buf;

    rep->type = ICMP_ECHO_REP;
    rep->code = 0;
    rep->csum = 0;
    rep->id   = req_icmp->id;
    rep->seq  = req_icmp->seq;

    UH plen = data_len;
    if (plen > 128) plen = 128;
    UB *repdata = icmp_buf + sizeof(ICMP_HDR);
    for (UH i = 0; i < plen; i++) repdata[i] = req_data[i];

    UH icmp_len = (UH)(sizeof(ICMP_HDR) + plen);
    rep->csum = ip_cksum(icmp_buf, icmp_len);

    /* Build the reply using the original src MAC directly for speed */
    ETH_HDR *eth = (ETH_HDR *)tx_buf;
    IP_HDR  *ip  = (IP_HDR  *)(tx_buf + sizeof(ETH_HDR));

    for (INT i = 0; i < 6; i++) { eth->dst[i] = eth_src_mac[i]; eth->src[i] = my_mac[i]; }
    eth->type = ETH_TYPE_IP;

    ip->vhl   = 0x45;
    ip->tos   = 0;
    ip->len   = htons((UH)(20 + icmp_len));
    ip->id    = htons(ip_id_ctr++);
    ip->frag  = 0;
    ip->ttl   = 64;
    ip->proto = IP_PROTO_ICMP;
    ip->csum  = 0;
    ip->src   = NET_MY_IP;
    ip->dst   = req_ip->src;
    ip->csum  = ip_cksum(ip, 20);

    UB *payload = tx_buf + sizeof(ETH_HDR) + 20;
    for (UH i = 0; i < icmp_len; i++) payload[i] = icmp_buf[i];

    rtl8139_send(tx_buf, (UH)(sizeof(ETH_HDR) + 20 + icmp_len));
    PK_NOSW_LEAVE();
}

static void icmp_input(const UB *frame, const IP_HDR *ip,
                       const UB *icmp_raw, INT icmp_len)
{
    if (icmp_len < (INT)sizeof(ICMP_HDR)) return;

    const ICMP_HDR *icmp = (const ICMP_HDR *)icmp_raw;
    const UB *data       = icmp_raw + sizeof(ICMP_HDR);
    UH  dlen             = (UH)(icmp_len - (INT)sizeof(ICMP_HDR));

    /* Verify checksum */
    if (ip_cksum(icmp_raw, icmp_len) != 0) {
        ns_puts("[icmp] bad checksum\r\n");
        return;
    }

    if (icmp->type == ICMP_ECHO_REQ) {
        /* Send echo reply */
        const ETH_HDR *eth = (const ETH_HDR *)frame;
        icmp_send_reply(ip, icmp, data, dlen, eth->src);
        net_rx_icmp_req++;
        ns_puts("[icmp] echo request from "); ns_puts(ip_str(ip->src));
        ns_puts(" → replied\r\n");

    } else if (icmp->type == ICMP_ECHO_REP) {
        /* Echo reply: this is what ping receives */
        net_rx_icmp_rep++;
        ns_puts("[icmp] echo REPLY from "); ns_puts(ip_str(ip->src));
        ns_puts("  id="); ns_putdec(ntohs(icmp->id));
        ns_puts("  seq="); ns_putdec(ntohs(icmp->seq));
        ns_puts("\r\n");
    }
}

/* ------------------------------------------------------------------ */
/* IP input                                                            */
/* ------------------------------------------------------------------ */

volatile UW net_ip_in        = 0;
volatile UW net_ip_drop_size  = 0;
volatile UW net_ip_drop_vhl   = 0;
volatile UW net_ip_drop_csum  = 0;
volatile UW net_ip_drop_dst   = 0;

static void ip_input(const UB *frame, INT len)
{
    net_ip_in++;
    if (len < (INT)(sizeof(ETH_HDR) + sizeof(IP_HDR))) { net_ip_drop_size++; return; }

    const IP_HDR *ip = (const IP_HDR *)(frame + sizeof(ETH_HDR));

    /* Only handle IPv4, 20-byte header */
    if ((ip->vhl >> 4) != 4)  { net_ip_drop_vhl++; return; }
    if ((ip->vhl & 0xF) != 5) { net_ip_drop_vhl++; return; }  /* no options */

    /* Verify header checksum */
    if (ip_cksum(ip, 20) != 0) {
        net_ip_drop_csum++;
        ns_puts("[ip] bad checksum\r\n");
        return;
    }

    /* Only accept packets addressed to us, broadcast, or joined multicast.
     * Accept both subnet broadcast (NET_BCAST) and limited broadcast (255.255.255.255)
     * so kloader's KLRQ packets reach kserve in all network configurations. */
    if (ip->dst != NET_MY_IP
     && ip->dst != NET_BCAST
     && ip->dst != IP4(255,255,255,255)
     && !is_mcast(ip->dst)) { net_ip_drop_dst++; return; }

    UH  ip_total = ntohs(ip->len);
    INT payload_off = (INT)(sizeof(ETH_HDR) + 20);
    INT payload_len = (INT)ip_total - 20;
    if (payload_len <= 0 || payload_off + payload_len > len) return;

    if      (ip->proto == IP_PROTO_ICMP) {
        icmp_input(frame, ip, frame + payload_off, payload_len);
    } else if (ip->proto == IP_PROTO_UDP) {
        udp_input(ip, frame + payload_off, payload_len);
    } else if (ip->proto == IP_PROTO_TCP) {
        tcp_input(ip, frame + payload_off, payload_len);
    }
}

/* ------------------------------------------------------------------ */
/* Ethernet input dispatcher                                           */
/* ------------------------------------------------------------------ */

volatile UW net_eth_in        = 0;
volatile UW net_eth_drop_short = 0;
volatile UW net_eth_unknown   = 0;

void eth_input(const UB *frame, INT len)
{
    net_eth_in++;
    if (len < (INT)sizeof(ETH_HDR)) { net_eth_drop_short++; return; }

    const ETH_HDR *eth = (const ETH_HDR *)frame;
    UH type = eth->type;

    if      (type == ETH_TYPE_ARP) arp_input(frame, len);
    else if (type == ETH_TYPE_IP)  ip_input(frame, len);
    else net_eth_unknown++;
}

/* ------------------------------------------------------------------ */
/* Startup                                                             */
/* ------------------------------------------------------------------ */

void netstack_start(void)
{
    /* Get our MAC from the NIC */
    rtl8139_get_mac(my_mac);

    /* Create DNS semaphore and register receive port */
    {
        T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                      .isemcnt = 0, .maxsem = 1 };
        dns_sem = tk_cre_sem(&cs);
    }
    udp_bind(DNS_SRC_PORT, dns_recv_cb);

    /* Send ARP request to discover gateway (10.0.2.2).
     * QEMU's virtual switch will respond with the gateway's MAC,
     * populating the ARP table before the user sends any pings. */
    ns_puts("[net] Sending ARP request for gateway ");
    ns_puts(ip_str(NET_GW_IP));
    ns_puts(" and DNS ");
    ns_puts(ip_str(NET_DNS_IP));
    ns_puts("\r\n");
    arp_request(NET_GW_IP);
    arp_request(NET_DNS_IP);
}

/* ------------------------------------------------------------------ */
/* Shell-accessible ping helper                                        */
/* ------------------------------------------------------------------ */

/*
 * Called from shell task.  Sends one ICMP echo request to dst_ip.
 * Returns  0: sent OK
 *         -1: ARP not resolved (ARP request sent, retry in ~1s)
 */
INT icmp_ping_shell(UW dst_ip)
{
    return icmp_ping(dst_ip, 0x5000, ping_seq_ctr++);
}

#ifdef _TK_HOSTED_LIBC_
/* ------------------------------------------------------------------ */
/* N2 `nodes onlink`: next_hop for the cluster's addresses. A wide id's */
/* address uses the third byte (pk_node_ip: 300 is 10.1.1.44), so with  */
/* the /24 a wide node sent its unicast to a narrow peer (10.1.0.x) to  */
/* the gateway, whose ARP never resolves: dropped without a word, while */
/* wide to wide (10.1.1.x) passed ([n2-mix] X3 snow@4/44, audit-149).   */
/* Checks: wide<->narrow and wide<->wide and narrow<->narrow are on-link;*/
/* outside 10.1/16 the /24 and the gateway stay (QEMU's 10.0.2.x).      */
/* ------------------------------------------------------------------ */
INT net_onlink_self_test(void (*emit)(const char *))
{
    void (*say)(const char *) = emit ? emit : ns_puts;
    UW bad = 0;
    PK_NOSW_ENTER();                 /* net_my_ip is borrowed: no send in between */
    UW saved = net_my_ip;
    net_my_ip = pk_node_ip(299);     /* 10.1.1.44 */
    if (next_hop(pk_node_ip(3))   != pk_node_ip(3))   bad |= 1u << 0;
    if (next_hop(pk_node_ip(259)) != pk_node_ip(259)) bad |= 1u << 1;
    net_my_ip = pk_node_ip(3);       /* 10.1.0.4 */
    if (next_hop(pk_node_ip(299)) != pk_node_ip(299)) bad |= 1u << 2;
    if (next_hop(pk_node_ip(43))  != pk_node_ip(43))  bad |= 1u << 3;
    if (next_hop(IP4(10,2,0,4))   != NET_GW_IP)       bad |= 1u << 4;
    if (next_hop(IP4(192,168,10,2)) != NET_GW_IP)     bad |= 1u << 5;
    net_my_ip = IP4(10,0,2,15);      /* QEMU user-mode */
    if (next_hop(IP4(10,0,2,2))   != IP4(10,0,2,2))   bad |= 1u << 6;
    if (next_hop(IP4(10,0,5,1))   != NET_GW_IP)       bad |= 1u << 7;
    /* audit-150: the self must be in 10.1/16 too, not only the destination */
    if (next_hop(pk_node_ip(3))   != NET_GW_IP)       bad |= 1u << 8;
    net_my_ip = saved;
    PK_NOSW_LEAVE();
    static const char *const what[9] = {
        "wide self to a narrow peer goes to the gateway",
        "wide self to a wide peer goes to the gateway",
        "narrow self to a wide peer goes to the gateway",
        "narrow self to a narrow peer goes to the gateway",
        "10.2.0.4 (outside 10.1/16) is taken as on-link",
        "192.168.10.2 is taken as on-link",
        "QEMU's 10.0.2.2 lost its /24",
        "10.0.5.1 is taken as on-link (the /16 is for 10.1 only)",
        "self 10.0.2.15 to 10.1.0.4 is taken as on-link (the self is outside 10.1/16)" };
    for (INT i = 0; i < 9; i++)
        if (bad & (1u << i)) { say("[onlink] FAIL "); say(what[i]); say("\r\n"); }
    say(bad ? "[onlink] RED\r\n" : "[onlink] PASS (10.1/16 is on-link, the /24 elsewhere)\r\n");
    return bad ? 1 : 0;
}
#endif
