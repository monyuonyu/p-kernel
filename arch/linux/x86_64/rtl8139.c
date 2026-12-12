/*
 *  arch/linux/aarch64/rtl8139.c
 *
 *  T-Kernel-side shim implementing the rtl8139.h surface in terms of
 *  AF_UNIX sockets (see net_unix.c). From the netstack's perspective
 *  this driver behaves like a real NIC — accepts frames, delivers
 *  received ones via eth_input, exposes a MAC.
 *
 *  No interrupts. The companion net_task polls rtl8139_recv at
 *  ~100 Hz via tk_dly_tsk(1); SIGALRM keeps the poll cadence in step
 *  with wall clock.
 */

#include "kernel.h"
#include "rtl8139.h"

/* Forward declarations of the POSIX-side backend (in net_unix.c).
 * Types are plain ABI-compatible C, no T-Kernel headers needed. */
extern int arch_linux_net_init(void);
extern int arch_linux_net_send(const void *frame, int len);
extern int arch_linux_net_recv(void *buf, int maxlen);
extern int arch_linux_net_node_id(void);

EXPORT volatile UW  rtl_rx_count   = 0;
EXPORT volatile UW  rtl_tx_count   = 0;
EXPORT volatile INT rtl_initialized = 0;

static ID  rtl_rx_sem = -1;        /* unused on Linux; kept for ABI */
static INT my_node_id = 1;

EXPORT ER rtl8139_init(ID rx_sem)
{
    INT n = arch_linux_net_init();
    if (n < 0) return E_NOEXS;
    my_node_id      = n;
    rtl_rx_sem      = rx_sem;
    rtl_initialized = 1;
    return E_OK;
}

EXPORT ER rtl8139_send(const UB *data, UH len)
{
    if (!rtl_initialized) return E_NOEXS;
    if (arch_linux_net_send(data, (int)len) < 0) return E_IO;
    rtl_tx_count++;
    return E_OK;
}

EXPORT INT rtl8139_recv(UB *buf, INT maxlen)
{
    if (!rtl_initialized) return 0;
    INT n = arch_linux_net_recv(buf, maxlen);
    if (n > 0) rtl_rx_count++;
    return n;
}

EXPORT void rtl8139_get_mac(UB mac[6])
{
    /* Cluster convention: 52:54:00:00:00:0N → distributed node N.
     * netstack interprets this and joins the swarm in DRPC/SWIM mode.
     * If init never happened we fall through to a known-good single-
     * node MAC. */
    mac[0] = 0x52; mac[1] = 0x54; mac[2] = 0x00;
    mac[3] = 0x00;
    mac[4] = rtl_initialized ? (UB)(my_node_id >> 8) : (UB)0x00;   /* N2b: wide ids */
    mac[5] = rtl_initialized ? (UB)my_node_id : (UB)0x56;
}

/* Weak default — overridden by arch/common/netstack.c's strong def. */
__attribute__((weak)) void eth_input(const UB *frame, INT len)
{
    (void)frame; (void)len;
}

static UB rtl_rx_pkt[1514];

/* WIDE-RTT (diag): with PKERNEL_WRTT_TRACE=1, say when this poll loop was
 * away for long: "[wrtt] gap ms=G t=<us>" when two polls are more than
 * 100 ms apart (the task was starved, or eth_input ran long), and
 * "[wrtt] eth ms=D type=HI.LO t=<us>" when one eth_input took over 30 ms.
 * t is the host wall clock as in swim.c's [wrtt] lines (seconds mod 1000). */
IMPORT INT tm_printf(const UB *format, ...);
extern int clock_gettime(int, void *);
extern char *getenv(const char *);
static UW wgap_us(void)
{
    struct { long sec, nsec; } ts = { 0, 0 };
    if (clock_gettime(0, &ts) != 0) return 0;
    return (UW)(ts.sec % 1000) * 1000000u + (UW)(ts.nsec / 1000);
}
static UW wgap_ms_since(UW a, UW b)      /* b - a over the 1000 s wrap */
{
    UW d = (b >= a) ? b - a : b + 1000000000u - a;
    return d / 1000u;
}

EXPORT void net_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    const char *wt = getenv("PKERNEL_WRTT_TRACE");
    INT trace = (wt && wt[0] == '1');
    /* DNS-NC-TEETH: the gap line's threshold, 100 ms unless
     * PKERNEL_WRTT_GAP_MS (10..1000) says otherwise. A trace setting only:
     * [dmn-netstall]'s negative arm reads 50 ms, because a pass without
     * breaths was only 105-174 ms on a GitHub runner (CI 48982196154) and
     * under 100 on a faster one (CI 49006102364: no gap, the negative green). */
    UW gap_ms = 100;
    const char *gm = getenv("PKERNEL_WRTT_GAP_MS");
    if (trace && gm) {
        UW v = 0;
        while (*gm >= '0' && *gm <= '9' && v < 100000) v = v * 10 + (UW)(*gm++ - '0');
        if (v >= 10 && v <= 1000) gap_ms = v;
    }
    UW last = trace ? wgap_us() : 0;
    for (;;) {
        if (trace) {
            UW now = wgap_us(), g = wgap_ms_since(last, now);
            if (g > gap_ms) tm_printf((const UB *)"[wrtt] gap ms=%u t=%u\r\n", (unsigned)g, (unsigned)now);
            last = now;
        }
        INT len = rtl8139_recv(rtl_rx_pkt, (INT)sizeof(rtl_rx_pkt));
        if (len > 14) {
            UW t0 = trace ? wgap_us() : 0;
            eth_input(rtl_rx_pkt, len);
            if (trace) {
                UW t1 = wgap_us(), d = wgap_ms_since(t0, t1);
                if (d > 30) tm_printf((const UB *)"[wrtt] eth ms=%u type=%u.%u t=%u\r\n",
                                      (unsigned)d, rtl_rx_pkt[12], rtl_rx_pkt[13], (unsigned)t1);
                last = t1;
            }
        } else {
            /* No frame waiting; yield until the next SIGALRM-driven
             * tick. 10 ms cadence matches arch_timer_start. */
            tk_dly_tsk(10);
        }
    }
}
