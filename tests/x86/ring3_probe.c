/*
 * ring3_probe.c — the ring-3 half of run_ring3_sys.sh
 *
 *   exec probe.elf          every check, one "[r3] PASS|FAIL <name>" each
 *   exec probe.elf leak     end while fds, a pipe, an AI job, a child task, a
 *                           cyclic handler, a semaphore, an event flag, a
 *                           mutex and a port are still there
 *   spawn leak.elf          (a copy; spawn passes no arguments) as "leak"
 *   exec probe.elf cfault   a child task writes to kernel memory
 *   exec probe.elf foreign  tries to change every task and object of the kernel
 *   exec probe.elf fill     writes to all memory a program may have
 *   spawn resX.elf          (a copy) resident X: answers questions, checks its memory each time
 *   exec probe.elf ask X..  asks the residents X.. five times each
 *   exec probe.elf stop X   ends resident X, then still reads the console
 *   exec probe.elf virgin   its memory holds nothing of an earlier program
 *   exec probe.elf other    asks the kernel to write to the Linux region (native ELF)
 *   exec probe.elf poke     writes to the Linux region itself: must fault
 *   exec probe.elf udp      prints the datagrams that came in while it slept
 */
#include "plibc.h"

#define KADDR  0x03f00000u          /* kernel heap: never a user address */

static int nfail;

static void check(const char *name, int ok, int got)
{
    if (!ok) nfail++;
    plib_puts(ok ? "[r3] PASS " : "[r3] FAIL ");
    plib_puts(name);
    if (!ok) { plib_puts(" got="); plib_puti(got); }
    plib_puts("\r\n");
}

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static inline unsigned cs(void) { unsigned v; asm volatile("mov %%cs,%0" : "=r"(v)); return v & 0xffff; }
static inline unsigned ds(void) { unsigned v; asm volatile("mov %%ds,%0" : "=r"(v)); return v & 0xffff; }
static inline unsigned es(void) { unsigned v; asm volatile("mov %%es,%0" : "=r"(v)); return v & 0xffff; }

static int mk(void (*fn)(int, void *), int pri, void *ex)
{
    PK_CRE_TSK t = { fn, pri, 0, SCHED_FIFO, 0, ex };
    return tk_cre_tsk(&t);
}

/* ---- tasks -------------------------------------------------------- */

static volatile unsigned c_cs, c_runs, c_arg, c_ex, c_ext;
static volatile int c_mbf = -1, c_snd = -1;

static void t_returns(int stacd, void *ex)
{
    c_cs = cs(); c_arg = (unsigned)stacd; c_ex = (unsigned)ex; c_runs++;
}
static void t_ext(int s, void *e)
{
    (void)s; (void)e;
    char local[8] = "stack";
    c_snd = tk_snd_mbf(c_mbf, local, 6, 0);     /* a buffer on its own stack */
    tk_ext_tsk();
    c_ext = 1;                                  /* must not get here */
}
static void t_sleeps(int s, void *e) { (void)s; (void)e; tk_slp_tsk(TMO_FEVR); }

