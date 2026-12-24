/*
 *  net_ssy.c (x86)
 *  Network subsystem — ssid=1
 *
 *  Responsibilities:
 *    - UDP socket pool: bind / send / recv / join_group / leave_group
 *    - TCP connection pool: connect / write / read / close
 *    - Per-socket owner-task tracking → auto-close on task exit
 *
 *  Registered with tk_def_ssy(NET_SSID, &net_dssy).
 *  syscall_dispatch() calls knl_svc_ientry(&pk, fncd) for 0x200-0x2FF;
 *  the kernel routes that to net_svchdr() here.
 *
 *  cleanupfn (net_cleanupfn) is called by knl_ssy_cleanup() when any
 *  task exits, so sockets are released even if the task forgot to close.
 */

#include "kernel.h"
#include "task.h"
#include "p_syscall.h"
#include "netstack.h"
#include "vfs.h"
#include "pk_nosw.h"
#include "net_ssy.h"
#include "user_range.h"   /* ISO-USERPTR: the packets and buffers are ring-3 pointers */
#include <syscall.h>
#include <tmonitor.h>

/* ------------------------------------------------------------------ */
/* UDP socket pool                                                      */
/* ------------------------------------------------------------------ */

#define UDP_BIND_MAX    4
#define UDP_RECV_BUFSZ  512
#define UDP_QUEUE_MAX   8       /* datagrams a socket keeps until they are read */

typedef struct {
    UW   src_ip;
    UH   src_port;
    UH   len;
    UB   data[UDP_RECV_BUFSZ];
} UDP_DGRAM;

typedef struct {
    UH   port;
    UB   in_use;
    ID   owner_tid;         /* task that called SYS_UDP_BIND          */
    ID   rx_sem;            /* semaphore: count = packets waiting      */
    UB   head;              /* oldest datagram in q[]                 */
    UB   count;             /* datagrams in q[]                       */
    UDP_DGRAM q[UDP_QUEUE_MAX];
} USR_UDP_SLOT;

static USR_UDP_SLOT usr_udp[UDP_BIND_MAX];

IMPORT ID user_proc_of(ID tid);     /* syscall.c */

/* A socket or connection belongs to the program whose task opened it */
static BOOL net_mine(ID owner_tid)
{
    return user_proc_of(owner_tid) == user_proc_of(knl_ctxtsk->tskid);
}

/* The slot of a port the calling program bound, -1 = none */
static INT udp_slot(UH port)
{
    for (INT i = 0; i < UDP_BIND_MAX; i++)
        if (usr_udp[i].in_use && usr_udp[i].port == port)
            return net_mine(usr_udp[i].owner_tid) ? i : -1;
    return -1;
}

/* One receive callback per slot (each captures its slot index).
 * A full queue drops the NEW datagram, as a full socket buffer does elsewhere:
 * what is already queued stays whole and in order. */
static void usr_udp_rx(INT slot, UW src_ip, UH src_port,
                        const UB *data, UH len)
{
    USR_UDP_SLOT *s = &usr_udp[slot];
    if (!s->in_use) return;
    if (len > UDP_RECV_BUFSZ) len = (UH)UDP_RECV_BUFSZ;
    PK_NOSW_ENTER();
    BOOL room = s->count < UDP_QUEUE_MAX;
    if (room) {
        UDP_DGRAM *d = &s->q[(s->head + s->count) % UDP_QUEUE_MAX];
        d->src_ip   = src_ip;
        d->src_port = src_port;
        d->len      = len;
        for (UH i = 0; i < len; i++) d->data[i] = data[i];
        s->count++;
    }
    PK_NOSW_LEAVE();
    if (room) tk_sig_sem(s->rx_sem, 1);
}

static void udp_rx0(UW i,UH p,const UB*d,UH l){usr_udp_rx(0,i,p,d,l);}
static void udp_rx1(UW i,UH p,const UB*d,UH l){usr_udp_rx(1,i,p,d,l);}
static void udp_rx2(UW i,UH p,const UB*d,UH l){usr_udp_rx(2,i,p,d,l);}
static void udp_rx3(UW i,UH p,const UB*d,UH l){usr_udp_rx(3,i,p,d,l);}

static const udp_recv_fn udp_cbs[UDP_BIND_MAX] = {
    udp_rx0, udp_rx1, udp_rx2, udp_rx3
};

/* ------------------------------------------------------------------ */
/* TCP connection pool                                                  */
/* ------------------------------------------------------------------ */

#define USR_TCP_MAX  4

typedef struct {
    TCP_CONN *conn;
    UB        busy;         /* 1 = connected, TCP_WAITING = a connect is waiting */
    ID        owner_tid;    /* task that called SYS_TCP_CONNECT       */
} USR_TCP_SLOT;
#define TCP_WAITING  2       /* only the connecting task may free it */

