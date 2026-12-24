/*
 *  arch/linux/selfc_proc.c — the germ-process crash boundary for self-built
 *  units (docs/architecture/50-evolution/selfc-ring3.md §2.1 CDN-S1(a), §1.2, §1.4).
 *
 *  The immune system: a self-compiled unit runs in a fork()ed child, where
 *  a crash is REAPED (waitpid) instead of killing ./p-kernel. The previous
 *  version restarts from the p-fs DAG (§1.4); germination/reap/rollback are
 *  appended to the self/lin autobiography (§1.3); the galaxy sees the star
 *  rebuild (world_note_rebuild, §8).
 *
 *  Hosted-only. fork/waitpid/socketpair are port-layer; this file lives in
 *  arch/linux and is compiled only when HAVE_LIBTCC. The single-threaded
 *  port (verified: zero pthread_create in arch/linux) is what makes fork()
 *  safe (§2.1) — a fact to PRESERVE.
 */

#include "kernel.h"
#include <tmonitor.h>
#include "kdds.h"
#include "pfs_dag.h"
#include "pfs_block.h"
#include "drpc.h"
#include "world.h"
#include "lm_self.h"
#include "selfc_proc.h"

#ifdef HAVE_LIBTCC

#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/resource.h>

/* errno shim (net_relay.c pattern): the T-Kernel placeholder errno.h shadows
 * the system one and lacks EINTR, so reach the real per-thread errno via
 * __errno_location and define the one constant we need locally. */
extern int *__errno_location(void) __attribute__((__const__));
#undef errno
#define errno (*__errno_location())
#ifndef EINTR
#define EINTR 4
#endif

/* ------------------------------------------------------------------ */
/* knobs (CDN-S5)                                                       */
/* ------------------------------------------------------------------ */

#define SELFC_PROBATION_MS   10000     /* §1.4: new version probation      */
/* runtime probation window (default = the §1.4 constant). The cert lowers
 * it via selfc_sup_set_probation so [selfc-rollback]'s in-probation death
 * is observable in bounded CI time WITHOUT weakening the shipped default. */
static UW selfc_probation_ms = SELFC_PROBATION_MS;
#define SELFC_RLIMIT_CPU_S   30        /* child CPU budget                 */
#define SELFC_RLIMIT_AS_MIB  64        /* child address-space budget       */
/* runtime CPU budget (default = the constant). Only the [selfc-rlimit] cert
 * lowers it (30 s is too long for CI); the shipped default is not weakened. */
static UW selfc_rlimit_cpu_s = SELFC_RLIMIT_CPU_S;
#define SELFC_SUP_POLL_MS    100       /* supervisor poll cadence          */
#define SELFC_LOG_RATE_MS    50        /* min ms between proxied log lines  */
#define SELFC_NAME_MAX       16        /* == PFS_NAME_MAX                  */
#define SELFC_SUP_MAX        4         /* supervised units this boot       */
/* reuse guard.c's give-up numbers for post-probation transient faults */
#define SELFC_BACKOFF_MS     200
#define SELFC_MAX_DEATHS     5

/* ------------------------------------------------------------------ */
/* child-side globals (the proxy stubs marshal over this fd)           */
/* ------------------------------------------------------------------ */

volatile int selfc_in_child = 0;
static int   selfc_child_eval = 0;      /* 2-5: this germ is an eval run   */
static int   selfc_child_fd = -1;       /* the child end of the socketpair */
static UW    selfc_child_log_last = 0;  /* rate-limit clock (child-local)  */
static char  selfc_child_name[SELFC_NAME_MAX + 1];

/* observability (cert) */
volatile U4  selfc_reaped_count  = 0;
volatile int selfc_last_termsig  = 0;
volatile int selfc_last_signaled = 0;
volatile int selfc_last_exitcode = 0;

/* ------------------------------------------------------------------ */
/* tiny helpers (no <stdio.h> on the child path — we must stay simple) */
/* ------------------------------------------------------------------ */

static UW sp_now_ms(void)
{
    SYSTIM t; tk_get_otm(&t);
    return t.lo;
}

/* portable monotonic-ish ms for the CHILD (no T-Kernel after fork) */
static unsigned long child_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000UL);
}

/* ================================================================== */
/* CHILD SIDE — the capability proxy stubs                             */
/* ================================================================== */
/* Bound into selfc's API table (when isolation is on) IN PLACE OF the   */
/* real kernel functions. In the child they marshal a frame to the       */
/* parent; in the parent they must never run (selfc_in_child==0 -> no-op  */
/* with a defensive guard). vsnprintf is the ONE host-libc convenience    */
/* we allow on the child path — the rendered text is data, not a kernel   */
/* call.                                                                  */

#include <stdio.h>   /* vsnprintf — child-local string rendering only */

static int child_send(U1 op, U1 flags, U4 arg, const void *payload, U2 plen)
{
    if (selfc_child_fd < 0) return -1;
    if (plen > SELFC_FRAME_PAYLOAD_MAX) plen = SELFC_FRAME_PAYLOAD_MAX;

    U1 frame[sizeof(SELFC_FRAME_HDR) + SELFC_FRAME_PAYLOAD_MAX];
    SELFC_FRAME_HDR h; h.op = op; h.flags = flags; h.len = plen; h.arg = arg;
    memcpy(frame, &h, sizeof h);
    if (plen && payload) memcpy(frame + sizeof h, payload, plen);

    ssize_t w = send(selfc_child_fd, frame, sizeof h + plen, MSG_NOSIGNAL);
    return (w < 0) ? -1 : 0;
}