static void test_tasks(void)
{
    int t = mk(t_returns, 7, (void *)0x1234);
    tk_sta_tsk(t, 42); tk_dly_tsk(20);
    check("child-in-ring3", c_cs == 0x23, (int)c_cs);
    check("child-args", c_arg == 42 && c_ex == 0x1234, (int)c_arg);
    PK_REF_TSK r = { 0, 0, 0, 0 };
    int e = tk_ref_tsk(t, &r);
    check("child-returned", e == 0 && r.state == 16, r.state);     /* TTS_DMT */
    e = tk_sta_tsk(t, 1); tk_dly_tsk(20);
    check("child-restarts", e == 0 && c_runs == 2, (int)c_runs);
    e = tk_del_tsk(t);
    check("child-del", e == 0, e);

    static char mb[64];
    PK_CMBF m = { 0, sizeof(mb), 16, mb };
    c_mbf = tk_cre_mbf(&m);
    t = mk(t_ext, 7, 0);
    tk_sta_tsk(t, 0); tk_dly_tsk(20);
    char got[16] = { 0 };
    e = tk_rcv_mbf(c_mbf, got, 0);
    check("child-stack-buffer", c_snd == 0 && e == 6 && got[4] == 'k', e);
    check("tk_ext_tsk", c_ext == 0 && tk_del_tsk(t) == 0, (int)c_ext);
    tk_del_mbf(c_mbf);

    int i;
    for (i = 0; i < 40; i++) {
        t = mk(t_sleeps, 7, 0);
        if (t < 0) break;
        tk_sta_tsk(t, 0); tk_dly_tsk(10);
        if (tk_ter_tsk(t) != 0 || tk_del_tsk(t) != 0) break;
    }
    check("ter-del-40", i == 40, i);

    check("chg_slt-range", tk_chg_slt(0x3ffffff, 100) < 0, 0);
    check("chg_slt-self", tk_chg_slt(0, 100) == 0, 0);
    r.pri = 0;
    e = tk_ref_tsk(0, &r);
    check("ref_tsk-self", e == 0 && r.pri == 8 && r.slice_ms == 100, r.slice_ms);
    PK_CRE_TSK k = { (void (*)(int, void *))KADDR, 9, 0, 0, 0, 0 };
    check("task-in-kernel", tk_cre_tsk(&k) < 0, 0);
}

/* ---- handlers ----------------------------------------------------- */

static volatile unsigned h_cs, h_n, a_cs, a_n;
static void h_cyc(void) { h_cs = cs(); h_n++; }
static void h_alm(void) { a_cs = cs(); a_n++; }

static void test_handlers(void)
{
    PK_CCYC c = { TA_CYC_STA, h_cyc, 50, 0 };
    PK_CALM a = { 0, h_alm };
    int ci = tk_cre_cyc(&c), ai = tk_cre_alm(&a);
    tk_sta_alm(ai, 100);
    tk_dly_tsk(420);
    check("cyc-in-ring3", h_cs == 0x23 && h_n >= 4, (int)h_n);
    check("alm-in-ring3", a_cs == 0x23 && a_n == 1, (int)a_n);
    int e = tk_del_cyc(ci) | tk_del_alm(ai);
    unsigned n = h_n; tk_dly_tsk(150);
    check("cyc-del", e == 0 && h_n == n, e);
}

/* ---- segments ----------------------------------------------------- */

static void test_segs(void)
{
    sys_getpid();
    unsigned a = ds(), b = es();
    check("ds-es-after-syscall", a == 0x2b && b == 0x2b, (int)a);
    unsigned bad = 0;       /* and after timer interrupts */
    for (int i = 0; i < 40000000; i++) if (ds() != 0x2b) { bad = 1; break; }
    check("ds-after-irq", !bad, (int)bad);
}

/* ---- user pointers ------------------------------------------------ */

static void test_pointers(void)
{
    static char buf[256] __attribute__((aligned(16)));
    PK_CMBF m = { 0, 256, 64, (void *)KADDR };
    check("mbf-kernel-buf", tk_cre_mbf(&m) < 0, 0);
    PK_CMPL l = { 0, 256, (void *)KADDR };
    check("mpl-kernel-buf", tk_cre_mpl(&l) < 0, 0);
    PK_CMPF f = { 0, 4, 32, (void *)KADDR };
    check("mpf-kernel-buf", tk_cre_mpf(&f) < 0, 0);
    PK_CMPF o = { 0, 65537, 65536, buf };
    check("mpf-size-overflow", tk_cre_mpf(&o) < 0, 0);
    int e = sys_readdir("/", (PK_SYS_DIRENT *)KADDR, 4);
    check("readdir-kernel-out", e < 0, e);
    e = sys_readdir((const char *)KADDR, (PK_SYS_DIRENT *)buf, 1);
    check("readdir-kernel-path", e < 0, e);
    e = sys_open((const char *)0x100000, O_RDONLY);
    check("open-kernel-path", e < 0, e);

    /* the reply of a rendezvous (maxrmsz) must fit as well */
    PK_CPOR p = { 0, 64, 1024 };
    int por = tk_cre_por(&p);
    e = tk_cal_por(por, 1, (void *)(0x1000000 - 8), 4, 0);
    check("cal_por-reply-room", e == -1, e);
    tk_del_por(por);
}

