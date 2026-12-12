/*
 *  netstack.h (x86)
 *  Ethernet + ARP + IP + ICMP + UDP + DNS stack for p-kernel
 *
 *  Network configuration (QEMU user networking):
 *    My IP  : 10.0.2.15
 *    Gateway: 10.0.2.2
 *    DNS    : 10.0.2.3
 *    Netmask: 255.255.255.0
 */

#pragma once
#include "kernel.h"

/* ------------------------------------------------------------------ */
/* IP address helpers                                                  */
/* ------------------------------------------------------------------ */

/*
 * IP4 - construct an IP address as a UW in the form that appears when
 * reading a network-order field as a little-endian UW on x86.
 * Packet bytes: [a][b][c][d]  →  UW = d<<24 | c<<16 | b<<8 | a
 */
#define IP4(a,b,c,d)  ((UW)(((UW)(UB)(d)<<24)|((UW)(UB)(c)<<16)|((UW)(UB)(b)<<8)|(UW)(UB)(a)))

/* My IP — set at init time by drpc_init(); default = QEMU user-mode IP.
 * All code can use NET_MY_IP as before; it now resolves to the variable. */
extern UW net_my_ip;
#define NET_MY_IP    net_my_ip

/* QEMU user-mode network defaults */
#define NET_GW_IP    IP4(10,  0, 2,  2)
#define NET_DNS_IP   IP4(10,  0, 2,  3)
#define NET_NETMASK  IP4(255,255,255, 0)
#define NET_BCAST    IP4(10,  0, 2,255)

/* Byte-order helpers (host ↔ network) */
static inline UH htons(UH v) { return (UH)((v >> 8) | (v << 8)); }
static inline UW htonl(UW v)
{
    return ((v & 0x000000FF) << 24) | ((v & 0x0000FF00) << 8)
         | ((v & 0x00FF0000) >> 8)  | ((v & 0xFF000000) >> 24);
}
#define ntohs htons
#define ntohl htonl

/* ------------------------------------------------------------------ */
/* Packet header structs (all packed, network byte order)             */
/* ------------------------------------------------------------------ */

typedef struct {
    UB  dst[6];
    UB  src[6];
    UH  type;           /* htons: 0x0800=IP, 0x0806=ARP */
} __attribute__((packed)) ETH_HDR;

#define ETH_TYPE_IP   htons(0x0800)
#define ETH_TYPE_ARP  htons(0x0806)

typedef struct {
    UH  htype;          /* htons(1) = Ethernet */
    UH  ptype;          /* htons(0x0800) = IPv4 */
    UB  hlen;           /* 6 */
    UB  plen;           /* 4 */
    UH  oper;           /* htons(1)=request, htons(2)=reply */
    UB  sha[6];         /* sender MAC */
    UW  spa;            /* sender IP (IP4 format) */
    UB  tha[6];         /* target MAC */
    UW  tpa;            /* target IP (IP4 format) */
} __attribute__((packed)) ARP_PKT;

typedef struct {
    UB  vhl;            /* 0x45 = version4 + 20-byte header */
    UB  tos;
    UH  len;            /* total length including header (htons) */
    UH  id;             /* htons */
    UH  frag;           /* flags + fragment offset */
    UB  ttl;
    UB  proto;          /* 1=ICMP, 6=TCP, 17=UDP */
    UH  csum;           /* IP header checksum */
    UW  src;            /* source IP (IP4 format) */
    UW  dst;            /* destination IP (IP4 format) */
} __attribute__((packed)) IP_HDR;

#define IP_PROTO_ICMP  1
#define IP_PROTO_TCP   6
#define IP_PROTO_UDP   17

typedef struct {
    UB  type;           /* 8=echo request, 0=echo reply */
    UB  code;
    UH  csum;
    UH  id;             /* htons */
    UH  seq;            /* htons */
    /* followed by data */
} __attribute__((packed)) ICMP_HDR;

#define ICMP_ECHO_REQ  8
#define ICMP_ECHO_REP  0

typedef struct {
    UH  src_port;   /* htons */
    UH  dst_port;   /* htons */
    UW  seq;        /* htonl: sequence number          */
    UW  ack_seq;    /* htonl: acknowledgment number    */
    UB  data_off;   /* high nibble = header len /4     */
    UB  flags;      /* TCP_FIN|SYN|RST|PSH|ACK         */
    UH  window;     /* htons: receive window           */
    UH  checksum;
    UH  urgent;
} __attribute__((packed)) TCP_HDR;