int selfc_proxy_printf(const unsigned char *fmt, ...)
{
    if (!selfc_in_child) return 0;     /* parent must not call this         */
    /* rate-limit: a log-spinning unit cannot starve the console (§1.2). */
    unsigned long now = child_now_ms();
    if (selfc_child_log_last && now - selfc_child_log_last < SELFC_LOG_RATE_MS) {
#if !defined(SELFC_NC_EVAL_DROP)
        if (selfc_child_eval) {
            /* 2-5: an eval run WAITS out the rate instead of dropping, so M4
             * compares what the unit printed, not where the clock fell (a
             * dropped line differed between two runs of the demo, 12-20). */
            unsigned long d = SELFC_LOG_RATE_MS - (now - selfc_child_log_last);
            struct timespec ts = { 0, (long)d * 1000000L };
            while (nanosleep(&ts, &ts) < 0 && errno == EINTR) { }
            now = child_now_ms();
        } else
#endif
        {
            /* drop spammed lines (still advance the clock so a burst settles) */
            selfc_child_log_last = now;
            return 0;
        }
    }
    selfc_child_log_last = now;

    char buf[SELFC_FRAME_PAYLOAD_MAX];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, (const char *)fmt, ap);
    va_end(ap);
    if (n < 0) return -1;
    if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
    child_send(SELFC_SYS_LOG, 0, 0, buf, (U2)n);
    return n;
}

int selfc_proxy_dly_tsk(unsigned int ms)
{
    if (!selfc_in_child) return 0;
    /* child-local sleep — no round-trip; identical semantics for a sleeper */
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) { /* resume remainder */ }
    return 0;
}

/* One request and its reply. The reply carries the request's number: after a
 * recv that timed out (the parent was busy for over a second) the late reply is
 * still queued, and without the number every later call would read the reply of
 * the call before it. The parent answers in order, so older ones are skipped.
 * Returns the reply's payload bytes (*r is its header), or -1. */
static U1 selfc_child_req = 0;

static int child_call(U1 op, U4 arg, const void *payload, U2 plen,
                      SELFC_FRAME_HDR *r, void *out, int outmax)
{
    U1 rbuf[sizeof(SELFC_FRAME_HDR) + SELFC_FRAME_PAYLOAD_MAX];
    U1 no = ++selfc_child_req;
    if (child_send(op, no, arg, payload, plen) < 0) return -1;
    for (;;) {
        ssize_t got = recv(selfc_child_fd, rbuf, sizeof rbuf, 0);
        if (got < (ssize_t)sizeof *r) return -1;       /* timeout / closed */
        memcpy(r, rbuf, sizeof *r);
        if (r->op == op && r->flags == no) break;
        /* a late OPEN reply: nobody holds that handle, give it back */
        if (r->op == SELFC_SYS_OPEN && (W)(U4)r->arg >= 0)
            child_send(SELFC_SYS_CLOSE, 0, r->arg, NULL, 0);
    }
    int dlen = (int)r->len;
    if (dlen > outmax) dlen = outmax;
    if (dlen > 0) memcpy(out, rbuf + sizeof *r, (size_t)dlen);
    return dlen;
}

int selfc_proxy_kdds_open(const char *name, int qos)
{
    if (!selfc_in_child || !name) return -1;
    U2 nl = (U2)strnlen(name, SELFC_FRAME_PAYLOAD_MAX);
    SELFC_FRAME_HDR r;
    /* the parent validates the topic + opens; the child gets a handle back */
    if (child_call(SELFC_SYS_OPEN, (U4)qos, name, nl, &r, NULL, 0) < 0) return -1;
    return (int)(W)(U4)r.arg;             /* handle, or -1 if the parent refused */
}

int selfc_proxy_kdds_pub(int h, const void *data, int len)
{
    if (!selfc_in_child || h < 0 || !data || len < 0) return -1;
    if (len > SELFC_FRAME_PAYLOAD_MAX) len = SELFC_FRAME_PAYLOAD_MAX;
    SELFC_FRAME_HDR r;
    if (child_call(SELFC_SYS_PUB, (U4)h, data, (U2)len, &r, NULL, 0) < 0) return -1;
    return (int)(W)(U4)r.arg;
}

int selfc_proxy_kdds_sub(int h, void *buf, int buflen, int timeout_ms)
{
    if (!selfc_in_child || h < 0 || !buf || buflen < 0) return -1;
    SELFC_FRAME_HDR r;
    if (child_call(SELFC_SYS_SUB, (U4)h, &timeout_ms, (U2)sizeof timeout_ms,
                   &r, buf, buflen) < 0) return -1;
    return (int)(W)(U4)r.arg;             /* bytes, or <0 on miss/timeout */
}

/* ================================================================== */
/* CHILD SIDE — the sandbox setup + entry call                         */
/* ================================================================== */

/* the kernel's cooperative-preemption gate (preempt.c). Setting it disables
 * T-Kernel dispatch. In the germ child we pin it HIGH for life so the
 * COW-copied scheduler can NEVER run: the child must only ever execute the
 * unit's entry(), never resume the kernel's task loop (the fork/cooperative-
 * scheduler conflict — see the long comment in sup_spawn). */
extern volatile int arch_irq_disabled_flag;

static pid_t node_pid;                  /* the parent, noted before the fork */