/* ---- kernel links must not lie in user memory --------------------- */

typedef struct { PK_MSG h; int pri; int v; } MSG;

static void test_links(void)
{
    static MSG a, b;
    PK_MSG *r = 0;
    int mbx = tk_cre_mbx(0);
    tk_snd_mbx(mbx, &a.h); tk_snd_mbx(mbx, &b.h);
    a.h.msgque[0] = (void *)KADDR;              /* "next message" */
    tk_rcv_mbx(mbx, &r, 0);
    int ok = (r == &a.h);
    r = 0;
    int e = tk_rcv_mbx(mbx, &r, 0);
    check("mbx-poisoned-link", ok && e == 0 && r == &b.h, (int)r);
    tk_del_mbx(mbx);

    mbx = tk_cre_mbx(TA_MPRI);
    a.pri = 5; b.pri = 2;
    tk_snd_mbx(mbx, &a.h); tk_snd_mbx(mbx, &b.h);
    r = 0; tk_rcv_mbx(mbx, &r, 0);
    check("mbx-priority", r == &b.h, (int)r);
    tk_del_mbx(mbx);

    static char ring[128] __attribute__((aligned(16)));
    PK_CMBF m = { 0, sizeof(ring), 32, ring };
    int q = tk_cre_mbf(&m);
    tk_snd_mbf(q, "0123456789", 10, 0);
    for (unsigned i = 0; i < sizeof(ring) / 4; i++) ((unsigned *)ring)[i] = 0x30;
    static char out[64];
    e = tk_rcv_mbf(q, out, 0);
    check("mbf-poisoned-header", e == 10 && out[9] == '9', e);
    check("mbf-rcv-room", tk_rcv_mbf(q, (void *)(0x1000000 - 8), 0) == -1, 0);
    tk_del_mbf(q);

    static char pool[1024] __attribute__((aligned(16)));
    PK_CMPL l = { 0, sizeof(pool), pool };
    int mpl = tk_cre_mpl(&l);
    char *x = tk_get_mpl(mpl, 64, 0), *y = tk_get_mpl(mpl, 64, 0);
    int in = x >= pool && y >= pool && x + 64 <= pool + 1024 && y + 64 <= pool + 1024;
    tk_rel_mpl(mpl, x);
    for (unsigned i = 0; i < sizeof(pool) / 4; i++) ((unsigned *)pool)[i] = KADDR;
    char *z = tk_get_mpl(mpl, 64, 0);
    check("mpl-poisoned-links", in && z >= pool && z + 64 <= pool + 1024, (int)z);
    check("mpl-double-free", tk_rel_mpl(mpl, y) == 0 && tk_rel_mpl(mpl, y) < 0, 0);
    check("mpl-empty-is-null", tk_get_mpl(mpl, 1000, 0) == 0, 0);
    tk_del_mpl(mpl);

    PK_CMPF f = { 0, 4, 32, pool };
    int mpf = tk_cre_mpf(&f);
    x = tk_get_mpf(mpf, 0); y = tk_get_mpf(mpf, 0);
    tk_rel_mpf(mpf, x); tk_rel_mpf(mpf, y);
    for (unsigned i = 0; i < 32; i++) ((unsigned *)pool)[i] = KADDR;
    tk_get_mpf(mpf, 0);
    z = tk_get_mpf(mpf, 0);
    check("mpf-poisoned-links", z >= pool && z < pool + 128, (int)z);
    tk_del_mpf(mpf);
}

/* ---- pipes -------------------------------------------------------- */

static volatile int w_ret = -99;
static void t_writer(int fd, void *e)
{
    (void)e;
    static char big[400];
    w_ret = sys_write(fd, big, sizeof(big));    /* more than the pipe holds */
}