#define TCP_FIN  0x01
#define TCP_SYN  0x02
#define TCP_RST  0x04
#define TCP_PSH  0x08
#define TCP_ACK  0x10

/* TCP connection states */
#define TCP_CLOSED       0
#define TCP_SYN_SENT     1
#define TCP_ESTABLISHED  2
#define TCP_CLOSE_WAIT   3   /* received FIN, need to send ours */
#define TCP_FIN_WAIT_1   4   /* sent FIN, waiting for ACK       */
#define TCP_FIN_WAIT_2   5   /* ACK received, waiting for FIN   */
#define TCP_LAST_ACK     6   /* sent FIN in CLOSE_WAIT, wait ACK*/
#define TCP_CLOSED_RST   7   /* aborted by RST                  */

/* Opaque connection handle */
typedef struct tcp_conn TCP_CONN;

typedef struct {
    UH  src_port;       /* htons */
    UH  dst_port;       /* htons */
    UH  length;         /* header + data, htons */
    UH  checksum;       /* 0 = disabled (optional for IPv4) */
    /* followed by data */
} __attribute__((packed)) UDP_HDR;

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

/* Format IP address as dotted decimal (static buffer, not reentrant) */
const char *ip_str(UW ip);

/* Process received Ethernet frame (called from net_task) */
void eth_input(const UB *frame, INT len);

/* Send ARP request for target IP and seed ARP table for gateway */
void netstack_start(void);

/* Send ICMP echo request. Returns 0 if sent, -1 if ARP not resolved */
INT icmp_ping(UW dst_ip, UH id, UH seq);

/* Look up ARP table. Returns 1 if found and mac_out filled. */
INT arp_lookup(UW ip, UB mac_out[6]);

/* Manually add an IP→MAC mapping (e.g. for kloader which has no ARP responder) */
void arp_seed(UW ip, const UB mac[6]);

/* Send ARP request for given IP */
void arp_request(UW target_ip);

/* Dump the ARP table to the kernel console (for `arp` shell command) */
void arp_dump(void);

/*
 * TCP client API
 *
 * tcp_connect  – SYN handshake; blocks up to 10 s; fills *out on success
 * tcp_write    – send data (call only when ESTABLISHED)
 * tcp_read     – receive data; blocks up to timeout_ms; 0 = connection closed
 * tcp_close    – send FIN and wait for the peer's FIN
 * tcp_free     – release the connection slot (call after tcp_close)
 */
INT  tcp_connect(UW ip, UH port, TCP_CONN **out);
INT  tcp_write(TCP_CONN *c, const UB *data, UH len);
INT  tcp_read(TCP_CONN *c, UB *buf, INT maxlen, INT timeout_ms);
void tcp_close(TCP_CONN *c);
void tcp_free(TCP_CONN *c);

/* UDP receive callback: called from net_task when a datagram arrives */
typedef void (*udp_recv_fn)(UW src_ip, UH src_port, const UB *data, UH len);

/* Bind a local UDP port to a callback. Returns 0 on success. */
INT udp_bind(UH port, udp_recv_fn fn);

/* Join / leave a UDP multicast group on a previously bound port.
 * join_group: marks socket so it receives packets to mcast_ip:port.
 * leave_group: reverts to unicast-only. Returns 0 on success, -1 if not bound. */
INT udp_join_group(UH port, UW mcast_ip);
INT udp_leave_group(UH port, UW mcast_ip);

/*
 * Send a UDP datagram.
 * For unicast: returns 0 on success, -1 if ARP not resolved.
 * For multicast (224-239.x.x.x): always succeeds; also does software loopback
 * to any local socket that joined the same group.
 */
INT udp_send(UW dst_ip, UH src_port, UH dst_port, const UB *data, UH data_len);

/*
 * DNS A-record lookup.
 * Sends a query to NET_DNS_IP:53 and blocks up to 3 s.
 * Returns 0 and fills *out_ip on success, -1 on timeout/NXDOMAIN.
 */
INT dns_query(const char *hostname, UW *out_ip);

/* Stats */
extern volatile UW net_rx_arp;
extern volatile UW net_rx_icmp_req;
extern volatile UW net_rx_icmp_rep;
extern volatile UW net_tx_arp;
extern volatile UW net_tx_icmp;
extern volatile UW net_rx_udp;
extern volatile UW net_tx_udp;
extern volatile UW net_rx_tcp;
extern volatile UW net_tx_tcp;