static void child_sandbox_and_run(void (*entry)(void), int child_fd,
                                   const char *name, UW cpu_s, int eval)
{
    selfc_in_child = 1;                 /* FIRST: mark child for all guards */
    /* a germ does not outlive its node, however that ends */
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != node_pid) _exit(0);              /* it ended just before */
    arch_irq_disabled_flag = 1;         /* no dispatch in the child, ever */
    /* (0) IMMEDIATELY sever the shell's stdin: point fd 0 at /dev/null before
     *     ANYTHING else, so even within the fork window the child can never
     *     read (and steal) the console input the parent shell is consuming.
     *     fd 1/2 are re-pointed in step (2) after the close sweep. */
    {
        int z = open("/dev/null", O_RDWR);
        if (z >= 0) { dup2(z, 0); if (z != 0) close(z); }
        else close(0);
    }
    /* (1) reset inherited signal dispositions to SIG_DFL and unblock all.
     *     The parent's SIGALRM POSIX timer is NOT inherited across fork
     *     (timer_create timers don't survive fork), but the HANDLER
     *     disposition IS — a SIGSEGV here must terminate the child with a
     *     real signal (so the parent's waitpid sees WTERMSIG==SIGSEGV),
     *     not run the parent's fault handler. */
    for (int s = 1; s < 32; s++) signal(s, SIG_DFL);
    sigset_t all; sigemptyset(&all);
    sigprocmask(SIG_SETMASK, &all, NULL);

    /* (2) the wire fd lives at child_fd. The unit must NOT hold the shell's
     *     stdin pipe (or it would steal the shell's input), the console fd,
     *     the relay socket, or p-fs fds. Plan: move the wire to a fixed fd
     *     (3), point 0/1/2 at /dev/null, then close everything above 3. The
     *     order matters — redirect BEFORE the close sweep so /dev/null lands
     *     deterministically. */
    #define SELFC_WIRE_FD 3
    int nul = open("/dev/null", O_RDWR);
    if (nul < 0) _exit(126);
    dup2(nul, 0);                       /* no stdin pipe for the unit          */
    dup2(nul, 1);                       /* no direct console (LOG cap only)    */
    dup2(nul, 2);
    if (dup2(child_fd, SELFC_WIRE_FD) < 0) _exit(126);   /* wire -> fd 3       */
    int wire = SELFC_WIRE_FD;
    selfc_child_fd = wire;
    if (nul > 2 && nul != wire) close(nul);
    if (child_fd != wire) close(child_fd);
    /* close everything above the wire (relay socket, p-fs fds, the original
     * stdin pipe fd if it was > 3). close_range is one syscall (RLIMIT_NOFILE
     * can be ~1M — a per-fd loop would burn seconds of sys time per fork). */
#if defined(__linux__) && defined(SYS_close_range)
    syscall(SYS_close_range, (unsigned)wire + 1u, ~0U, 0);
#else
    {
        long maxfd = sysconf(_SC_OPEN_MAX);
        if (maxfd < 64 || maxfd > 4096) maxfd = 1024;
        for (long fd = wire + 1; fd <= maxfd; fd++) close((int)fd);
    }
#endif

    /* (3) resource edges (§2.1 step 3): the capability set has a resource
     *     boundary, not just an API boundary. (RLIMIT_NOFILE not set: the
     *     wire is fd 3 and we already closed everything else; capping NOFILE
     *     too low would break the few fds we keep.) */
#if !defined(SELFC_NO_RLIMIT)   /* negative control of [selfc-rlimit] only */
    struct rlimit rl;
    rl.rlim_cur = rl.rlim_max = cpu_s;                  setrlimit(RLIMIT_CPU, &rl);
    rl.rlim_cur = rl.rlim_max = (rlim_t)SELFC_RLIMIT_AS_MIB << 20; setrlimit(RLIMIT_AS, &rl);
    rl.rlim_cur = rl.rlim_max = 0;                      setrlimit(RLIMIT_FSIZE, &rl);
    rl.rlim_cur = rl.rlim_max = 0;                      setrlimit(RLIMIT_CORE, &rl);
#endif

    /* a recv timeout so a proxy round-trip can NEVER block the unit forever
     * (the parent might be busy or gone): proxies treat a timeout as failure. */
    {
        struct timeval tv = { 1, 0 };   /* 1s */
        setsockopt(selfc_child_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    }

    /* (4) arm the proxies and run the real compiled entry via COW. */
    strncpy(selfc_child_name, name ? name : "?", SELFC_NAME_MAX);
    selfc_child_name[SELFC_NAME_MAX] = '\0';
    selfc_child_log_last = 0;
    selfc_child_eval = eval;
    selfc_in_child = 1;

    entry();                           /* the REAL tcc image (COW), not a stub */

    _exit(0);                           /* clean return -> clean death (§1.1) */
}

/* ================================================================== */
/* PARENT SIDE — supervisor table + frame dispatcher + rollback        */
/* ================================================================== */

#include "selfc.h"   /* selfc_compile_and_run prototype (re-compile rollback) */

typedef struct {
    char  name[SELFC_NAME_MAX + 1];
    int   used;
    volatile pid_t pid;   /* running germ pid, -1 = none                     */
    int   wire_fd;        /* parent end of the socketpair, -1 = none         */
    void (*entry)(void);  /* current resolved entry (COW source for fork)    */
    U4    running_seq;    /* unit version currently running                  */
    UW    probation_until;/* sp_now_ms() deadline; in probation while now <  */
    int   deaths;         /* deaths for the running seq (transient backoff)  */
    int   total_deaths;   /* cumulative real deaths this sequence (cert §5.2) */
    UW    bad[16];        /* BAD-marked seqs (§1.4)                          */
    int   nbad;
    int   dead;           /* unit DEAD (seq 1 BAD, §1.4 rule 4)              */
    /* kdds handle confinement: a handle the unit opened is bound to its     */
    /* unit/<name>/ namespace; the parent owns the real handle.              */
    W     kh[8];          /* parent-side kdds handles (index = child handle), -1 = closed */
    int   nkh;
    /* pending-launch request (set by selfc_germ_launch from the SHELL task;
     * the SUPERVISOR task performs the actual fork() — forking from the shell
     * task corrupts the shell's stdin). */
    volatile int want_spawn;
    U4    pending_seq;
    volatile int stopping; /* 2-3: `retire` stops it; the death is no rollback */
    /* the supervisor is between two germs of this unit (reap, resolve, fork):
     * pid is -1 or about to change, but the slot is not free */
    volatile int busy;
    volatile int respawn; /* waiting out the back-off until respawn_at       */
    UW    respawn_at;
    int   evaluating;     /* 2-5: an eval run — observe only, no BAD/rollback */
    int   eval_fresh;     /* 2-5: the slot was taken by the eval (freed after) */
    int   eval_reuse;     /* 2-5: run 2 forks run 1's compiled image again    */
    UW    eval_cpu_s;     /* 2-5: RLIMIT_CPU of the eval runs only            */
    SELFC_EVAL_RUN ev;    /* 2-5: what the eval run did                      */
} SELFC_SUP;