static void test_pipes(void)
{
    int p[2];
    char b[16];
    int e = sys_pipe(p);
    sys_write(p[1], "abc", 3); sys_close(p[1]);
    int n = sys_read(p[0], b, 16);
    check("pipe-eof-no-extra-byte", e == 0 && n == 3, n);
    n = sys_read(p[0], b, 16);
    check("pipe-eof-stays", n == 0, n);
    sys_close(p[0]);

    int i;
    for (i = 0; i < 300; i++) {
        if (sys_pipe(p) != 0) break;
        if (sys_write(p[1], "x", 1) != 1) break;
        if (i & 1) { sys_close(p[1]); sys_close(p[0]); }
        else       { sys_close(p[0]); sys_close(p[1]); }
    }
    check("pipe-300-rounds", i == 300, i);

    sys_pipe(p);
    int t = mk(t_writer, 7, 0);
    tk_sta_tsk(t, p[1]); tk_dly_tsk(20);
    int blocked = (w_ret == -99);
    sys_close(p[0]); tk_dly_tsk(20);
    check("pipe-writer-released", blocked && w_ret == 256, w_ret);
    sys_close(p[1]); tk_ter_tsk(t); tk_del_tsk(t);
}

/* ---- files, heap, AI ---------------------------------------------- */

static void test_rest(void)
{
    char b[4] = { 0 };
    int fd = sys_open("/ten.txt", O_RDONLY);     /* "0123456789" */
    sys_read(fd, b, 2);
    int e = sys_lseek(fd, 0, SEEK_CUR);
    check("lseek-cur", e == 2, e);
    e = sys_lseek(fd, -4, SEEK_END);
    sys_read(fd, b, 1);
    check("lseek-end", e == 6 && b[0] == '6', e);
    e = __sc(19, fd, 3, 0); sys_read(fd, b, 1);
    check("linux-lseek", e == 3 && b[0] == '3', e);
    e = sys_lseek(fd, -1, SEEK_SET);
    check("lseek-negative", e == -1, e);

    int i, d = -1;
    for (i = 0; i < 20; i++) {
        d = sys_dup(fd);
        if (d < 0) break;
        sys_close(d);
    }
    check("dup-close-20", i == 20, i);
    sys_close(fd);

    int b0 = __sc(45, 0, 0, 0);
    e = __sc(192, 0, (int)0xfff00000, 0);
    check("mmap2-wrap", e < 0 && __sc(45, 0, 0, 0) == b0, e);
    e = __sc(192, 0, 4096, 0);
    check("mmap2", e >= b0 && (e & 0xfff) == 0, e);

    for (i = 0; i < 600; i++) {
        int s = sys_ai_submit(0);
        if (s < 0 || sys_ai_wait(s, 2000) < 0) break;
    }
    check("ai-600-jobs", i == 600, i);
}

/* ---- whose objects ------------------------------------------------- */

#define ENOEXS  (-42)

static int o_sem, o_flg, o_mtx;
static volatile int o_child = -1;
static void t_shares(int main_tid, void *e)
{
    (void)e;
    int r = tk_loc_mtx(o_mtx, 0) | tk_unl_mtx(o_mtx);
    r |= tk_set_flg(o_flg, 2) | tk_sig_sem(o_sem, 1) | tk_wup_tsk(main_tid);
    o_child = r;
}