static USR_TCP_SLOT usr_tcp[USR_TCP_MAX];

/* ------------------------------------------------------------------ */
/* cleanupfn — called by knl_ssy_cleanup() when a task exits          */
/* ------------------------------------------------------------------ */

static void net_cleanupfn(ID tskid)
{
    /* Close all UDP sockets owned by this task */
    for (INT i = 0; i < UDP_BIND_MAX; i++) {
        if (usr_udp[i].in_use && usr_udp[i].owner_tid == tskid) {
            udp_bind(usr_udp[i].port, NULL);    /* unregister callback */
            tk_del_sem(usr_udp[i].rx_sem);
            usr_udp[i].in_use = 0;
        }
    }
    /* Close all TCP connections owned by this task */
    for (INT i = 0; i < USR_TCP_MAX; i++) {
        if (usr_tcp[i].busy && usr_tcp[i].owner_tid == tskid) {
            /* conn is set as soon as the connect starts, so a task killed
             * while it waits for the peer does not leak its connection */
            if (usr_tcp[i].conn != NULL) {
                tcp_close(usr_tcp[i].conn);
                tcp_free(usr_tcp[i].conn);
                usr_tcp[i].conn = NULL;
            }
            usr_tcp[i].busy = 0;
        }
    }
}

/* ------------------------------------------------------------------ */
/* svchdr dispatcher — handles 0x200..0x2FF                           */
/* ------------------------------------------------------------------ */