/* ROADMAP 2-3 (research/selfc-unit-states.md): the unit states live in
 * selfc.c (the shell side, kept in p-fs ust/). The supervisor tells it which
 * version went bad and asks it where to go back to. */
IMPORT void selfc_state_note_bad(const char *name, U4 seq);
IMPORT int  selfc_state_rollback_target(const char *name, U4 from);

static SELFC_SUP sup[SELFC_SUP_MAX];

static SELFC_SUP *sup_find(const char *name)
{
    for (int i = 0; i < SELFC_SUP_MAX; i++)
        if (sup[i].used && strncmp(sup[i].name, name, SELFC_NAME_MAX) == 0)
            return &sup[i];
    return NULL;
}

static SELFC_SUP *sup_alloc(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    if (s) return s;
    for (int i = 0; i < SELFC_SUP_MAX; i++) if (!sup[i].used) {
        s = &sup[i];
        memset(s, 0, sizeof *s);
        strncpy(s->name, name, SELFC_NAME_MAX);
        s->name[SELFC_NAME_MAX] = '\0';
        s->used = 1; s->pid = -1; s->wire_fd = -1;
        return s;
    }
    return NULL;
}

static int seq_is_bad(SELFC_SUP *s, U4 seq)
{
    for (int i = 0; i < s->nbad; i++) if (s->bad[i] == seq) return 1;
    return 0;
}
static void mark_bad(SELFC_SUP *s, U4 seq)
{
    selfc_state_note_bad(s->name, seq);     /* 2-3: kept across restarts */
    if (seq_is_bad(s, seq)) return;
    if (s->nbad < (int)(sizeof s->bad / sizeof s->bad[0])) s->bad[s->nbad++] = seq;
}

/* not free for a launch or an eval: running, queued, or between two germs */
static int sup_busy(const SELFC_SUP *s)
{
    return s->pid > 0 || s->want_spawn || s->busy || s->respawn;
}

/* ---- parent-side capability validation: the topic allowlist (§1.2) --- */
/* a unit may open only topics under unit/<name>/ . */
static int topic_allowed(const SELFC_SUP *s, const char *topic, int tlen)
{
    char pfx[SELFC_NAME_MAX + 8];
    int pl = 0;
    const char *u = "unit/";
    for (int i = 0; u[i]; i++) pfx[pl++] = u[i];
    for (int i = 0; s->name[i] && i < SELFC_NAME_MAX; i++) pfx[pl++] = s->name[i];
    pfx[pl++] = '/';
    if (tlen < pl) return 0;
    for (int i = 0; i < pl; i++) if (topic[i] != pfx[i]) return 0;
    return 1;
}

/* drain + dispatch the unit's frames; every frame is hostile input. */
static void sup_drain_frames(SELFC_SUP *s)
{
    if (s->wire_fd < 0) return;
    for (int guard = 0; guard < 64; guard++) {     /* bounded per poll */
        U1 rbuf[sizeof(SELFC_FRAME_HDR) + SELFC_FRAME_PAYLOAD_MAX];
        ssize_t n = recv(s->wire_fd, rbuf, sizeof rbuf, MSG_DONTWAIT);
        if (n < (ssize_t)sizeof(SELFC_FRAME_HDR)) break;   /* EAGAIN / closed */
        SELFC_FRAME_HDR h; memcpy(&h, rbuf, sizeof h);
        if (h.len > SELFC_FRAME_PAYLOAD_MAX) break;        /* malformed */
        if ((ssize_t)(sizeof h + h.len) > n) break;        /* truncated */
        const U1 *pl = rbuf + sizeof h;

        switch (h.op) {
        case SELFC_SYS_LOG: {
            char line[SELFC_FRAME_PAYLOAD_MAX + 1];
            U2 ln = h.len; if (ln > SELFC_FRAME_PAYLOAD_MAX) ln = SELFC_FRAME_PAYLOAD_MAX;
            memcpy(line, pl, ln); line[ln] = '\0';
            if (s->evaluating) {             /* 2-5 M4: the bytes of the output */
                U4 hsh = s->ev.out_hash;     /* FNV basis set at the start */
                for (U2 k = 0; k < ln; k++) { hsh ^= (U1)line[k]; hsh *= 16777619u; }
                s->ev.out_hash = hsh;
                s->ev.out_len += ln;
            }
            tm_printf((const UB *)"[unit:%s] %s", (const UB *)s->name, (const UB *)line);
            break;
        }
        case SELFC_SYS_OPEN: {
            SELFC_FRAME_HDR r; r.op = SELFC_SYS_OPEN; r.flags = h.flags; r.len = 0; r.arg = (U4)-1;
            char topic[KDDS_NAME_MAX];
            int tl = (int)h.len; if (tl >= (int)sizeof topic) tl = (int)sizeof topic - 1;
            memcpy(topic, pl, tl); topic[tl] = '\0';
            int slot = 0;
            while (slot < s->nkh && s->kh[slot] >= 0) slot++;    /* a closed one first */
            if (topic_allowed(s, topic, tl) && h.arg <= KDDS_QOS_LATEST_ONLY
                && slot < (int)(sizeof s->kh / sizeof s->kh[0])) {
                /* not kdds_open_poll: kdds_sub on a BEST_EFFORT topic takes the
                 * handle's semaphore (the SUB below polls it, never waits) */
                W real = kdds_open(topic, (W)h.arg);
                if (real >= 0) {
                    s->kh[slot] = real; r.arg = (U4)slot;
                    if (slot == s->nkh) s->nkh++;
                }
            } else if (topic_allowed(s, topic, tl)) {
                tm_printf((const UB *)"[unit:%s] OPEN '%s' REFUSED "
                          "(qos %u, or all %d handles in use)\n",
                          (const UB *)s->name, (const UB *)topic, (unsigned)h.arg,
                          (int)(sizeof s->kh / sizeof s->kh[0]));
            } else {
                tm_printf((const UB *)"[unit:%s] OPEN '%s' REFUSED "
                          "(topic outside unit/%s/ — selfc-ring3 §1.2)\n",
                          (const UB *)s->name, (const UB *)topic, (const UB *)s->name);
            }
            send(s->wire_fd, &r, sizeof r, MSG_NOSIGNAL);
            break;
        }
        case SELFC_SYS_PUB: {
            SELFC_FRAME_HDR r; r.op = SELFC_SYS_PUB; r.flags = h.flags; r.len = 0; r.arg = (U4)-1;
            int hi = (int)h.arg;
            if (hi >= 0 && hi < s->nkh)
                r.arg = (U4)(int)kdds_pub(s->kh[hi], pl, (W)h.len);
            send(s->wire_fd, &r, sizeof r, MSG_NOSIGNAL);
            break;
        }
        case SELFC_SYS_SUB: {
            U1 obuf[sizeof(SELFC_FRAME_HDR) + KDDS_DATA_MAX];
            SELFC_FRAME_HDR r; r.op = SELFC_SYS_SUB; r.flags = h.flags; r.len = 0; r.arg = (U4)-1;
            int hi = (int)h.arg;
            if (hi >= 0 && hi < s->nkh) {
                UB data[KDDS_DATA_MAX];
                W got = kdds_sub(s->kh[hi], data, sizeof data, 0 /* poll */);
                if (got >= 0) {
                    int dl = (int)got; if (dl > KDDS_DATA_MAX) dl = KDDS_DATA_MAX;
                    r.arg = (U4)dl; r.len = (U2)dl;
                    memcpy(obuf + sizeof r, data, dl);
                } else r.arg = (U4)(int)got;
            }
            memcpy(obuf, &r, sizeof r);
            send(s->wire_fd, obuf, sizeof r + r.len, MSG_NOSIGNAL);
            break;
        }
        case SELFC_SYS_CLOSE: {              /* no reply */
            int hi = (int)h.arg;
            if (hi >= 0 && hi < s->nkh && s->kh[hi] >= 0) {
                kdds_close(s->kh[hi]);
                s->kh[hi] = -1;
            }
            break;
        }
        default:
            /* unknown op — reject by dropping (the proxy will time-out). The
             * dispatcher is boundary code; it never trusts h.op blindly. */
            tm_printf((const UB *)"[unit:%s] dropped unknown frame op=%d "
                      "(selfc-ring3 §1.2 op-whitelist)\n",
                      (const UB *)s->name, (int)h.op);
            break;
        }
    }
}