/* Nothing here changes a foreign object, so the old kernel lives on */
static void test_owner(void)
{
    static int out[8];
    int i, n = 0, r = 0;
    for (i = 1; i <= 256; i++) if (tk_ref_sem(i, (void *)out) >= 0) n++;
    check("kernel-semaphores-hidden", n == 0, n);
    for (n = 0, i = 1; i <= 16; i++) if (__sc(0x134, i, (int)out, 0) >= 0) n++;
    check("kernel-mutexes-hidden", n == 0, n);
    int me = sys_getpid();
    for (n = 0, i = 1; i <= 128; i++)
        if (i != me && (tk_ref_tsk(i, (void *)out) >= 0 || tk_can_wup(i) >= 0)) n++;
    check("kernel-tasks-hidden", n == 0, n);
    static char buf[128];
    for (n = 0, i = 0; i < 640; i++) if (sys_topic_sub(i, buf, 128, 0) != ENOEXS) n++;
    check("kernel-topic-handles-refused", n == 0, n);

    /* the program's own ones work, for its child tasks as well */
    PK_CSEM s = { 0, 0, 4 };
    PK_CFLG f = { 0, 1 };
    PK_CMTX m = { 0, 0 };
    PK_CPOR p = { 0, 16, 16 };
    o_sem = tk_cre_sem(&s); o_flg = tk_cre_flg(&f); o_mtx = tk_cre_mtx(&m);
    int por = tk_cre_por(&p);
    int t = mk(t_shares, 7, 0);
    tk_sta_tsk(t, me);
    int w = tk_slp_tsk(1000);
    unsigned got = 0;
    r = tk_wai_sem(o_sem, 1, 1000) | tk_wai_flg(o_flg, 3, 0, &got, 1000);
    check("own-objects-shared-with-a-child", o_child == 0 && w == 0 && r == 0 && got == 3,
          o_child ? o_child : w ? w : r);
    r = tk_del_sem(o_sem) | tk_del_flg(o_flg) | tk_del_mtx(o_mtx) | tk_del_por(por)
        | tk_del_tsk(t);
    check("own-objects-deleted", r == 0, r);
    check("deleted-is-gone", tk_sig_sem(o_sem, 1) == ENOEXS && tk_del_mtx(o_mtx) == ENOEXS, 0);
}

/* Everything a program could do to the kernel's objects: all of it refused */
static void foreign(void)
{
    static int out[8];
    int i, n = 0, me = sys_getpid();
    for (i = 1; i <= 256; i++)
        if (tk_sig_sem(i, 1) >= 0 || tk_wai_sem(i, 1, 0) >= 0 || tk_del_sem(i) >= 0) n++;
    for (i = 1; i <= 16; i++) {
        if (tk_loc_mtx(i, 0) >= 0 || tk_del_mtx(i) >= 0) n++;
        if (tk_set_flg(i, 1) >= 0 || tk_del_flg(i) >= 0 || tk_del_por(i) >= 0) n++;
        if (tk_del_cyc(i) >= 0 || __sc(0x173, i, 0, 0) >= 0) n++;
    }
    for (i = 1; i <= 128; i++) {
        if (i == me) continue;
        if (tk_wup_tsk(i) >= 0 || tk_chg_pri(i, 30) >= 0 || tk_chg_slt(i, 10) >= 0 ||
            tk_rel_wai(i) >= 0 || tk_sus_tsk(i) >= 0 || tk_ter_tsk(i) >= 0 ||
            tk_ref_tsk(i, (void *)out) >= 0) n++;
    }
    for (i = 0; i < 640; i++) if (__sc(0x223, i, 0, 0) >= 0) n++;   /* topic close */
    for (i = 3; i < 11; i++) if (sys_close(i) >= 0) n++;
    check("nothing-of-the-kernel-reached", n == 0, n);
}

/* Region A from behind this image up to the child stacks, and the unused part
 * of the main stack: all of it is the program's */
static void fill(void)
{
    static char last;
    unsigned *a = (unsigned *)0x480000, *b = (unsigned *)0xFD0000;
    if ((unsigned)&last >= 0x480000) { check("probe-too-big", 0, 0); return; }
    for (unsigned *p = a; p < b; p++) *p = 0xA5A5A5A5;
    for (unsigned *p = (unsigned *)0xFE0000; p < (unsigned *)0xFFE000; p++) *p = 0xA5A5A5A5;
    tk_dly_tsk(200);                /* the kernel goes on working meanwhile */
    unsigned bad = 0;
    for (unsigned *p = a; p < b; p++) if (*p != 0xA5A5A5A5) bad++;
    check("the-kernel-keeps-out-of-it", bad == 0, (int)bad);
}

/* ---- several programs at once ------------------------------------- */

#define PAT_N  16384
extern char _start[];
static unsigned pat[PAT_N];         /* the same address in every copy */
static volatile unsigned r_ticks, r_child;
static void h_res(void) { r_ticks++; }
static void t_res(int s, void *e) { (void)s; (void)e; for (;;) { r_child++; tk_dly_tsk(30); } }