static W net_dispatch(W nr, W arg0, W arg1, W arg2)
{
    switch (nr) {

    /* --- UDP -------------------------------------------------------- */

    case SYS_UDP_BIND: {
        UH port = (UH)(UW)arg0;

        INT slot = -1;
        for (INT i = 0; i < UDP_BIND_MAX; i++) {
            if (!usr_udp[i].in_use) { slot = i; break; }
        }
        if (slot < 0) return -1;

        T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                      .isemcnt = 0, .maxsem = UDP_QUEUE_MAX };
        ID sem = tk_cre_sem(&cs);
        if (sem < E_OK) return -1;

        if (udp_bind(port, udp_cbs[slot]) != 0) {
            tk_del_sem(sem);
            return -1;
        }

        usr_udp[slot].port      = port;
        usr_udp[slot].rx_sem    = sem;
        usr_udp[slot].head      = 0;
        usr_udp[slot].count     = 0;
        usr_udp[slot].owner_tid = knl_ctxtsk->tskid;
        usr_udp[slot].in_use    = 1;
        return 0;
    }

    case SYS_UDP_SEND: {
        PK_UDP_SEND *pk = (PK_UDP_SEND *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;
        PK_UDP_SEND k = *pk;            /* once: ring 3 can change *pk */
        if (k.len && !user_range_ok((const void *)(UW)k.buf_ptr, k.len))
            return -1;
        return udp_send(k.dst_ip, k.src_port, k.dst_port,
                        (const UB *)k.buf_ptr, k.len);
    }

    case SYS_UDP_RECV: {
        PK_UDP_RECV *pk = (PK_UDP_RECV *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;
        /* read once: another task of the program can change *pk during the
         * wait, and the buffer checked must be the buffer written */
        UB *dst    = (UB *)(UW)pk->buf_ptr;
        UH  buflen = pk->buflen;
        if (!user_range_ok(dst, buflen)) return -1;

        INT slot = udp_slot(pk->port);
        if (slot < 0) return -1;
        USR_UDP_SLOT *s = &usr_udp[slot];

        ER er = tk_wai_sem(s->rx_sem, 1, (TMO)pk->timeout_ms);
        if (er != E_OK) return (W)er;

        /* oldest first; an open socket has one datagram per semaphore count */
        W ret = -1;
        PK_NOSW_ENTER();
        if (s->in_use && s->count > 0) {
            const UDP_DGRAM *d = &s->q[s->head];
            UH dlen = d->len > buflen ? buflen : d->len;
            for (UH i = 0; i < dlen; i++) dst[i] = d->data[i];
            pk->src_ip   = d->src_ip;
            pk->src_port = d->src_port;
            pk->data_len = dlen;
            s->head = (UB)((s->head + 1) % UDP_QUEUE_MAX);
            s->count--;
            ret = (W)dlen;
        }
        PK_NOSW_LEAVE();
        return ret;
    }

    case SYS_UDP_JOIN_GROUP: {
        UH port     = (UH)(UW)arg0;
        UW mcast_ip = (UW)arg1;
        if (udp_slot(port) < 0) return -1;
        return (W)udp_join_group(port, mcast_ip);
    }

    case SYS_UDP_LEAVE_GROUP: {
        UH port     = (UH)(UW)arg0;
        UW mcast_ip = (UW)arg1;
        if (udp_slot(port) < 0) return -1;
        return (W)udp_leave_group(port, mcast_ip);
    }

    /* --- TCP -------------------------------------------------------- */

    case SYS_TCP_CONNECT: {
        PK_TCP_CONNECT *pk = (PK_TCP_CONNECT *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;

        /* Take the slot before the connect waits (up to 10 s): another task
         * must not get the same handle meanwhile. */
        INT slot = -1;
        PK_NOSW_ENTER();
        for (INT i = 0; i < USR_TCP_MAX; i++) {
            if (!usr_tcp[i].busy) {
                usr_tcp[i].busy      = TCP_WAITING;
                usr_tcp[i].conn      = NULL;
                usr_tcp[i].owner_tid = knl_ctxtsk->tskid;
                slot = i;
                break;
            }
        }
        PK_NOSW_LEAVE();
        if (slot < 0) return -1;

        if (tcp_connect(pk->dst_ip, pk->dst_port, &usr_tcp[slot].conn) < 0) {
            usr_tcp[slot].conn = NULL;
            usr_tcp[slot].busy = 0;
            return -1;
        }
        usr_tcp[slot].busy = 1;
        return slot;
    }

    case SYS_TCP_WRITE: {
        INT h = (INT)arg0;
        if (h < 0 || h >= USR_TCP_MAX || !usr_tcp[h].conn ||
            !net_mine(usr_tcp[h].owner_tid)) return -1;
        if (!user_range_ok((const void *)(UW)arg1, (UH)arg2)) return -1;
        return tcp_write(usr_tcp[h].conn, (const UB *)(UW)arg1, (UH)arg2);
    }

    case SYS_TCP_READ: {
        PK_TCP_READ *pk = (PK_TCP_READ *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;
        PK_TCP_READ k = *pk;            /* once: ring 3 can change *pk */
        if (k.buflen < 0 ||
            !user_range_ok((const void *)(UW)k.buf_ptr, (UW)k.buflen)) return -1;
        INT h = k.handle;
        if (h < 0 || h >= USR_TCP_MAX || !usr_tcp[h].conn ||
            !net_mine(usr_tcp[h].owner_tid)) return -1;
        return tcp_read(usr_tcp[h].conn, (UB *)(UW)k.buf_ptr,
                        k.buflen, k.timeout_ms);
    }

    case SYS_TCP_CLOSE: {
        INT h = (INT)arg0;
        if (h < 0 || h >= USR_TCP_MAX || !usr_tcp[h].conn ||
            usr_tcp[h].busy == TCP_WAITING ||
            !net_mine(usr_tcp[h].owner_tid)) return -1;
        tcp_close(usr_tcp[h].conn);
        tcp_free(usr_tcp[h].conn);
        usr_tcp[h].conn = NULL;
        usr_tcp[h].busy = 0;
        return 0;
    }

    /* --- Mount (FS stub — will move to fs_ssy when implemented) ---- */

    case SYS_MOUNT:
        return vfs_ready ? 0 : -1;

    case SYS_UMOUNT:
        return 0;

    default:
        return -1;
    }
}

static INT net_svchdr(void *pk_para, FN fncd)
{
    (void)fncd;
    NET_SVC_PKT *pk = (NET_SVC_PKT *)pk_para;
    return (INT)net_dispatch(pk->nr, pk->arg0, pk->arg1, pk->arg2);
}

/* ------------------------------------------------------------------ */
/* net_ssy_init — called from usermain before tasks start             */
/* ------------------------------------------------------------------ */

void net_ssy_init(void)
{
    for (INT i = 0; i < UDP_BIND_MAX; i++) usr_udp[i].in_use = 0;
    for (INT i = 0; i < USR_TCP_MAX;  i++) {
        usr_tcp[i].conn      = NULL;
        usr_tcp[i].busy      = 0;
        usr_tcp[i].owner_tid = 0;
    }

    T_DSSY dssy;
    dssy.ssyatr    = TA_NULL;
    dssy.ssypri    = 1;
    dssy.svchdr    = (FP)net_svchdr;
    dssy.breakfn   = NULL;
    dssy.startupfn = NULL;
    dssy.cleanupfn = (FP)net_cleanupfn;
    dssy.eventfn   = NULL;
    dssy.resblksz  = 0;

    ER er = tk_def_ssy(NET_SSID, &dssy);
    if (er == E_OK)
        tm_putstring((UB *)"[net_ssy] registered (ssid=1)\r\n");
    else
        tm_putstring((UB *)"[net_ssy] tk_def_ssy FAILED\r\n");
}