/* close the wire + reap any handles for a finished germ. */
static void sup_release_germ(SELFC_SUP *s)
{
    if (s->wire_fd >= 0) { close(s->wire_fd); s->wire_fd = -1; }
    for (int i = 0; i < s->nkh; i++) if (s->kh[i] >= 0) kdds_close(s->kh[i]);
    s->nkh = 0;
    s->pid = -1;
}

/* a version starts (launch or rollback, not a respawn of the same one): its
 * probation and its death count begin here (§1.4 rules 1 and 3). */
static void sup_new_version(SELFC_SUP *s)
{
    s->probation_until = sp_now_ms() + selfc_probation_ms;
    s->deaths = 0;
}

/* fork a germ for (entry, name, seq); fills s->pid + s->wire_fd. 0 = ok. */
static int sup_spawn(SELFC_SUP *s, void (*entry)(void), U4 seq)
{
    if (selfc_in_child) _exit(0);       /* a child must never fork (see pump) */
    if (s->stopping) {                  /* retired since the last germ ended */
        s->stopping = 0;
        tm_printf((const UB *)"[selfc-proc] '%s'@%u stopped (retired)\n",
                  (const UB *)s->name, (unsigned)seq);
        return -1;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) < 0) {
        tm_printf((const UB *)"[selfc-proc] socketpair failed\n");
        return -1;
    }
    /* FORK SAFETY (the real conflict the design flagged): the kernel is one
     * thread preempted by a SIGALRM POSIX timer that runs the T-Kernel
     * scheduler. fork() must be ATOMIC w.r.t. that preemption — a SIGALRM
     * landing mid-fork() (the glibc wrapper takes locks / touches TLS on the
     * raw-asm task stack) corrupts the parent's scheduler state and wedges it
     * in the idle sigsuspend afterwards. Disable T-Kernel dispatch across the
     * fork via arch_irq_disabled_flag (the kernel's own critical-section gate,
     * preempt.c) and re-enable+drain after — the bare-metal DI/EI discipline,
     * hosted. POSIX timers do not survive fork, so the CHILD has no
     * preemption; it also pins the flag high for life (child_sandbox). */
    extern volatile int arch_irq_disabled_flag;
    extern void arch_irq_enable_with_drain(void);
    arch_irq_disabled_flag = 1;             /* enter critical section (parent) */
    node_pid = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        arch_irq_enable_with_drain();
        close(sv[0]); close(sv[1]);
        tm_printf((const UB *)"[selfc-proc] fork failed\n");
        return -1;
    }
    if (pid == 0) {
        /* CHILD: sandbox (resets signals to SIG_DFL, pins dispatch off) and
         * run only entry(); never returns into the kernel task loop. */
        /* 2-5: an eval run has its own CPU budget; every other germ (a
         * respawn during an eval too) keeps the shipped/cert one. */
        child_sandbox_and_run(entry, sv[1], s->name,
                              s->evaluating ? s->eval_cpu_s : selfc_rlimit_cpu_s,
                              s->evaluating);
        _exit(127);                      /* unreachable */
    }
    /* PARENT: leave the critical section, draining any ticks SIGALRM
     * collapsed while dispatch was disabled (so tk_dly_tsk timing is intact). */
    arch_irq_enable_with_drain();
    close(sv[1]);
    s->pid     = pid;
    s->wire_fd = sv[0];
    s->entry   = entry;
    s->running_seq = seq;
    s->nkh     = 0;
    if (s->stopping) kill(s->pid, SIGKILL);   /* retired during the fork */
    return 0;
}