static unsigned code_sum(void)
{
    unsigned s = 0, *p = (unsigned *)((unsigned)_start & ~0xfffu);
    for (int i = 0; i < 1024; i++) s = s * 31 + p[i];
    return s;
}
static unsigned gs0(void) { unsigned v; asm volatile("mov %%gs:0,%0" : "=r"(v)); return v; }
static unsigned answer(unsigned id, unsigned q) { return (q * 1103515245u + 12345u) ^ id; }

static int topic(const char *k, char id)
{
    char n[8] = { 'r', 'e', 's', '/', k[0], id, 0 };
    return sys_topic_open(n, 0);        /* LATEST_ONLY */
}

static void resident(char id)
{
    int is_linux = (unsigned)_start >= 0x08000000;
    int q = topic("q", id), a = topic("a", id);
    unsigned sum = code_sum(), tls = is_linux ? gs0() : 0, last = 0;
    float f = 1.0f;
    for (int i = 0; i < PAT_N; i++) pat[i] = id * 0x01010101u + i;
    int t = mk(t_res, 9, 0);
    tk_sta_tsk(t, 0);
    PK_CCYC c = { TA_CYC_STA, h_res, 40, 0 };
    if (q < 0 || a < 0 || t < 0 || tk_cre_cyc(&c) < 0) plib_puts("[r3] FAIL resident-start\r\n");
    plib_puts("[r3] resident up\r\n");
    for (;;) {
        unsigned m[2] = { 0, 0 };
        tk_dly_tsk(20);
        f = f * 1.5f; if (f > 1000.0f) f /= 1000.0f;
        if (sys_topic_sub(q, m, 4, 0) < 4 || m[0] == last) continue;
        last = m[0];
        if (last == 0xdeadu) sys_exit(0);
        int ok = code_sum() == sum && (!is_linux || gs0() == tls);
        for (int i = 0; i < PAT_N; i++) if (pat[i] != id * 0x01010101u + i) ok = 0;
        unsigned t0 = r_ticks, c0 = r_child;
        tk_dly_tsk(120);
        if (r_ticks == t0 || r_child == c0) ok = 0;     /* its tasks run too */
        unsigned r[2] = { last, answer(id, last) + !ok };
        sys_topic_pub(a, r, 8);
    }
}

static int ask(char id, unsigned q)
{
    int h = topic("q", id), a = topic("a", id), ok = 0;
    unsigned r[2];
    sys_topic_pub(h, &q, 4);
    for (int i = 0; i < 100 && !ok; i++) {
        tk_dly_tsk(20);
        if (sys_topic_sub(a, r, 8, 0) == 8 && r[0] == q) ok = r[1] == answer(id, q) ? 1 : -1;
    }
    sys_topic_close(h); sys_topic_close(a);
    return ok;
}

static void ask_all(const char *ids)
{
    PK_SYSTIM tm;
    tk_get_otm(&tm);
    for (int k = 0; k < 5; k++)
        for (const char *p = ids; *p; p++) {
            int r = ask(*p, (tm.lo << 4) + k + 1);
            if (r != 1) {
                char n[] = "resident-?-answers";
                n[9] = *p; check(n, 0, r);
                return;
            }
        }
    check("residents-answer", pat[0] == 0, (int)pat[0]);
}

static void stop(const char *id)
{
    ask(id[0], 0xdeadu);
    char b[4] = { 0 };
    plib_puts("[r3] type x\r\n");
    int n;
    while ((n = sys_read(0, b, 1)) == 1 && b[0] != 'x') { }
    check("console-stays-with-the-program", n == 1, n);
}

static void virgin(void)
{
    unsigned n = 0;
    for (unsigned *p = (unsigned *)0x480000; p < (unsigned *)0xFD0000; p++) n += *p != 0;
    check("memory-is-zero-at-start", n == 0, (int)n);
}

static void other(void)
{
    int e = sys_getcwd((char *)0x08100000, 64);
    check("kernel-does-not-write-there", e < 0, e);
}