/* recompile + resolve the entry for version <seq> of unit <name>, used by
 * rollback. Reuses selfc_compile_and_run's compile path indirectly via the
 * helper exported from selfc.c (selfc_resolve_unit). Returns entry or NULL. */
IMPORT void *selfc_resolve_unit(const char *name, U4 seq);

/* roll back and restart. §1.4 rule 2/4; ROADMAP 2-3: the target is the
 * version that was ACTIVE before (selfc.c's state), not seq-1 — seq-1 may be
 * a candidate nobody adopted, or a retired one. Only the in-kernel certs'
 * names (no state, cert-local) keep the old seq-1 walk (target -1). */
static void sup_rollback(SELFC_SUP *s)
{
    U4 from = s->running_seq;
    U4 seq  = (from > 0) ? from - 1 : 0;
    while (seq >= 1 && seq_is_bad(s, seq)) seq--;
#if !defined(SELFC_NC_SEQ_ROLLBACK)
    /* falsifier SELFC_NC_SEQ_ROLLBACK keeps seq-1 ([selfc-states] s2 red). */
    {
        int t = selfc_state_rollback_target(s->name, from);
        if (t >= 0) seq = (U4)t;
    }
#endif
    if (seq < 1) {
        s->dead = 1;
        tm_printf((const UB *)"[selfc-proc] unit '%s' DEAD — no good version "
                  "below seq %u (evolution may fail; the node lives, §1.4)\n",
                  (const UB *)s->name, (unsigned)from);
        return;
    }
    void *entry = selfc_resolve_unit(s->name, seq);
    if (!entry) {
        tm_printf((const UB *)"[selfc-proc] rollback: could not resolve "
                  "'%s'@%u\n", (const UB *)s->name, (unsigned)seq);
        s->dead = 1;
        return;
    }
    (void)lm_self_append_unit_event(LM_UNIT_EV_ROLLBACK, from, 0);
    world_note_rebuild();
    tm_printf((const UB *)"[selfc-proc] rollback '%s' %u->%u — restarting the "
              "previous version\n", (const UB *)s->name, (unsigned)from, (unsigned)seq);
    sup_new_version(s);
    if (sup_spawn(s, (void (*)(void))entry, seq) == 0) {
        (void)lm_self_append_unit_event(LM_UNIT_EV_GERM, seq, 0);
    }
}

/* a germ exited: apply the §1.4 rollback rule. */
static void sup_on_death(SELFC_SUP *s, int status, const struct rusage *ru)
{
    int signaled = WIFSIGNALED(status);
    int termsig  = signaled ? WTERMSIG(status) : 0;
    int exitcode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    UW  now      = sp_now_ms();
    int in_probation = (now < s->probation_until);

    selfc_reaped_count++;
    selfc_last_signaled = signaled;
    selfc_last_termsig  = termsig;
    selfc_last_exitcode = exitcode;

    /* 2-5: an eval run only observes — no BAD mark, no rollback, no respawn. */
    if (s->evaluating) {
        s->ev.signaled = signaled;
        s->ev.termsig  = termsig;
        s->ev.exitcode = exitcode;
        if (ru) {
            unsigned long us = (unsigned long)ru->ru_utime.tv_sec * 1000000UL
                             + (unsigned long)ru->ru_utime.tv_usec
                             + (unsigned long)ru->ru_stime.tv_sec * 1000000UL
                             + (unsigned long)ru->ru_stime.tv_usec;
            s->ev.cpu_ms    = (UW)(us / 1000UL);
            s->ev.maxrss_kb = (UW)ru->ru_maxrss;
        }
        s->ev.state = SELFC_EV_ENDED;
        tm_printf((const UB *)"[selfc-proc] eval run of '%s'@%u ended: "
                  "signaled=%d termsig=%d exit=%d%s\n", (const UB *)s->name,
                  (unsigned)s->running_seq, signaled, termsig, exitcode,
                  (const UB *)(s->ev.stopped ? " (stopped at its wall limit)" : ""));
        sup_release_germ(s);
        return;
    }

    /* 2-3: `retire` stopped it — not a fault of the version, no rollback. */
    if (s->stopping) {
        s->stopping = 0;
        tm_printf((const UB *)"[selfc-proc] '%s'@%u stopped (retired)\n",
                  (const UB *)s->name, (unsigned)s->running_seq);
        sup_release_germ(s);
        return;
    }

    /* clean exit (returned / _exit(0)) is NOT a rollback trigger (§1.1):
     * the unit finished its work — mark it DONE, drain remaining frames. */
    if (!signaled && exitcode == 0) {
        tm_printf((const UB *)"[selfc-proc] unit '%s'@%u exited cleanly "
                  "(DONE, not a rollback)\n",
                  (const UB *)s->name, (unsigned)s->running_seq);
        sup_release_germ(s);
        return;
    }

    /* a real death: record it autobiographically. */
    s->total_deaths++;        /* cumulative for the cert (§5.2 deaths==1) */
    (void)lm_self_append_unit_event(LM_UNIT_EV_REAP, s->running_seq, (UB)termsig);
    tm_printf((const UB *)"[selfc-proc] REAPED '%s'@%u  signaled=%d termsig=%d "
              "exit=%d  (kernel untouched — parent observed the death)\n",
              (const UB *)s->name, (unsigned)s->running_seq,
              signaled, termsig, exitcode);

    sup_release_germ(s);

    if (in_probation) {
        /* §1.4 rule 2: death during probation -> BAD + immediate rollback. */
        mark_bad(s, s->running_seq);
        sup_rollback(s);
    } else {
        /* §1.4 rule 3: post-probation transient fault -> backoff respawn,
         * up to SELFC_MAX_DEATHS, then BAD + rollback. */
        s->deaths++;
        if (s->deaths > SELFC_MAX_DEATHS) {
            mark_bad(s, s->running_seq);
            sup_rollback(s);
        } else {
            UW backoff = (UW)SELFC_BACKOFF_MS << (s->deaths - 1);
            tm_printf((const UB *)"[selfc-proc] '%s'@%u transient death %d/%d "
                      "— respawn after %ums\n", (const UB *)s->name,
                      (unsigned)s->running_seq, s->deaths, SELFC_MAX_DEATHS, (unsigned)backoff);
            /* selfc_proc_pump respawns it: a sleep here would hold up every
             * other unit's frames for the whole back-off */
            s->respawn_at = now + backoff;
            s->respawn    = 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* public launch (§2.1): fork the germ, hand it to the supervisor.     */
/* ------------------------------------------------------------------ */

/* perform an enqueued launch — runs ONLY in the supervisor task: it COMPILES
 * (selfc_resolve_unit, so all tcc state lives in this one task) and fork()s.
 * Returns 0 on a successful fork. */
static int sup_do_spawn_request(SELFC_SUP *s)
{
    U4 seq = s->pending_seq;
    s->want_spawn = 0;
    s->dead = 0; s->nbad = 0; s->total_deaths = 0;
    /* 2-5: an eval's second run forks the image its first run compiled (each
     * compile takes one of the SELFC_UNIT_MAX registry slots for good). */
#if defined(SELFC_NC_EVAL_COMPILE_TWICE)
    s->eval_reuse = 0;       /* falsifier: compile again ([selfc-eval] e8 red) */
#endif
    void *entry = (s->evaluating && s->eval_reuse && s->entry && s->running_seq == seq)
                ? (void *)s->entry
                : selfc_resolve_unit(s->name, seq);   /* compile in THIS task */
    if (!entry) {
        tm_printf((const UB *)"[selfc-proc] '%s'@%u: resolve failed\n",
                  (const UB *)s->name, (unsigned)seq);
        s->dead = 1;
        if (s->evaluating) s->ev.state = SELFC_EV_NOSTART;   /* 2-5: unmeasured */
        return -1;
    }
    sup_new_version(s);
    if (sup_spawn(s, (void (*)(void))entry, seq) < 0) {
        if (s->evaluating) s->ev.state = SELFC_EV_NOSTART;
        return -1;
    }
    /* 2-5: an eval run is not a germination of the unit's life (its reap is
     * not a REAP either); the eval leaves one kind-10 entry instead. */
    if (!s->evaluating) {
        (void)lm_self_append_unit_event(LM_UNIT_EV_GERM, seq, 0);
        world_note_rebuild();
    }
    tm_printf((const UB *)"[selfc-proc] germinated '%s'@%u as pid %d "
              "(probation %ums — a crash here is REAPED, not fatal)\n",
              (const UB *)s->name, (unsigned)seq, (int)s->pid, (unsigned)selfc_probation_ms);
    return 0;
}

/* ENQUEUE a germination (called from the shell task). The supervisor task
 * compiles + fork()s — the shell task (which owns the console stdin) never
 * forks and never runs tcc concurrently with the supervisor. Returns 0. */
int selfc_germ_launch(const char *name, U4 unit_seq)
{
    if (!name) return -1;
    SELFC_SUP *s = sup_alloc(name);
    if (!s) { tm_printf((const UB *)"[selfc-proc] supervisor table full\n"); return -1; }
    if (sup_busy(s)) {
        tm_printf((const UB *)"[selfc-proc] '%s' already germinating/running\n",
                  (const UB *)name);
        return -1;
    }
    s->stopping    = 0;
    s->pending_seq = unit_seq;
    s->want_spawn  = 1;         /* the supervisor task picks this up */
    return 0;
}

/* ------------------------------------------------------------------ */
/* the supervisor task: poll waitpid(WNOHANG), drain frames, act.      */
/* ------------------------------------------------------------------ */

/* one supervisor pass: service pending launches (fork HERE, in the supervisor
 * task), drain frames, reap exited germs + roll back. MUST run only in the
 * supervisor task — it fork()s, and forking from the shell task corrupts the
 * shell's stdin (the COW child re-enters the cooperative scheduler). */
void selfc_proc_pump(void)
{
    /* SELF-DEFENSE against the fork/cooperative-scheduler hazard: if a germ
     * CHILD ever re-enters supervisor code (its COW copy of the kernel can
     * resume the supervisor task after entry() yields/blocks), it must NOT
     * fork/waitpid as if it were the parent — it must just die. selfc_in_child
     * is set as the child's first action, so this is a reliable guard. */
    if (selfc_in_child) _exit(0);
    for (int i = 0; i < SELFC_SUP_MAX; i++) {
        SELFC_SUP *s = &sup[i];
        if (!s->used) continue;
        if (s->want_spawn && s->pid <= 0) {
            s->busy = 1;
            sup_do_spawn_request(s);                                /* fork here */
            s->busy = 0;
        } else if (s->respawn && (W)(sp_now_ms() - s->respawn_at) >= 0) {
            s->busy = 1;
            s->respawn = 0;
            if (sup_spawn(s, s->entry, s->running_seq) == 0)
                (void)lm_self_append_unit_event(LM_UNIT_EV_GERM, s->running_seq, 0);
            s->busy = 0;
        }
        if (s->pid <= 0) continue;
        sup_drain_frames(s);
        int status;
        struct rusage ru;
        memset(&ru, 0, sizeof ru);
        s->busy = 1;
        pid_t r = wait4(s->pid, &status, WNOHANG, &ru);   /* 2-5: + rusage */
        if (r == s->pid) {
            sup_drain_frames(s);          /* drain any last frames */
            sup_on_death(s, status, &ru); /* may rollback -> sup_spawn (in-task) */
        }
        s->busy = 0;
    }
}

void selfc_proc_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    for (;;) {
        selfc_proc_pump();
        tk_dly_tsk(SELFC_SUP_POLL_MS);
    }
}

/* ------------------------------------------------------------------ */
/* cert read hooks                                                     */
/* ------------------------------------------------------------------ */

int selfc_sup_running_seq(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    if (!s || s->pid <= 0) return -1;
    return (int)s->running_seq;
}
int selfc_sup_is_busy(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    return s && sup_busy(s);
}
int selfc_sup_seq_is_bad(const char *name, U4 seq)
{
    SELFC_SUP *s = sup_find(name);
    return (s && seq_is_bad(s, seq)) ? 1 : 0;
}
int selfc_sup_deaths(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    return s ? s->total_deaths : -1;       /* cumulative deaths (§5.2)        */
}
int selfc_sup_is_dead(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    return (s && s->dead) ? 1 : 0;
}
/* ROADMAP 2-3: `selfc retire` stops the running germ of <name> (and drops a
 * pending launch or respawn; when the supervisor is just between two germs,
 * sup_spawn sees `stopping`). The supervisor reaps it and does not roll back.
 * Returns 1 if a germ was signalled or is being stopped. Called from the
 * shell task; the kill is async. */
int selfc_sup_stop(const char *name)
{
    if (selfc_in_child) _exit(0);
    SELFC_SUP *s = sup_find(name);
    if (!s) return 0;
    s->want_spawn = 0;
    s->respawn    = 0;
    if (s->pid <= 0 && !s->busy) return 0;
    s->stopping = 1;
    if (s->pid > 0) kill(s->pid, SIGKILL);
    return 1;
}
/* ROADMAP 2-5: queue one eval run of <name>@<seq> with a CPU budget of
 * cpu_s seconds (the supervisor compiles + forks it, as for a launch). The
 * shell restores the budget with selfc_sup_set_cpu_budget(0) after. */
int selfc_sup_eval_start(const char *name, U4 seq, UW cpu_s, int again)
{
    if (selfc_in_child) _exit(0);
    if (!name) return -1;
    SELFC_SUP *was = sup_find(name);
    int fresh = (was == NULL) || (again && was->eval_fresh);
    SELFC_SUP *s = sup_alloc(name);
    if (!s) { tm_printf((const UB *)"[selfc-proc] supervisor table full\n"); return -1; }
    if (sup_busy(s)) {
        tm_printf((const UB *)"[selfc-proc] '%s' already germinating/running — "
                  "not evaluated\n", (const UB *)name);
        if (fresh) s->used = 0;
        return -1;
    }
    memset(&s->ev, 0, sizeof s->ev);
    s->ev.state    = SELFC_EV_RUNNING;
    s->ev.out_hash = 2166136261u;          /* FNV-1a basis */
    s->evaluating  = 1;
    s->eval_fresh  = fresh;
    s->eval_reuse  = again;
    s->eval_cpu_s  = cpu_s ? cpu_s : SELFC_RLIMIT_CPU_S;
    s->stopping    = 0;
    s->pending_seq = seq;
    s->want_spawn  = 1;
    return 0;
}
/* 1 when the run is over (ended or could not start); *out has what it did. */
int selfc_sup_eval_poll(const char *name, SELFC_EVAL_RUN *out)
{
    SELFC_SUP *s = sup_find(name);
    if (!s || !s->evaluating) {
        if (out) { memset(out, 0, sizeof *out); out->state = SELFC_EV_NOSTART; }
        return 1;
    }
    /* busy: the supervisor is still putting the slot away (run 2 needs it) */
    if (s->ev.state == SELFC_EV_RUNNING || s->busy) return 0;
    if (out) *out = s->ev;
    s->evaluating = 0;
    return 1;
}
/* after the two runs: give back a slot the eval borrowed. */
void selfc_sup_eval_done(const char *name)
{
    SELFC_SUP *s = sup_find(name);
    if (s && s->eval_fresh && !s->evaluating && !sup_busy(s)) {
        memset(s, 0, sizeof *s);
        s->pid = -1; s->wire_fd = -1;
    }
}
void selfc_sup_eval_stop(const char *name)
{
    if (selfc_in_child) _exit(0);
    SELFC_SUP *s = sup_find(name);
    if (!s || !s->evaluating || s->pid <= 0) return;
    s->ev.stopped = 1;
    kill(s->pid, SIGKILL);
}
void selfc_sup_set_probation(UW ms) { selfc_probation_ms = ms; }
void selfc_sup_set_cpu_budget(UW s) { selfc_rlimit_cpu_s = s ? s : SELFC_RLIMIT_CPU_S; }
void selfc_sup_reset(void)
{
    if (selfc_in_child) _exit(0);       /* a child must never reap/kill germs */
    /* Stop every germ the way `retire` does and let the supervisor task reap
     * it (bounded): a reap here raced the supervisor's, which took the SIGKILL
     * for a death in probation (version BAD, a rollback germ nobody watched). */
    int live = 0;
    for (int i = 0; i < SELFC_SUP_MAX; i++)
        if (sup[i].used) (void)selfc_sup_stop(sup[i].name);
    for (int t = 0; t < 100; t++) {             /* up to ~5 s (a compile) */
        live = 0;
        for (int i = 0; i < SELFC_SUP_MAX; i++)
            if (sup[i].used && sup_busy(&sup[i])) live++;
        if (!live) break;
        tk_dly_tsk(50);
    }
    for (int i = 0; i < SELFC_SUP_MAX; i++) {
        if (sup[i].used && sup_busy(&sup[i])) continue;   /* still the supervisor's */
        if (sup[i].used) sup_release_germ(&sup[i]);
        memset(&sup[i], 0, sizeof sup[i]);
        sup[i].pid = -1; sup[i].wire_fd = -1;
    }
    if (live) return;                   /* the sweep below would take its reap */
    /* sweep up ANY orphan germ (incl. COW children the fork/scheduler hazard
     * may have spawned outside the table): SIGKILL the process group's stray
     * children and reap them non-blocking, so none linger holding inherited
     * pipe fds after the cert. */
    {
        pid_t r; int st, guard = 0;
        while ((r = waitpid(-1, &st, WNOHANG)) > 0 && guard++ < 64) { /* drain */ }
    }
}

#endif /* HAVE_LIBTCC */