static void udp(void)
{
    static char d[512];
    check("udp-bind", sys_udp_bind(7777) == 0, 0);
    PK_SYS_UDP_RECV r = { .port = 7777, .buf = d, .buflen = sizeof(d) };
    for (int round = 0; round < 3; round++) {
        plib_puts("[r3] udp: send now\r\n");
        tk_dly_tsk(2000);
        plib_puts("[r3] udp: got ");
        r.timeout_ms = 0;
        for (int n; (n = sys_udp_recv(&r)) >= 0; ) {
            sys_write(1, d, 1);             /* datagram k is k+1 times 'a'+k */
            if (n != d[0] - 'a' + 1 || d[n - 1] != d[0]) plib_puts("!");
        }
        plib_puts(".\r\n");
    }
}

static void leave_things_behind(void)
{
    int p[2];
    int fd = sys_open("/ten.txt", O_RDONLY);
    int d = sys_dup(fd), q = sys_pipe(p), s = sys_ai_submit(0);
    int t = mk(t_sleeps, 7, 0);
    tk_sta_tsk(t, 0);
    PK_CCYC c = { TA_CYC_STA, h_cyc, 20, 0 };
    int y = tk_cre_cyc(&c);
    static char pool[256] __attribute__((aligned(16)));
    PK_CMPL l = { 0, sizeof(pool), pool };
    int m = tk_cre_mpl(&l);
    PK_CSEM cs = { 0, 0, 1 };
    PK_CFLG cf = { 0, 0 };
    PK_CMTX cm = { 0, 0 };
    PK_CPOR cp = { 0, 16, 16 };
    int o = tk_cre_sem(&cs) > 0 && tk_cre_flg(&cf) > 0 && tk_cre_flg(&cf) > 0;
    int x = tk_cre_mtx(&cm);
    o = o && x > 0 && tk_loc_mtx(x, 0) == 0 && tk_cre_por(&cp) > 0;
    check("leak-round", fd >= 0 && d >= 0 && q == 0 && s >= 0 && t > 0 &&
                        y > 0 && m > 0, d);
    check("leak-round-objects", o, x);
}

static void t_faults(int s, void *e) { (void)s; (void)e; *(volatile int *)KADDR = 1; }

void probe_main(int *sp)
{
    int    argc = sp[0];
    char **argv = (char **)(sp + 1);
    const char *mode = argc >= 2 ? argv[1] : "";

    const char *self = argc >= 1 ? argv[0] : "";
    if (self[0] == 'r' && self[1] == 'e' && self[2] == 's') resident((char)(self[3] - 32));
    if (streq(self, "leak.elf") || streq(mode, "leak")) { leave_things_behind(); sys_exit(0); }
    if (streq(mode, "foreign")) { foreign(); sys_exit(nfail); }
    if (streq(mode, "fill"))    { fill();    sys_exit(nfail); }
    if (streq(mode, "ask"))     { ask_all(argv[2]); sys_exit(nfail); }
    if (streq(mode, "stop"))    { stop(argv[2]); sys_exit(nfail); }
    if (streq(mode, "virgin"))  { virgin();  sys_exit(nfail); }
    if (streq(mode, "other"))   { other();   sys_exit(nfail); }
    if (streq(mode, "poke"))    { *(volatile int *)0x08100000 = 1; check("poke", 0, 0); sys_exit(1); }
    if (streq(mode, "udp"))     { udp();     sys_exit(nfail); }
    if (streq(mode, "cfault")) {
        int t = mk(t_faults, 7, 0);
        tk_sta_tsk(t, 0);
        tk_slp_tsk(3000);
        plib_puts("[r3] FAIL child-fault-ends-program\r\n");
        sys_exit(1);
    }
    test_owner();
    test_segs();
    test_pointers();
    test_links();
    test_rest();
    test_pipes();
    test_handlers();
    test_tasks();
    plib_puts(nfail ? "[r3] probe: FAILED\r\n" : "[r3] probe: all passed\r\n");
    sys_exit(nfail ? 1 : 0);
}

asm(".globl _start\n_start:\n mov %esp,%eax\n push %eax\n call probe_main\n");
