/*
 *  arch/linux/selfc.c — self-compilation, first milestone.
 *
 *  "The OS can compile and deploy new code to itself" — until now that
 *  sentence was carried by the evolve pipeline, which outsources the
 *  compile to a mothership. This module brings the compiler INSIDE:
 *  the running kernel process embeds libtcc, compiles C source to
 *  memory (TCC_OUTPUT_MEMORY), resolves the new code against a small,
 *  explicit kernel-API table (tcc_add_symbol — we deliberately do NOT
 *  lean on -rdynamic, so compiled code can touch only what we hand it
 *  by name), and starts the entry point as a new T-Kernel task.
 *
 *  Source can come from two places:
 *    selfc demo          — a C string baked into this file
 *    selfc run <name>    — a p-fs object: code saved on ANY node in the
 *                          region replicates here via the ordinary P1
 *                          block gossip, and is then compiled and run
 *                          inside THIS node's kernel.
 *
 *  Honest limits (see docs/architecture/50-evolution/self-compile.md):
 *    - hosted (arch/linux) builds only; bare metal has no libtcc yet
 *    - compiled code runs with full kernel privilege — no verifier,
 *      no sandbox, no signatures yet
 *    - compiled units are never freed (their task may run forever)
 *
 *  Build: boot/linux[_x86_64] Makefiles auto-detect libtcc and add
 *  -DHAVE_LIBTCC -ltcc only when the link actually works for the
 *  target ABI. Without it this file degrades to a stub (the `selfc
 *  save` authoring verb still works — a node without a compiler can
 *  still write code for nodes that have one).
 */

#include "kernel.h"
#include <tmonitor.h>
#include "kdds.h"
#include "pfs_dag.h"
#include "pfs_block.h"
#include "mind_snap.h"     /* pfs_dag_head_id (hosted only) */
#include "lm_self.h"
#include "sign.h"          /* signing.md §4.2: signed unit manifest + allowlist */
#include "selfc.h"
#include "selfc_proc.h"
#include "drpc.h"          /* drpc_my_node: the ust/<node>/<name> records (2-3) */

#ifdef HAVE_LIBTCC
#include <libtcc.h>
#include <sys/mman.h>   /* hosted TU: exec memory for the relocated code */
#include <stdlib.h>     /* getenv — runtime SELFC_ISOLATE override        */
#include <string.h>     /* strncmp / memcmp                               */
#include <signal.h>     /* SIGSEGV — the [selfc-isolated] reap comparison */
#endif

/* ------------------------------------------------------------------ */
/* built-in demo source                                                */
/* ------------------------------------------------------------------ */
/* Compiled at runtime inside the kernel. It declares its own
 * prototypes for the (few) kernel APIs the selfc symbol table
 * exposes; there are no headers and no libc on the other side. */

static const char selfc_demo_src[] =
    "/* This translation unit never existed as a file. It was compiled\n"
    " * by libtcc inside the running p-kernel process and started as a\n"
    " * T-Kernel task. */\n"
    "int  tm_printf(const unsigned char *fmt, ...);\n"
    "int  tk_dly_tsk(unsigned int ms);\n"
    "int  kdds_open(const char *name, int qos);\n"
    "int  kdds_pub(int h, const void *data, int len);\n"
    "\n"
    "static int checksum(const char *s)\n"
    "{\n"
    "    int v = 0;\n"
    "    while (*s) v = v * 31 + *s++;\n"
    "    return v;\n"
    "}\n"
    "\n"
    "void selfc_main(void)\n"
    "{\n"
    "    const char msg[] = \"I was compiled at runtime inside the kernel\";\n"
    "    tm_printf((const unsigned char *)\"[selfc:demo] %s\\n\", msg);\n"
    "    tm_printf((const unsigned char *)\"[selfc:demo] my own checksum says %d\\n\",\n"
    "              checksum(msg));\n"
    "    int h = kdds_open(\"selfc/born\", 0 /* BEST_EFFORT */);\n"
    "    if (h >= 0 && kdds_pub(h, msg, (int)sizeof msg) == 0)\n"
    "        tm_printf((const unsigned char *)\"[selfc:demo] published %d bytes on selfc/born\\n\",\n"
    "                  (int)sizeof msg);\n"
    "    for (int i = 1; i <= 3; i++) {\n"
    "        tm_printf((const unsigned char *)\"[selfc:demo] alive, tick %d/3\\n\", i);\n"
    "        tk_dly_tsk(200);\n"
    "    }\n"
    "    tm_printf((const unsigned char *)\"[selfc:demo] done — returning to the kernel that built me\\n\");\n"
    "}\n";

/* `selfc save <name> crash|long` (ROADMAP 2-3, [selfc-states]): a version
 * that dies at once in its germ, and one that runs until it is stopped. */
static const char selfc_save_crash_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "void selfc_main(void){\n"
    "  tm_printf((const unsigned char *)\"dies now\\n\");\n"
    "  *(volatile int *)0 = 0;\n"
    "}\n";
static const char selfc_save_long_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "int tk_dly_tsk(unsigned int ms);\n"
    "void selfc_main(void){\n"
    "  for (int i = 1; ; i++) {\n"
    "    tm_printf((const unsigned char *)\"tick %d\\n\", i);\n"
    "    tk_dly_tsk(300);\n"
    "  }\n"
    "}\n";
/* `selfc save e echo` ([selfc-proc]): publishes on two topics of its own (one
 * BEST_EFFORT, one LATEST_ONLY) and reads both back, for as long as it runs.
 * A unit does not know its name, so this one must be saved as `e`. */
static const char selfc_save_echo_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "int tk_dly_tsk(unsigned int ms);\n"
    "int kdds_open(const char *name, int qos);\n"
    "int kdds_pub(int h, const void *data, int len);\n"
    "int kdds_sub(int h, void *buf, int buflen, int timeout_ms);\n"
    "void selfc_main(void){\n"
    "  int a = kdds_open(\"unit/e/a\", 0), b = kdds_open(\"unit/e/b\", 2);\n"
    "  int c = kdds_open(\"unit/e/a\", 0);   /* a pub does not wake its own handle */\n"
    "  for (int i = 1; ; i++) {\n"
    "    char s[2], x[8], y[8]; int p, q;\n"
    "    s[1] = '0' + i % 10;\n"
    "    s[0] = 'a'; kdds_pub(a, s, 2);\n"
    "    s[0] = 'b'; kdds_pub(b, s, 2);\n"
    "    p = kdds_sub(c, x, 8, 0); q = kdds_sub(b, y, 8, 0);\n"
    "    if (p == 2 && q == 2 && x[0] == 'a' && y[0] == 'b' && x[1] == s[1] && y[1] == s[1])\n"
    "      tm_printf((const unsigned char *)\"echo %d ok\\n\", i);\n"
    "    else tm_printf((const unsigned char *)\"echo %d bad a=%d b=%d\\n\", i, p, q);\n"
    "    tk_dly_tsk(60);\n"
    "  }\n"
    "}\n";

/* tcc cannot satisfy 7 register operands (measured: "asm constraint 6 ('r')
 * could not be satisfied"), so the 7 words go through one array in rbx.
 * Used by [selfc-rlimit] and by the [selfc-eval] write/noisy units below. */
#define SELFC_RL_SYS \
    "static long sc6(long n,long a,long b,long c,long d,long e,long f){\n" \
    "  long v[7]; long r;\n" \
    "  v[0]=n; v[1]=a; v[2]=b; v[3]=c; v[4]=d; v[5]=e; v[6]=f;\n" \
    "  __asm__ volatile(\"mov 8(%%rbx),%%rdi\\n mov 16(%%rbx),%%rsi\\n\"\n" \
    "    \" mov 24(%%rbx),%%rdx\\n mov 32(%%rbx),%%r10\\n mov 40(%%rbx),%%r8\\n\"\n" \
    "    \" mov 48(%%rbx),%%r9\\n mov 0(%%rbx),%%rax\\n syscall\"\n" \
    "    : \"=a\"(r) : \"b\"(v)\n" \
    "    : \"rcx\", \"rdi\", \"rsi\", \"rdx\", \"r10\", \"r8\", \"r9\", \"r11\", \"memory\");\n" \
    "  return r;\n" \
    "}\n"

/* `selfc save <name> spin|write|noisy|oom|broken` (ROADMAP 2-5, [selfc-eval]):
 * one way each to fail one must. spin burns CPU (M3), write writes a byte
 * with raw syscalls past the API table (M2: RLIMIT_FSIZE 0 -> SIGXFSZ),
 * noisy prints its pid (M4: each germ is a new process), broken does not
 * compile (unmeasured). write/noisy use x86_64 inline asm. */
static const char selfc_save_spin_src[] =
    "void selfc_main(void){ volatile unsigned long x = 0; for(;;) x++; }\n";
#if defined(__x86_64__)
static const char selfc_save_write_src[] =
    SELFC_RL_SYS
    "void selfc_main(void){\n"
    "  const char *p = \"/tmp/selfc-eval-probe\";\n"
    "  long fd = sc6(2, (long)p, 01|0100|01000, 0600, 0, 0, 0);  /* open */\n"
    "  if (fd < 0) sc6(231, 3, 0, 0, 0, 0, 0);\n"
    "  sc6(1, fd, (long)\"x\", 1, 0, 0, 0);           /* write 1 byte */\n"
    "  sc6(87, (long)p, 0, 0, 0, 0, 0);               /* unlink */\n"
    "}\n";
static const char selfc_save_noisy_src[] =
    SELFC_RL_SYS
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "void selfc_main(void){\n"
    "  tm_printf((const unsigned char *)\"my pid is %ld\\n\", sc6(39, 0, 0, 0, 0, 0, 0));\n"
    "}\n";
/* oom (SEV-EXIT, audit-302): 128 MiB anonymous mmap; under the eval's 64 MiB
 * RLIMIT_AS it is ENOMEM, no signal, and the unit exits 12 = only M1 fails */
static const char selfc_save_oom_src[] =
    SELFC_RL_SYS
    "void selfc_main(void){\n"
    "  long m = sc6(9, 0, 128L<<20, 3, 0x22, -1, 0);  /* mmap anon 128 MiB */\n"
    "  if (m < 0 && m > -4096) sc6(231, -m, 0, 0, 0, 0, 0);\n"
    "}\n";
#endif
static const char selfc_save_broken_src[] =
    "void selfc_main(void){ this is not C }\n";

/* ------------------------------------------------------------------ */
/* small local string helpers (no <string.h> needed)                   */
/* ------------------------------------------------------------------ */

static INT s_len(const char *s) { INT n = 0; while (s[n]) n++; return n; }

static void s_copy(char *dst, const char *src, INT max /* incl NUL */)
{
    INT i = 0;
    for (; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* token prefix match: line starts with word `b` followed by space/end */
static int tok_is(const UB *p, const UB *end, const char *b)
{
    INT i = 0;
    for (; b[i]; i++) {
        if (p + i >= end || p[i] != (UB)b[i]) return 0;
    }
    return (p + i >= end) || p[i] == ' ' || p[i] == '\t';
}

/* parse 64 hex chars from [*pp,end) into a 32-byte node pubkey; advance *pp.
 * Returns the byte count (32 on success, 0 on a short/malformed token). Used
 * by `selfc adopt key <hex>` (signing.md §4.2). */
static int selfc_parse_hexkey(const UB **pp, const UB *end,
                              U1 pk[ED25519_PUBLIC_KEY_LEN])
{
    const UB *p = *pp;
    int nib = 0; U1 cur = 0;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    while (p < end && nib < ED25519_PUBLIC_KEY_LEN * 2) {
        UB c = *p; U1 v;
        if (c >= '0' && c <= '9') v = (U1)(c - '0');
        else if (c >= 'a' && c <= 'f') v = (U1)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = (U1)(c - 'A' + 10);
        else break;
        cur = (U1)((cur << 4) | v);
        if (nib & 1) pk[nib / 2] = cur;
        nib++; p++;
    }
    *pp = p;
    return (nib == ED25519_PUBLIC_KEY_LEN * 2) ? ED25519_PUBLIC_KEY_LEN : 0;
}

#ifdef HAVE_LIBTCC

/* ------------------------------------------------------------------ */
/* the kernel-API table compiled code may link against                 */
/* ------------------------------------------------------------------ */
/* Explicit allowlist, passed symbol by symbol via tcc_add_symbol().
 * Anything not in this table is an unresolved symbol at relocate time
 * — compiled code cannot reach into the kernel by accident. (It can
 * still scribble on memory; see the privilege note in selfc.h.) */

/* LEGACY (in-kernel-task) table — full kernel privilege, same address
 * space. Kept ONLY for the disease phase (SELFC_ISOLATE=0): this is the
 * binding that lets a crashing unit kill the node (selfc-ring3.md §0.1). */
static const struct { const char *name; const void *fn; } selfc_api_legacy[] = {
    { "tm_printf",  (const void *)tm_printf  },   /* console output     */
    { "tk_slp_tsk", (const void *)tk_slp_tsk },   /* sleep (woken)      */
    { "tk_dly_tsk", (const void *)tk_dly_tsk },   /* delay ms           */
    { "kdds_open",  (const void *)kdds_open  },   /* pub/sub: open      */
    { "kdds_pub",   (const void *)kdds_pub   },   /* pub/sub: publish   */
    { "kdds_sub",   (const void *)kdds_sub   },   /* pub/sub: subscribe */
};
#define SELFC_API_LEGACY_N  ((INT)(sizeof selfc_api_legacy / sizeof selfc_api_legacy[0]))

/* ISOLATED (germ-process) table — the v1 capability set (selfc-ring3.md
 * §1.2). The same SYMBOL NAMES bind to PROXY stubs that marshal over the
 * socketpair to the parent (the hosted mirror of ring3's int 0x80).
 *   - tm_printf -> SELFC_SYS_LOG (rate-limited, [unit:<name>] prefix)
 *   - tk_dly_tsk -> child-local clock_nanosleep (no round-trip)
 *   - kdds_open/pub/sub -> SELFC_SYS_OPEN/PUB/SUB (topic confined to unit/<name>/)
 *   - tk_slp_tsk is REMOVED (no cross-process wakeup; a capability SHRINK).
 * A unit that names any other symbol (e.g. pfs_dag_save) is an UNRESOLVED
 * symbol at relocate time — it cannot even LINK against p-fs (the link-time
 * half of the capability boundary; the parent dispatcher is the runtime
 * half). */
static const struct { const char *name; const void *fn; } selfc_api_isolated[] = {
    { "tm_printf",  (const void *)selfc_proxy_printf    },
    { "tk_dly_tsk", (const void *)selfc_proxy_dly_tsk   },
    { "kdds_open",  (const void *)selfc_proxy_kdds_open },
    { "kdds_pub",   (const void *)selfc_proxy_kdds_pub  },
    { "kdds_sub",   (const void *)selfc_proxy_kdds_sub  },
};
#define SELFC_API_ISOLATED_N ((INT)(sizeof selfc_api_isolated / sizeof selfc_api_isolated[0]))

/* Isolation default is ON (SELFC_ISOLATE compiled-in 1); a runtime env var
 * SELFC_ISOLATE=0 forces the legacy in-task path — used ONLY by the disease
 * phase of the [selfc-isolated] gate (selfc-ring3.md §5.1). */
#ifndef SELFC_ISOLATE
#define SELFC_ISOLATE 1
#endif
static int selfc_isolation_on(void)
{
    const char *e = getenv("SELFC_ISOLATE");
    if (e && e[0] == '0') return 0;        /* explicit disease-phase opt-out */
    return SELFC_ISOLATE ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* compiled-unit registry                                              */
/* ------------------------------------------------------------------ */
/* Each unit keeps its TCCState alive forever: the memory holding the
 * generated code belongs to the state, and the spawned task may run
 * for the rest of the kernel's life. 8 units is plenty for the first
 * milestone. */

#define SELFC_UNIT_MAX 8
#define SELFC_WHAT_MAX 20

typedef struct {
    TCCState *st;
    void    (*entry)(void);
    ID        tid;
    char      what[SELFC_WHAT_MAX];
} SELFC_UNIT;

static SELFC_UNIT selfc_units[SELFC_UNIT_MAX];
static INT        selfc_nunits = 0;

/* libtcc error/warning sink -> kernel console */
static void selfc_tcc_err(void *opaque, const char *msg)
{
    (void)opaque;
    tm_printf((const UB *)"[selfc] tcc: %s\n", (const UB *)msg);
}

/* task wrapper: run the compiled entry, then exit the task cleanly */
static void selfc_runner(INT stacd, void *exinf)
{
    (void)stacd;
    SELFC_UNIT *u = (SELFC_UNIT *)exinf;
    u->entry();
    tk_ext_tsk();
}

/* ------------------------------------------------------------------ */
/* compile + relocate + resolve entry (the REUSED path; selfc-ring3.md  */
/* §6: "the fork point is inserted AFTER entry resolution; one compiler  */
/* integration in the tree, ever"). `isolated` selects the API table:    */
/* the isolated table binds the proxy stubs (for the germ child) — note  */
/* the compiled image is the SAME whether run in-task or in a germ; only */
/* the symbol BINDING differs. Returns the entry pointer (registered in  */
/* the unit table) or NULL on any failure (prints why).                  */
/* ------------------------------------------------------------------ */

static void (*selfc_compile_resolve(const char *src, const char *entry_sym,
                                    const char *what, int isolated))(void)
{
    if (selfc_nunits >= SELFC_UNIT_MAX) {
        tm_printf((const UB *)"[selfc] unit registry full (%d)\n", SELFC_UNIT_MAX);
        return NULL;
    }
    SELFC_UNIT *u = &selfc_units[selfc_nunits];
    s_copy(u->what, what, SELFC_WHAT_MAX);

    TCCState *st = tcc_new();
    if (st == NULL) { tm_printf((const UB *)"[selfc] tcc_new failed\n"); return NULL; }
    tcc_set_error_func(st, NULL, selfc_tcc_err);
    /* no host headers, no host libc: the API table below is the whole
     * world the compiled code can see. */
    tcc_set_options(st, "-nostdinc -nostdlib");
    tcc_set_output_type(st, TCC_OUTPUT_MEMORY);

    if (tcc_compile_string(st, src) < 0) {
        tm_printf((const UB *)"[selfc] compile FAILED (%s)\n", (const UB *)u->what);
        tcc_delete(st);
        return NULL;
    }

    if (isolated)
        for (INT i = 0; i < SELFC_API_ISOLATED_N; i++)
            tcc_add_symbol(st, selfc_api_isolated[i].name, selfc_api_isolated[i].fn);
    else
        for (INT i = 0; i < SELFC_API_LEGACY_N; i++)
            tcc_add_symbol(st, selfc_api_legacy[i].name, selfc_api_legacy[i].fn);

    /* Two-step relocate into our own anonymous mmap instead of
     * TCC_RELOCATE_AUTO: AUTO places code on the malloc heap and then
     * mprotect(PROT_EXEC)s it, which Android/Termux SELinux denies
     * (execheap). An anonymous PROT_EXEC mapping (execmem) is allowed.
     * The mapping is created BEFORE any fork, so the germ child inherits
     * the executable image via COW with zero re-compilation (§2.1). */
    int codesz = tcc_relocate(st, NULL);
    if (codesz < 0) {
        tm_printf((const UB *)"[selfc] relocate(size) FAILED (%s)\n", (const UB *)u->what);
        tcc_delete(st);
        return NULL;
    }
    void *codemem = mmap(NULL, (size_t)codesz,
                         PROT_READ | PROT_WRITE | PROT_EXEC,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (codemem == MAP_FAILED) {
        tm_printf((const UB *)"[selfc] mmap(%d, RWX) FAILED (%s)\n",
                  codesz, (const UB *)u->what);
        tcc_delete(st);
        return NULL;
    }
    if (tcc_relocate(st, codemem) < 0) {
        tm_printf((const UB *)"[selfc] relocate FAILED (%s) — "
                  "unknown symbol? only the selfc API table is linkable "
                  "(a unit naming p-fs has no symbol to bind — §1.2)\n",
                  (const UB *)u->what);
        munmap(codemem, (size_t)codesz);
        tcc_delete(st);
        return NULL;
    }

    void (*entry)(void) = (void (*)(void))tcc_get_symbol(st, entry_sym);
    if (entry == NULL) {
        tm_printf((const UB *)"[selfc] entry '%s' not found (%s)\n",
                  (const UB *)entry_sym, (const UB *)u->what);
        munmap(codemem, (size_t)codesz);
        tcc_delete(st);
        return NULL;
    }

    u->st    = st;
    u->entry = entry;
    u->tid   = -1;
    selfc_nunits++;
    return entry;
}

/* LEGACY in-kernel-task path (selfc-ring3.md §0.1): start the entry as an
 * ordinary TA_RNG0 task, NOT guard-registered — a crash takes the node
 * down. This is the DISEASE binding, kept exactly so the [selfc-isolated]
 * gate can capture the real death (SELFC_ISOLATE=0 / `selfc demo`). */
ER selfc_compile_and_run(const char *src, const char *entry_sym,
                         const char *what)
{
    void (*entry)(void) = selfc_compile_resolve(src, entry_sym, what, 0 /* legacy */);
    if (!entry) return E_PAR;
    SELFC_UNIT *u = &selfc_units[selfc_nunits - 1];

    T_CTSK ct = { .exinf = u, .tskatr = TA_HLNG | TA_RNG0,
                  .task = (FP)selfc_runner, .itskpri = 6, .stksz = 8192 };
    ID tid = tk_cre_tsk(&ct);
    if (tid < E_OK) {
        tm_printf((const UB *)"[selfc] tk_cre_tsk failed (%d)\n", (W)tid);
        u->st = NULL;
        return (ER)tid;
    }
    u->tid = tid;
    tm_printf((const UB *)"[selfc] '%s' compiled in-process, "
              "entry %s -> task %d started (LEGACY in-kernel — a crash here "
              "kills the node; isolation OFF)\n",
              (const UB *)u->what, (const UB *)entry_sym, (W)tid);
    tk_sta_tsk(tid, 0);
    return (ER)tid;
}

/* ------------------------------------------------------------------ */
/* selfc_resolve_unit — read unit/<name>@seq source from p-fs, compile  */
/* it ISOLATED, return the entry. Used by `selfc run`'s germ path and by */
/* the supervisor's rollback (selfc_proc.c). The TCCState/RWX image is   */
/* registered in the unit table and inherited by the germ child via COW. */
/* ------------------------------------------------------------------ */

static UB selfc_resolve_buf[PFS_BLOCK_MAX + 1];

/* a unit's short NAME (e.g. "gate") is the supervisor key + the topic
 * namespace (unit/<name>/); its SOURCE lives at p-fs ref "unit/<name>"
 * (selfc-ring3.md §1.1). This builds the ref from the short name. */
static INT selfc_unit_ref(const char *name, char *out, INT max)
{
    INT i = 0;
    const char *pfx = "unit/";
    for (INT k = 0; pfx[k] && i < max - 1; k++) out[i++] = pfx[k];
    for (INT k = 0; name[k] && i < max - 1; k++) out[i++] = name[k];
    out[i] = '\0';
    return i;
}

void *selfc_resolve_unit(const char *name, U4 seq)
{
    char ref[PFS_NAME_MAX + 1];
    INT  rl = selfc_unit_ref(name, ref, sizeof ref);
    INT len = -1;
    for (INT t = 0; t < 6; t++) {
        len = pfs_dag_read_at((const UB *)ref, (UW)rl, (UW)seq,
                              selfc_resolve_buf, PFS_BLOCK_MAX);
        if (len >= 0) break;
        tk_dly_tsk(400);                  /* block may still be replicating */
    }
    if (len < 0) {
        tm_printf((const UB *)"[selfc] resolve '%s'@%u: source not available (%d)\n",
                  (const UB *)ref, (unsigned)seq, (W)len);
        return NULL;
    }
    selfc_resolve_buf[len] = '\0';
    return (void *)selfc_compile_resolve((const char *)selfc_resolve_buf,
                                         "selfc_main", name, 1 /* isolated */);
}

/* ------------------------------------------------------------------ */
/* unit germ path: read the head version of unit/<name>, then germinate */
/* ------------------------------------------------------------------ */

/* read the head manifest seq of unit/<name> (its current version), or 0. */
static U4 selfc_head_seq(const char *name)
{
    char ref[PFS_NAME_MAX + 1];
    INT  rl = selfc_unit_ref(name, ref, sizeof ref);
    /* the ref entry has it. Not by probing seq 1, 2, ... with read_at: that
     * walks PFSD_LOG_MAX versions back from the head, so after 65 saves seq 1
     * was out of reach (and a version still on its way hid the newer ones). */
    U1 mid[PFS_ID_LEN];
    UW seq = 0;
    return pfs_dag_head_id((const UB *)ref, (UW)rl, mid, &seq) ? (U4)seq : 0;
}

/* ---- adopt bookkeeping (CDN-S3): a unit is runnable only if locally   */
/* authored (saved on this node) OR explicitly adopted by the operator.  */
/* ROADMAP 2-2 (research/selfc-perm-split.md): `save` no longer marks a  */
/* unit local; the local table is only filled by the in-kernel certs     */
/* (selfc test / rlimit), which launch an explicit version themselves.   */
/* `adopt` pins ONE version: its number and the content id of its bytes; */
/* `run` germinates that version, not the head, until adopted again.     */
/* The accepts live in RAM (lost on restart, as before).                 */
#define SELFC_ADOPT_MAX 8
static char selfc_local[SELFC_ADOPT_MAX][PFS_NAME_MAX + 1];  /* certs only  */
static int  selfc_nlocal = 0;
typedef struct {
    char name[PFS_NAME_MAX + 1];
    U4   seq;                       /* the adopted version            */
    U1   id[PFS_ID_LEN];            /* content id of its source bytes */
} SELFC_ADOPTION;
static SELFC_ADOPTION selfc_adopt_tbl[SELFC_ADOPT_MAX];
static int  selfc_nadopted = 0;

static int name_in(char tbl[][PFS_NAME_MAX + 1], int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (strncmp(tbl[i], name, PFS_NAME_MAX) == 0) return 1;
    return 0;
}
static void selfc_note_local(const char *name)
{
    if (selfc_nlocal < SELFC_ADOPT_MAX && !name_in(selfc_local, selfc_nlocal, name)) {
        s_copy(selfc_local[selfc_nlocal], name, PFS_NAME_MAX + 1);
        selfc_nlocal++;
    }
}
static int selfc_adopt_find(const char *name)
{
    for (int i = 0; i < selfc_nadopted; i++)
        if (strncmp(selfc_adopt_tbl[i].name, name, PFS_NAME_MAX) == 0) return i;
    return -1;
}
static int selfc_unit_id(const char *name, U4 seq, U1 id_out[PFS_ID_LEN]);
static void selfc_unretire(const char *name);
/* adopt version `seq` of unit/<name> (0 = the head). Returns the version
 * adopted, or 0 when there is no such version (or the table is full). */
static U4 selfc_note_adopt(const char *name, U4 seq)
{
    if (seq == 0) seq = selfc_head_seq(name);
    U1 id[PFS_ID_LEN];
    if (seq == 0 || !selfc_unit_id(name, seq, id)) return 0;
    int i = selfc_adopt_find(name);
    if (i < 0) {
        if (selfc_nadopted >= SELFC_ADOPT_MAX) return 0;
        i = selfc_nadopted++;
        s_copy(selfc_adopt_tbl[i].name, name, PFS_NAME_MAX + 1);
    }
    selfc_adopt_tbl[i].seq = seq;
    memcpy(selfc_adopt_tbl[i].id, id, PFS_ID_LEN);
    selfc_unretire(name);               /* adopting again lifts a retire */
    return seq;
}
/* Retired names (audit-275 A1): `retire` must stop `run` on EVERY path,
 * including a head signed by an adopted key (selfc_signed_accept), until the
 * operator adopts a version again. RAM only, like the accepts. */
static char selfc_retired[SELFC_ADOPT_MAX * 2][PFS_NAME_MAX + 1];
static int  selfc_nretired = 0;
static int selfc_is_retired(const char *name)
{
    return name_in(selfc_retired, selfc_nretired, name);
}
static void selfc_unretire(const char *name)
{
    for (int k = 0; k < selfc_nretired; k++)
        if (strncmp(selfc_retired[k], name, PFS_NAME_MAX) == 0) {
            s_copy(selfc_retired[k], selfc_retired[--selfc_nretired], PFS_NAME_MAX + 1);
            return;
        }
}
/* take the accept away (adopted or cert-local) and mark the name retired.
 * Returns 1 if there was an accept, 0 if not, -1 if the retired table is
 * full (then nothing changes: fail loud, not half-retired). */
static int selfc_retire(const char *name)
{
    if (!selfc_is_retired(name)) {
        if (selfc_nretired >= SELFC_ADOPT_MAX * 2) return -1;
        s_copy(selfc_retired[selfc_nretired++], name, PFS_NAME_MAX + 1);
    }
    int had = 0, i = selfc_adopt_find(name);
    if (i >= 0) {
        selfc_adopt_tbl[i] = selfc_adopt_tbl[--selfc_nadopted];
        had = 1;
    }
    for (int k = 0; k < selfc_nlocal; k++)
        if (strncmp(selfc_local[k], name, PFS_NAME_MAX) == 0) {
            s_copy(selfc_local[k], selfc_local[--selfc_nlocal], PFS_NAME_MAX + 1);
            had = 1;
            break;
        }
    return had;
}
static int selfc_is_accepted(const char *name)
{
    return name_in(selfc_local, selfc_nlocal, name)
        || selfc_adopt_find(name) >= 0;
}

/* ------------------------------------------------------------------ */
/* ROADMAP 2-3 (30-module/research/selfc-unit-states.md): the states of */
/* a unit version. candidate = saved (unit/<name> seq, the default),     */
/* trial = `selfc try` (one germination with its probation, no accept),  */
/* active = adopted (one per name, the adopt table above), bad = died in */
/* its probation (set by the supervisor, adopt refuses it), retired =    */
/* `selfc retire` (no active version; the running germ is stopped).      */
/* The record per name is p-fs "ust/<node hex>/<name>" (one block, new   */
/* seq per change), written only when p-fs outlives the process (the     */
/* PERM-MEMONLY rule, perm.c). The node id in the name keeps two nodes'  */
/* records apart: pfs_repl copies blocks to peers (audit-275 note 2).    */
/* Each change is also one self/lin entry (LM_UNIT_EV_STATE).            */
/* ------------------------------------------------------------------ */
#define UST_MAGIC    0x55535431u           /* "UST1" */
#define UST_BAD_MAX  8
#define UST_TRIAL    1
#define UST_ACTIVE   2
#define UST_BAD      3
#define UST_RETIRED  4
typedef struct {
    U4 magic;
    U4 active;                    /* 0 = none                         */
    U4 prev;                      /* the version active before, 0 = none */
    U4 retired;                   /* 1 = retired                      */
    U4 nbad;
    U4 bad[UST_BAD_MAX];
    U1 id[PFS_ID_LEN];            /* content id of the active version */
} SELFC_UST;
typedef struct {
    char      name[PFS_NAME_MAX + 1];
    SELFC_UST r;
} SELFC_USTE;
static SELFC_USTE selfc_ust[SELFC_ADOPT_MAX * 2];
static int        selfc_nust = 0;

extern int pfs_dur_active(void);
extern int pfs_ark_active(void);
static int ust_keeps(void) { return pfs_dur_active() || pfs_ark_active(); }

/* The node in the record names. drpc_my_node is 0xFF until `net` ran, and a
 * record written as ust/ff/ before it was not found after it (a BAD version
 * could be adopted again), so before `net` this is the id `net` will take:
 * the rules of net_dispatch.c and the transports' init. */
#define UST_NODE_OLD 0xFFu        /* what older versions wrote before `net` */
static int env_on(const char *k) { const char *e = getenv(k); return e && *e; }
static unsigned ust_node(void)
{
    extern int pkernel_default_node_id(void);      /* node_id.c    */
    extern int pk_node_wide_id(void);              /* node_ident.c */
    if (drpc_my_node != 0xFF) return (unsigned)drpc_my_node & 0xFFu;
    const char *e = getenv("PKERNEL_NODE_ID");
    int lan   = env_on("PKERNEL_LAN") && getenv("PKERNEL_LAN")[0] != '0';
    int relay = env_on("PKERNEL_RELAY") || env_on("PKERNEL_RELAY_HOST")
             || env_on("PKERNEL_SEED");
    int id = 1;                                    /* loopback's default */
    if (e) id = atoi(e);
    else if (lan) id = pkernel_default_node_id();
    else if (relay) { id = pk_node_wide_id(); if (!id) id = pkernel_default_node_id(); }
    if (id < 1 || id == 256 || id > 65534) id = 1;
    if (!lan && !relay && id > 8 && id < 256) id = 1;     /* net_unix.c MAX_NODES */
    return (unsigned)(id - 1) & 0xFFu;
}

/* "ust/<node 2 hex>/<name>"; 0 when the name does not fit (not kept). */
static INT ust_ref(unsigned nd, const char *name, char *out)
{
    static const char hx[] = "0123456789abcdef";
#if defined(SELFC_NC_SHARED_UST)
    nd = 1;            /* falsifier: every node reads node 1's records ([selfc-states] s6 red) */
#endif
    INT nl = s_len(name);
    if (7 + nl > PFS_NAME_MAX) return 0;
    out[0] = 'u'; out[1] = 's'; out[2] = 't'; out[3] = '/';
    out[4] = hx[(nd >> 4) & 0xF]; out[5] = hx[nd & 0xF]; out[6] = '/';
    for (INT k = 0; k < nl; k++) out[7 + k] = name[k];
    out[7 + nl] = '\0';
    return 7 + nl;
}

static void ust_save(SELFC_USTE *e)
{
#if !defined(SELFC_NC_FORGET)
    /* falsifier SELFC_NC_FORGET never writes ust/ ([selfc-states] s4 red). */
    char ref[PFS_NAME_MAX + 1];
    INT rl = ust_ref(ust_node(), e->name, ref);
    if (!ust_keeps()) return;
    if (rl == 0) {
        tm_printf((const UB *)"[selfc] state of '%s' is not kept (name longer "
                  "than %d)\n", (const UB *)e->name, PFS_NAME_MAX - 7);
        return;
    }
    INT r = pfs_dag_save((const UB *)ref, (UW)rl, &e->r, (UW)sizeof e->r);
    if (r != PFS_OK)
        tm_printf((const UB *)"[selfc] state of '%s' NOT saved (%d)\n",
                  (const UB *)e->name, r);
#else
    (void)e;
#endif
}

/* one self/lin entry per change; uv = version | state<<10 (10 bits of
 * version: a larger one is not recorded, and says so). */
static void ust_hist(const char *name, U4 ver, U4 state)
{
    if (!ust_keeps()) return;
    if (ver > 1023u) {
        tm_printf((const UB *)"[selfc] state of '%s' v%u not in self/lin "
                  "(version > 1023)\n", (const UB *)name, (unsigned)ver);
        return;
    }
    (void)lm_self_append_unit_state(ver | (state << 10), (const UB *)name,
                                    (UW)s_len(name));
}

static int ust_read(unsigned nd, const char *name, SELFC_UST *rd)
{
    char ref[PFS_NAME_MAX + 1];
    INT rl = ust_ref(nd, name, ref);
    return rl > 0 && pfs_dag_read((const UB *)ref, (UW)rl, rd, (UW)sizeof *rd) == (INT)sizeof *rd
        && rd->magic == UST_MAGIC && rd->nbad <= UST_BAD_MAX;
}

static int ust_is_bad(const SELFC_UST *r, U4 seq)
{
    for (U4 i = 0; i < r->nbad && i < UST_BAD_MAX; i++)
        if (r->bad[i] == seq) return 1;
    return 0;
}

/* the state of <name>: from RAM, or read back from ust/ once per boot (then
 * the adopt and retired tables are refilled from it). NULL if the table is
 * full. */
static SELFC_USTE *ust_get(const char *name)
{
    for (int i = 0; i < selfc_nust; i++)
        if (strncmp(selfc_ust[i].name, name, PFS_NAME_MAX) == 0) return &selfc_ust[i];
    if (selfc_nust >= (int)(sizeof selfc_ust / sizeof selfc_ust[0])) return NULL;
    SELFC_USTE *e = &selfc_ust[selfc_nust++];
    memset(e, 0, sizeof *e);
    s_copy(e->name, name, PFS_NAME_MAX + 1);
    e->r.magic = UST_MAGIC;
    SELFC_UST rd;
    /* the old name only while `net` is down, as the version that wrote it did
     * (on the net it may be a peer's, and an accept is never taken from one) */
    if (ust_read(ust_node(), name, &rd)
        || (drpc_my_node == 0xFF && ust_read(UST_NODE_OLD, name, &rd))) {
        e->r = rd;
        if (rd.retired) {
            if (!selfc_is_retired(name) && selfc_nretired < SELFC_ADOPT_MAX * 2)
                s_copy(selfc_retired[selfc_nretired++], name, PFS_NAME_MAX + 1);
        } else if (rd.active && selfc_adopt_find(name) < 0
                   && selfc_nadopted < SELFC_ADOPT_MAX) {
            int i = selfc_nadopted++;
            s_copy(selfc_adopt_tbl[i].name, name, PFS_NAME_MAX + 1);
            selfc_adopt_tbl[i].seq = rd.active;
            memcpy(selfc_adopt_tbl[i].id, rd.id, PFS_ID_LEN);
        }
        tm_printf((const UB *)"[selfc] state of '%s' read back: active %u, "
                  "%u bad%s\n", (const UB *)name, (unsigned)rd.active,
                  (unsigned)rd.nbad, rd.retired ? ", retired" : "");
    }
    return e;
}

/* adopt: the new active version; the old one becomes `prev`. */
static void ust_note_active(const char *name, U4 seq, const U1 id[PFS_ID_LEN])
{
    SELFC_USTE *e = ust_get(name);
    if (!e) return;
    if (e->r.active && e->r.active != seq) e->r.prev = e->r.active;
    e->r.active = seq;
    e->r.retired = 0;
    memcpy(e->r.id, id, PFS_ID_LEN);
    ust_save(e);
    ust_hist(name, seq, UST_ACTIVE);
}

/* called by the supervisor (selfc_proc.c mark_bad) */
void selfc_state_note_bad(const char *name, U4 seq)
{
    SELFC_USTE *e = ust_get(name);
    if (!e) return;
    if (!ust_is_bad(&e->r, seq)) {
        if (e->r.nbad < UST_BAD_MAX) e->r.bad[e->r.nbad++] = seq;
        else tm_printf((const UB *)"[selfc] bad list of '%s' is full — v%u "
                       "not kept as bad\n", (const UB *)name, (unsigned)seq);
    }
    tm_printf((const UB *)"[selfc] unit '%s' version %u is BAD (died in its "
              "probation; adopt refuses it)\n", (const UB *)name, (unsigned)seq);
    ust_save(e);
    ust_hist(name, seq, UST_BAD);
}

/* called by the supervisor (sup_rollback): the version to go back to after
 * <from> died. The active one if that is not <from>; else the one active
 * before; never a bad one. 0 = none (the unit stops, DEAD). -1 = no state
 * and a cert-local name: the in-kernel certs keep the old seq-1 walk. */
int selfc_state_rollback_target(const char *name, U4 from)
{
    if (name_in(selfc_local, selfc_nlocal, name)) return -1;
    SELFC_USTE *e = ust_get(name);
    if (!e) return 0;
    SELFC_UST *r = &e->r;
    if (r->retired) return 0;
    if (r->active && r->active != from && !ust_is_bad(r, r->active)) return (int)r->active;
    if (r->active == from && r->prev && !ust_is_bad(r, r->prev)) {
        U1 id[PFS_ID_LEN];
        U4 to = r->prev;
        if (!selfc_unit_id(name, to, id)) return 0;
        r->prev = 0;
        /* the previous active version is the active one again */
        int i = selfc_adopt_find(name);
        if (i >= 0) { selfc_adopt_tbl[i].seq = to; memcpy(selfc_adopt_tbl[i].id, id, PFS_ID_LEN); }
        r->active = to;
        memcpy(r->id, id, PFS_ID_LEN);
        ust_save(e);
        ust_hist(name, to, UST_ACTIVE);
        return (int)to;
    }
    if (r->active == from) {                 /* nothing to go back to */
        int i = selfc_adopt_find(name);
        if (i >= 0) selfc_adopt_tbl[i] = selfc_adopt_tbl[--selfc_nadopted];
        r->active = 0;
        ust_save(e);
    }
    return 0;
}

/* `selfc try <name> [<ver>]`: germinate one version on trial (not adopted). */
static void selfc_try(const char *name, U4 seq)
{
    if (seq == 0) seq = selfc_head_seq(name);
    SELFC_USTE *e = ust_get(name);
    if (seq == 0 || !e) {
        tm_printf((const UB *)"[selfc] try '%s': no such version\n", (const UB *)name);
        return;
    }
    if (ust_is_bad(&e->r, seq)) {
        tm_printf((const UB *)"[selfc] try '%s': version %u is BAD — not tried\n",
                  (const UB *)name, (unsigned)seq);
        return;
    }
    tm_printf((const UB *)"[selfc] try '%s' version %u (trial: not adopted; a "
              "death in its probation makes it BAD)\n", (const UB *)name, (unsigned)seq);
    ust_hist(name, seq, UST_TRIAL);
    selfc_germ_launch(name, seq);
}

/* `adopt <name> [<ver>]` refuses a bad version (1 = refused). */
static int selfc_state_refuses(const char *name, U4 want)
{
    SELFC_USTE *e = ust_get(name);
    U4 seq = want ? want : selfc_head_seq(name);
    if (!e || seq == 0 || !ust_is_bad(&e->r, seq)) return 0;
    tm_printf((const UB *)"[selfc] adopt '%s': version %u is BAD (it died in "
              "its probation) — not adopted\n", (const UB *)name, (unsigned)seq);
    return 1;
}
static void selfc_state_adopted(const char *name, U4 seq)
{
    int i = selfc_adopt_find(name);
    if (i >= 0) ust_note_active(name, seq, selfc_adopt_tbl[i].id);
}
/* `retire`: no active version any more (it is kept as prev), the germ stops. */
static void selfc_state_retire(const char *name)
{
    SELFC_USTE *e = ust_get(name);
    if (e) {
        U4 was = e->r.active;
        if (was) e->r.prev = was;
        e->r.active = 0;
        e->r.retired = 1;
        ust_save(e);
        ust_hist(name, was, UST_RETIRED);
    }
    if (selfc_sup_stop(name))
        tm_printf((const UB *)"[selfc] retire '%s': stopping its running germ\n",
                  (const UB *)name);
}

static void ust_hist_cb(U4 seq, U4 uv, void *ctx)
{
    static const char *nm[] = { "candidate", "trial", "active", "bad", "retired" };
    (void)seq; (void)ctx;
    U4 st = uv >> 10;
    tm_printf((const UB *)"[selfc] hist v%u %s\n", (unsigned)(uv & 0x3FFu),
              (const UB *)(st <= 4 ? nm[st] : "?"));
}
static void selfc_hist(void)
{
    INT n = lm_self_events(LM_UNIT_EV_STATE, ust_hist_cb, 0);
    tm_printf((const UB *)"[selfc] hist: %d state change(s) in self/lin\n", n);
}

/* ------------------------------------------------------------------ */
/* ROADMAP 2-5 (30-module/research/selfc-eval-rules.md): `selfc eval`. */
/* One version runs twice in its germ (the same sandbox and limits as a */
/* run, with an eval CPU budget). The record keeps the musts — M1 does  */
/* not crash, M2 no write, M3 within the budget, M4 the two LOG outputs */
/* are the same bytes — each pass / fail / unmeasured, and the shoulds  */
/* S1 CPU, S2 max RSS, S3 output bytes (values, no verdict). No sum of  */
/* points; unmeasured is not a pass. adopt refuses a version whose last */
/* eval has a must that did not pass; no record = "unevaluated", adopt  */
/* goes on (2-3 keeps trials optional). Kept in p-fs uev/<node>/<name>  */
/* (one block per name, the last eval) when p-fs outlives the process,  */
/* and as one self/lin entry (kind 10).                                 */
/* The AS limit has no signal (mmap returns ENOMEM): the unit's own end */
/* (non-zero exit, SIGSEGV...) fails M1; M3 is CPU and the wall limit.  */
/* ------------------------------------------------------------------ */
#define UEV_MAGIC  0x55455631u             /* "UEV1" */
#define EV_PASS    0u
#define EV_FAIL    1u
#define EV_UNM     2u
typedef struct {
    U4 magic;
    U4 ver;                       /* the version evaluated              */
    U4 m[4];                      /* M1..M4: EV_PASS / EV_FAIL / EV_UNM */
    U4 budget_ms;                 /* the CPU budget of each run         */
    U4 cpu_ms[2];                 /* S1, per run                        */
    U4 rss_kb[2];                 /* S2, per run                        */
    U4 out[2];                    /* S3, per run                        */
} SELFC_UEV;
typedef struct {
    char      name[PFS_NAME_MAX + 1];
    int       have;               /* r holds a record                   */
    SELFC_UEV r;
} SELFC_UEVE;
#define UEV_MAX 16
static SELFC_UEVE selfc_uev[UEV_MAX];
static int        selfc_nuev = 0;
static int        selfc_uev_loaded = 0;
#define SELFC_EVAL_POLL_MS 100
/* All the records of a node live in ONE named object, "uev/<node 2 hex>":
 * p-fs has PFS_REF_MAX (16) named objects per node, and a ref per unit name
 * filled them in the [selfc-eval] test (found while building, 12-20). */
#define UEVT_MAGIC 0x55455654u             /* "UEVT" */
typedef struct {
    char      name[PFS_NAME_MAX + 1];
    U1        pad[3];
    SELFC_UEV r;
} SELFC_UEV_DISK;
typedef struct {
    U4             magic;
    U4             n;
    SELFC_UEV_DISK e[UEV_MAX];
} SELFC_UEV_TBL;
static SELFC_UEV_TBL selfc_uev_io;         /* static: off the shell stack */

static INT uev_ref(unsigned nd, char *out)
{
    static const char hx[] = "0123456789abcdef";
    out[0] = 'u'; out[1] = 'e'; out[2] = 'v'; out[3] = '/';
    out[4] = hx[(nd >> 4) & 0xF]; out[5] = hx[nd & 0xF]; out[6] = '\0';
    return 6;
}

static int uev_ok(const SELFC_UEV *r)
{
    return r->magic == UEV_MAGIC && r->m[0] <= EV_UNM && r->m[1] <= EV_UNM
        && r->m[2] <= EV_UNM && r->m[3] <= EV_UNM;
}

static int uev_read(unsigned nd, SELFC_UEV_TBL *t)
{
    char ref[8];
    INT rl = uev_ref(nd, ref);
    return pfs_dag_read((const UB *)ref, (UW)rl, t, (UW)sizeof *t) == (INT)sizeof *t
        && t->magic == UEVT_MAGIC && t->n <= UEV_MAX;
}

/* read the node's table back once per boot */
static void uev_load(void)
{
    if (selfc_uev_loaded) return;
    selfc_uev_loaded = 1;
    SELFC_UEV_TBL *t = &selfc_uev_io;
    if (!uev_read(ust_node(), t)
        && !(drpc_my_node == 0xFF && uev_read(UST_NODE_OLD, t))) return;   /* as ust_get */
    for (U4 i = 0; i < t->n && selfc_nuev < UEV_MAX; i++) {
        if (!uev_ok(&t->e[i].r)) continue;
        SELFC_UEVE *e = &selfc_uev[selfc_nuev++];
        memset(e, 0, sizeof *e);
        memcpy(e->name, t->e[i].name, PFS_NAME_MAX);
        e->name[PFS_NAME_MAX] = '\0';
        e->r = t->e[i].r;
        e->have = 1;
    }
}

/* write the whole table (one new version of uev/<node>); 0 = saved */
static int uev_save(void)
{
    char ref[8];
    INT rl = uev_ref(ust_node(), ref);
    SELFC_UEV_TBL *t = &selfc_uev_io;
    memset(t, 0, sizeof *t);
    t->magic = UEVT_MAGIC;
    for (int i = 0; i < selfc_nuev; i++) {
        if (!selfc_uev[i].have) continue;
        memcpy(t->e[t->n].name, selfc_uev[i].name, PFS_NAME_MAX + 1);
        t->e[t->n].r = selfc_uev[i].r;
        t->n++;
    }
    return pfs_dag_save((const UB *)ref, (UW)rl, t, (UW)sizeof *t) == PFS_OK ? 0 : -1;
}

/* the eval record of <name> (RAM, after the one read-back). NULL = full. */
static SELFC_UEVE *uev_get(const char *name)
{
    uev_load();
    for (int i = 0; i < selfc_nuev; i++)
        if (strncmp(selfc_uev[i].name, name, PFS_NAME_MAX) == 0) return &selfc_uev[i];
    if (selfc_nuev >= UEV_MAX) return NULL;
    SELFC_UEVE *e = &selfc_uev[selfc_nuev++];
    memset(e, 0, sizeof *e);
    s_copy(e->name, name, PFS_NAME_MAX + 1);
    return e;
}

static const char *ev_word(U4 v)
{
    return v == EV_PASS ? "pass" : (v == EV_FAIL ? "fail" : "unmeasured");
}

/* 1 = the musts allow the adopt. */
static int uev_allows(const SELFC_UEV *r)
{
#if defined(SELFC_NC_EVAL_SUM)
    /* falsifier: one score of the four with a threshold ([selfc-eval] e1 e2
     * e4 red: a single failed must is outvoted by three passes). */
    U4 score = 0;
    for (int k = 0; k < 4; k++) if (r->m[k] == EV_PASS) score++;
    return score >= 3;
#else
    for (int k = 0; k < 4; k++) {
#if defined(SELFC_NC_EVAL_UNMEASURED_PASS)
        /* falsifier: unmeasured counts as pass ([selfc-eval] e7 red). */
        if (r->m[k] == EV_UNM) continue;
#endif
        if (r->m[k] != EV_PASS) return 0;
    }
    return 1;
#endif
}

/* the eval CPU budget per run, seconds (PKERNEL_SELFC_EVAL_S, 1..300). */
static UW selfc_eval_budget_s(void)
{
    const char *e = getenv("PKERNEL_SELFC_EVAL_S");
    UW v = 0;
    if (e) for (int k = 0; e[k] >= '0' && e[k] <= '9' && v <= 300; k++)
        v = v * 10u + (UW)(e[k] - '0');
    return (v >= 1 && v <= 300) ? v : 10;
}

/* one run: wait for its reap; stop it at the wall limit (2 x budget + 2 s:
 * a unit that sleeps uses no CPU, so RLIMIT_CPU alone never ends it). */
static void selfc_eval_one(const char *name, U4 seq, UW bs, int again, SELFC_EVAL_RUN *out)
{
    memset(out, 0, sizeof *out);
    if (selfc_sup_eval_start(name, seq, bs, again) < 0) { out->state = SELFC_EV_NOSTART; return; }
    UW wall = bs * 2000u + 2000u, t = 0;
    int stopped = 0;
    for (;;) {
        if (selfc_sup_eval_poll(name, out)) return;
        tk_dly_tsk(SELFC_EVAL_POLL_MS);
        t += SELFC_EVAL_POLL_MS;
        if (!stopped && t >= wall) { selfc_sup_eval_stop(name); stopped = 1; }
        if (t >= wall + 5000u) {               /* never reaped: give up */
            tm_printf((const UB *)"[selfc-eval] '%s' v%u: the run was not reaped "
                      "5 s after the stop — unmeasured\n", (const UB *)name, (unsigned)seq);
            memset(out, 0, sizeof *out);
            out->state = SELFC_EV_NOSTART;
            return;
        }
    }
}

/* the musts of one run: M1..M3 (M4 needs both runs). */
static void ev_run_musts(const SELFC_EVAL_RUN *r, U4 m[3])
{
    if (r->state != SELFC_EV_ENDED) { m[0] = m[1] = m[2] = EV_UNM; return; }
    int xfsz = r->signaled && r->termsig == SIGXFSZ;
    int res  = r->stopped || (r->signaled && (r->termsig == SIGXCPU || r->termsig == SIGKILL));
    m[1] = xfsz ? EV_FAIL : EV_PASS;                       /* M2 no write   */
    m[2] = res  ? EV_FAIL : EV_PASS;                       /* M3 the budget */
#if !defined(SELFC_NC_EVAL_EXIT_PASS)
    m[0] = (!xfsz && !res && (r->signaled || r->exitcode != 0)) ? EV_FAIL : EV_PASS;
#else   /* falsifier: M1 reads signals only ([selfc-eval] e10 red, SEV-EXIT) */
    m[0] = (!xfsz && !res && (r->signaled)) ? EV_FAIL : EV_PASS;
#endif
}

static void selfc_eval(const char *name, U4 seq)
{
    if (seq == 0) seq = selfc_head_seq(name);
    if (seq == 0) {
        tm_printf((const UB *)"[selfc-eval] '%s': no such version\n", (const UB *)name);
        return;
    }
#if !defined(SELFC_NC_EVAL_BUSY)   /* falsifier: eval a running one ([selfc-eval] e9 red) */
    if (selfc_sup_is_busy(name)) {
        /* a busy germ is not a result: no record (an unmeasured one would
         * make adopt refuse a version that was never run here) */
        tm_printf((const UB *)"[selfc-eval] '%s' is running — not evaluated, no "
                  "record (`selfc retire %s` first)\n", (const UB *)name, (const UB *)name);
        return;
    }
#endif
    SELFC_UEVE *e = uev_get(name);
    if (!e) { tm_printf((const UB *)"[selfc-eval] the eval table is full\n"); return; }
    UW bs = selfc_eval_budget_s();
    tm_printf((const UB *)"[selfc-eval] '%s' v%u: two runs in the germ, CPU budget "
              "%u s each\n", (const UB *)name, (unsigned)seq, (unsigned)bs);
    SELFC_EVAL_RUN run[2];
    selfc_eval_one(name, seq, bs, 0, &run[0]);
    selfc_eval_one(name, seq, bs, 1, &run[1]);   /* the same compiled image */
    selfc_sup_eval_done(name);

    SELFC_UEV r;
    memset(&r, 0, sizeof r);
    r.magic = UEV_MAGIC;
    r.ver = seq;
    r.budget_ms = (U4)(bs * 1000u);
    U4 a[3], b[3];
    ev_run_musts(&run[0], a);
    ev_run_musts(&run[1], b);
    for (int k = 0; k < 3; k++)              /* a fail wins, then unmeasured */
        r.m[k] = (a[k] == EV_FAIL || b[k] == EV_FAIL) ? EV_FAIL
               : ((a[k] == EV_UNM || b[k] == EV_UNM) ? EV_UNM : EV_PASS);
    if (run[0].state != SELFC_EV_ENDED || run[1].state != SELFC_EV_ENDED
        || run[0].stopped || run[1].stopped)
        r.m[3] = EV_UNM;                       /* a cut-off output says nothing */
    else
        r.m[3] = (run[0].out_len == run[1].out_len && run[0].out_hash == run[1].out_hash)
               ? EV_PASS : EV_FAIL;
    for (int k = 0; k < 2; k++) {
        r.cpu_ms[k] = (U4)run[k].cpu_ms;
        r.rss_kb[k] = (U4)run[k].maxrss_kb;
        r.out[k]    = run[k].out_len;
    }
    e->r = r;
    e->have = 1;

    tm_printf((const UB *)"[selfc-eval] '%s' v%u: M1=%s M2=%s M3=%s M4=%s\n",
              (const UB *)name, (unsigned)seq, (const UB *)ev_word(r.m[0]),
              (const UB *)ev_word(r.m[1]), (const UB *)ev_word(r.m[2]),
              (const UB *)ev_word(r.m[3]));
    if (run[0].state == SELFC_EV_ENDED && run[1].state == SELFC_EV_ENDED) {
        U4 cpu = r.cpu_ms[0] > r.cpu_ms[1] ? r.cpu_ms[0] : r.cpu_ms[1];
        U4 rss = r.rss_kb[0] > r.rss_kb[1] ? r.rss_kb[0] : r.rss_kb[1];
        tm_printf((const UB *)"[selfc-eval] '%s' v%u: S1 cpu=%ums/%ums S2 rss=%ukB "
                  "S3 out=%uB (the larger of the two runs; shoulds, no verdict)\n",
                  (const UB *)name, (unsigned)seq, (unsigned)cpu,
                  (unsigned)r.budget_ms, (unsigned)rss, (unsigned)r.out[0]);
    }
    tm_printf((const UB *)"[selfc-eval] '%s' v%u: %s\n", (const UB *)name, (unsigned)seq,
              (const UB *)(uev_allows(&r) ? "the musts passed — adopt allowed"
                                          : "a must did not pass — adopt refuses this version"));

    if (ust_keeps()) {
        if (uev_save() != 0)
            tm_printf((const UB *)"[selfc-eval] the record of '%s' NOT saved\n",
                      (const UB *)name);
        if (seq <= 1023u) {
            U4 uv = seq | (r.m[0] << 10) | (r.m[1] << 12) | (r.m[2] << 14) | (r.m[3] << 16);
            (void)lm_self_append_unit_eval(uv, (const UB *)name, (UW)s_len(name));
        } else
            tm_printf((const UB *)"[selfc-eval] '%s' v%u not in self/lin (version > "
                      "1023)\n", (const UB *)name, (unsigned)seq);
    }
}

/* `adopt <name> [<ver>]`: 1 = refused (the last eval of THIS version has a
 * must that did not pass). No record of this version: "unevaluated", go on. */
static int selfc_eval_refuses(const char *name, U4 want)
{
    U4 seq = want ? want : selfc_head_seq(name);
    if (seq == 0) return 0;                    /* adopt says "no version" */
    SELFC_UEVE *e = uev_get(name);
    if (!e || !e->have || e->r.ver != seq) {
        tm_printf((const UB *)"[selfc-eval] adopt '%s' v%u: unevaluated (no eval "
                  "record)\n", (const UB *)name, (unsigned)seq);
        return 0;
    }
    if (uev_allows(&e->r)) {
        tm_printf((const UB *)"[selfc-eval] adopt '%s' v%u: evaluated, the musts "
                  "passed\n", (const UB *)name, (unsigned)seq);
        return 0;
    }
    tm_printf((const UB *)"[selfc-eval] adopt '%s' v%u REFUSED: its last eval "
              "M1=%s M2=%s M3=%s M4=%s — not adopted\n", (const UB *)name,
              (unsigned)seq, (const UB *)ev_word(e->r.m[0]), (const UB *)ev_word(e->r.m[1]),
              (const UB *)ev_word(e->r.m[2]), (const UB *)ev_word(e->r.m[3]));
    return 1;
}

static void uev_hist_cb(U4 seq, U4 uv, void *ctx)
{
    (void)seq; (void)ctx;
    U4 m[4] = { (uv >> 10) & 3u, (uv >> 12) & 3u, (uv >> 14) & 3u, (uv >> 16) & 3u };
    int all = (m[0] == EV_PASS && m[1] == EV_PASS && m[2] == EV_PASS && m[3] == EV_PASS);
    tm_printf((const UB *)"[selfc-eval] hist v%u %s (M1=%s M2=%s M3=%s M4=%s)\n",
              (unsigned)(uv & 0x3FFu), (const UB *)(all ? "pass" : "fail"),
              (const UB *)ev_word(m[0]), (const UB *)ev_word(m[1]),
              (const UB *)ev_word(m[2]), (const UB *)ev_word(m[3]));
}
static void selfc_eval_hist(void)
{
    INT n = lm_self_events(LM_UNIT_EV_EVAL, uev_hist_cb, 0);
    tm_printf((const UB *)"[selfc-eval] hist: %d eval(s) in self/lin\n", n);
}

/* ------------------------------------------------------------------ */
/* signing.md §4.2 — FLEET evolution: a signed unit manifest.           */
/*                                                                      */
/* The unit SOURCE lives at p-fs ref "unit/<name>"; its content-id is   */
/* pfs_id_compute over the EXACT source bytes. A COMPANION manifest at   */
/* "unitsig/<name>" (a SIGN_MANIFEST) binds that content-id + version to */
/* the author NODE's key. A node germinates a GOSSIPED (non-local) unit  */
/* iff: a valid manifest names the unit's actual bytes AND its signer is */
/* in this node's allowlist (selfc adopt key). This DROPS LOCAL-ONLY for */
/* signed+adopted units; the germ sandbox is UNCHANGED (signing is       */
/* provenance, the germ is still the runtime boundary).                  */
/* ------------------------------------------------------------------ */

/* build "unitsig/<name>" from the short name; a name over 8 characters does not fit
 * behind it (PFS_NAME_MAX) and was cut, so that two units shared one record: it is
 * "usig/<name>". */
static INT selfc_unitsig_ref(const char *name, char *out, INT max)
{
    INT i = 0, n = 0; while (name[n]) n++;
    const char *pfx = n > PFS_NAME_MAX - 8 ? "usig/" : "unitsig/";
    for (INT k = 0; pfx[k] && i < max - 1; k++) out[i++] = pfx[k];
    for (INT k = 0; name[k] && i < max - 1; k++) out[i++] = name[k];
    out[i] = '\0';
    return i;
}

/* content-id of unit/<name>@seq's source bytes (the artifact a manifest
 * signs). Returns 1 + fills id_out, or 0 if the source is not resolvable. */
static int selfc_unit_id(const char *name, U4 seq, U1 id_out[PFS_ID_LEN])
{
    static UB src[PFS_BLOCK_MAX + 1];      /* static: off the task stack */
    char ref[PFS_NAME_MAX + 1];
    INT rl = selfc_unit_ref(name, ref, sizeof ref);
    INT len = pfs_dag_read_at((const UB *)ref, (UW)rl, (UW)seq, src, PFS_BLOCK_MAX);
    if (len < 0) return 0;
    pfs_id_compute(src, (UW)len, id_out);
    return 1;
}

/* author-side: publish a signed manifest for unit/<name>@seq under
 * "unitsig/<name>", signed by THIS node's key. Called from `selfc save`. */
static void selfc_sign_unit(const char *name, U4 seq)
{
    U1 uid[PFS_ID_LEN];
    if (!selfc_unit_id(name, seq, uid)) return;
    SIGN_MANIFEST m;
    if (!sign_manifest_make(uid, seq, &m)) return;
    char sref[PFS_NAME_MAX + 1];
    INT  sl = selfc_unitsig_ref(name, sref, sizeof sref);
    if (pfs_dag_save((const UB *)sref, (UW)sl, &m, (UW)sizeof m) == PFS_OK)
        tm_printf((const UB *)"[selfc] signed unit manifest '%s' published "
                  "(Ed25519; an adopting node may germinate it remotely)\n",
                  (const UB *)sref);
}

/* verifier-side: is there a VALID signed manifest for unit/<name>@seq whose
 * signer this node has ADOPTED, binding the unit's ACTUAL bytes? This is the
 * (signed) half of the AND that lets a non-local unit run. Returns 1/0. */
static int selfc_signed_accept(const char *name, U4 seq)
{
    U1 uid[PFS_ID_LEN];
    if (!selfc_unit_id(name, seq, uid)) return 0;     /* no resolvable source */
    char sref[PFS_NAME_MAX + 1];
    INT  sl = selfc_unitsig_ref(name, sref, sizeof sref);
    SIGN_MANIFEST m;
    INT  got = pfs_dag_read((const UB *)sref, (UW)sl, &m, (UW)sizeof m);
    if (got != (INT)sizeof m && sref[1] == 's') {     /* an older version wrote the cut name */
        char o[PFS_NAME_MAX + 1] = "unitsig/";
        for (INT k = 0; k < 8; k++) o[8 + k] = name[k];
        got = pfs_dag_read((const UB *)o, PFS_NAME_MAX, &m, (UW)sizeof m);
    }
    if (got != (INT)sizeof m)
        return 0;                                     /* unsigned -> refuse */
    /* sign_manifest_verify ANDs: id matches actual bytes + sig valid + signer
     * adopted. fail-closed. (artifact_ver is informational here; the binding
     * that matters for germination is the content-id over the real source.) */
    return sign_manifest_verify(&m, uid) ? 1 : 0;
}

/* `selfc sign <name>` (2-2): publish the signed manifest for the ADOPTED
 * version only (what this node does not run itself is not handed to peers).
 * Peers still verify against their head (selfc_signed_accept): a newer
 * unsigned save makes them refuse (fail-closed), see selfc-perm-split.md. */
static void selfc_sign_adopted(const char *name)
{
    int i = selfc_adopt_find(name);
    if (i < 0) {
        tm_printf((const UB *)"[selfc] sign '%s': refused — not adopted here "
                  "(`selfc adopt %s` first; only a version this node runs is "
                  "signed)\n", (const UB *)name, (const UB *)name);
        return;
    }
    tm_printf((const UB *)"[selfc] sign '%s' version %u\n",
              (const UB *)name, (unsigned)selfc_adopt_tbl[i].seq);
    selfc_sign_unit(name, selfc_adopt_tbl[i].seq);
}

/* `selfc run <name>` default path: germinate in a germ process (the crash
 * boundary). An adopted unit runs its adopted version (2-2); otherwise the
 * head, if cert-local or signed by an adopted key. Refuses the rest (§3). */
static void selfc_run_germ(const char *name)
{
    (void)ust_get(name);                /* 2-3: after a restart, read ust/ back */
#if !defined(SELFC_NC_RETIRE_SIGNED)
    /* falsifier SELFC_NC_RETIRE_SIGNED skips this: the signed path below
     * then runs a retired unit again ([selfc-split] q8 red, audit-275 A1). */
    if (selfc_is_retired(name)) {
        tm_printf((const UB *)"[selfc] REFUSING to run '%s' — retired here "
                  "(a signature does not undo a retire; `selfc adopt %s` "
                  "first)\n", (const UB *)name, (const UB *)name);
        return;
    }
#endif
    int ai = selfc_adopt_find(name);
    if (ai >= 0) {
        U4 aseq = selfc_adopt_tbl[ai].seq;
#if defined(SELFC_NC_HEAD)
        aseq = selfc_head_seq(name);    /* falsifier: run the head ([selfc-split] q3) */
#endif
        SELFC_USTE *se = ust_get(name);
        if (se && ust_is_bad(&se->r, aseq)) {     /* 2-3: belt — never a bad one */
            tm_printf((const UB *)"[selfc] REFUSING to run '%s' — version %u is "
                      "BAD (adopt another)\n", (const UB *)name, (unsigned)aseq);
            return;
        }
        U1 id[PFS_ID_LEN];
        if (!selfc_unit_id(name, aseq, id)
            || memcmp(id, selfc_adopt_tbl[ai].id, PFS_ID_LEN) != 0) {
            tm_printf((const UB *)"[selfc] REFUSING to run '%s' — the adopted "
                      "version %u is gone or its bytes changed (adopt again)\n",
                      (const UB *)name, (unsigned)aseq);
            return;
        }
        tm_printf((const UB *)"[selfc] run '%s' version %u (adopted)\n",
                  (const UB *)name, (unsigned)aseq);
        selfc_germ_launch(name, aseq);
        return;
    }
    U4 seq = selfc_head_seq(name);
    if (seq == 0) {
        tm_printf((const UB *)"[selfc] unit '%s' has no version in p-fs yet "
                  "(save it first, or it is still replicating)\n", (const UB *)name);
        return;
    }

    /* The germination gate (signing.md §4.2). A unit may run if EITHER:
     *   (a) it is locally authored / name-adopted (the legacy LOCAL path), OR
     *   (b) it is SIGNED by a key this node has ADOPTED, and the signature
     *       binds the unit's ACTUAL bytes (FLEET evolution — drops LOCAL-ONLY
     *       ONLY for signed+adopted units).
     * Unsigned / wrong-key / un-adopted units are REFUSED. In BOTH cases the
     * germ sandbox still wraps execution (signing is provenance, not the
     * runtime boundary). */
    int local  = selfc_is_accepted(name);
    int fleet  = selfc_signed_accept(name, seq);
    if (!local && !fleet) {
        tm_printf((const UB *)"[selfc] REFUSING to run '%s' — not adopted "
                  "AND no valid signature by an adopted key (signing.md §4.2; "
                  "saving it does not make it runnable, ROADMAP 2-2). A gossiped "
                  "unit germinates remotely ONLY when signed+adopted. `selfc "
                  "adopt key <hex>` to adopt the author, or `selfc adopt %s` "
                  "to accept this version.\n",
                  (const UB *)name, (const UB *)name);
        return;
    }
    if (!local && fleet)
        tm_printf((const UB *)"[selfc] '%s' is REMOTE but SIGNED by an adopted "
                  "key — fleet evolution: germinating in the germ sandbox\n",
                  (const UB *)name);
    tm_printf((const UB *)"[selfc] run '%s' version %u (%s)\n", (const UB *)name,
              (unsigned)seq, local ? "local" : "signed");
    /* enqueue: the supervisor task compiles + forks (never the shell task). */
    selfc_germ_launch(name, seq);
}

static void selfc_ls(void)
{
    tm_printf((const UB *)"[selfc] %d unit(s) compiled this boot:\n",
              selfc_nunits);
    for (INT i = 0; i < selfc_nunits; i++)
        tm_printf((const UB *)"  #%d  task %d  %s\n",
                  i, (W)selfc_units[i].tid, (const UB *)selfc_units[i].what);
    tm_printf((const UB *)"[selfc] germ reaps this boot: %u (last termsig %d)\n",
              (unsigned)selfc_reaped_count, selfc_last_termsig);
}

/* ================================================================== */
/* the falsifiable acceptance gates (selfc-ring3.md §5)                */
/* ================================================================== */
/* The CURE phases run here in the germ-process default; the [selfc-isolated]
 * DISEASE phase (a crash unit KILLS the node) lives in the orchestrating
 * shell script (samples/11_distributed/run_selfc_isolation.sh, §5.1) because
 * a verb cannot survive its own process dying. Exact comparisons only. */

/* a unit that prints a token then null-derefs — the crash unit (§5.1). */
static const char selfc_crash_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "void selfc_main(void){\n"
    "  tm_printf((const unsigned char *)\"crash-unit alive: TOKEN=0xC0DE\\n\");\n"
    "  *(volatile int *)0 = 0;            /* SIGSEGV — the disease */\n"
    "}\n";

/* a unit that proves p-fs is NOT linkable (it names pfs_dag_save; relocate
 * must FAIL on the unresolved symbol — the link-time capability boundary). */
static const char selfc_pfs_src[] =
    "int pfs_dag_save(const unsigned char *n, unsigned w, const void *b, unsigned l);\n"
    "void selfc_main(void){ pfs_dag_save((const unsigned char *)\"x\",1,\"y\",1); }\n";

/* gate unit v1: GOOD — publishes a token on its own unit topic forever. */
static const char selfc_gate_v1_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "int tk_dly_tsk(unsigned int ms);\n"
    "int kdds_open(const char *name, int qos);\n"
    "int kdds_pub(int h, const void *data, int len);\n"
    "void selfc_main(void){\n"
    "  int h = kdds_open(\"unit/gate/out\", 0);\n"
    "  const char *tok = \"A:1\";\n"
    "  for(;;){ if(h>=0) kdds_pub(h, tok, 3);\n"
    "    tm_printf((const unsigned char *)\"gate v1 served A:1\\n\");\n"
    "    tk_dly_tsk(300); }\n"
    "}\n";

/* fleet unit: GOOD — a non-local (gossiped) unit an ADOPTED author signed;
 * publishes a token on its own topic forever (proves it really runs in the
 * germ sandbox after the signature gate lets it through). */
static const char selfc_fleet_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "int tk_dly_tsk(unsigned int ms);\n"
    "int kdds_open(const char *name, int qos);\n"
    "int kdds_pub(int h, const void *data, int len);\n"
    "void selfc_main(void){\n"
    "  int h = kdds_open(\"unit/fleetu/out\", 0);\n"
    "  const char *tok = \"F:1\";\n"
    "  for(;;){ if(h>=0) kdds_pub(h, tok, 3);\n"
    "    tm_printf((const unsigned char *)\"fleet unit served F:1\\n\");\n"
    "    tk_dly_tsk(300); }\n"
    "}\n";

/* gate unit v2: BAD — crashes ~600ms after start (inside probation). */
static const char selfc_gate_v2_src[] =
    "int tm_printf(const unsigned char *fmt, ...);\n"
    "int tk_dly_tsk(unsigned int ms);\n"
    "void selfc_main(void){\n"
    "  tm_printf((const unsigned char *)\"gate v2 (bad build) starting\\n\");\n"
    "  tk_dly_tsk(600);\n"
    "  *(volatile int *)0 = 0;            /* dies in probation */\n"
    "}\n";

/* poll the supervisor until predicate or timeout (ms); yields to the
 * concurrent supervisor task via tk_dly_tsk. */
#define SELFC_T_POLL_MS  100

static void selfc_test(void)
{
    tm_printf((const UB *)"[selfc-test] ==== selfc-ring3 v1: the immune boundary "
              "(docs/architecture/50-evolution/selfc-ring3.md §5) ====\n");

    /* a sentinel: kdds round-trip proving the KERNEL is alive after a reap. */

    /* ---- capability boundary (link-time half, §1.2) ------------------- */
    {
        void *e = (void *)selfc_compile_resolve(selfc_pfs_src, "selfc_main",
                                                "pfs-probe", 1 /* isolated */);
        tm_printf((const UB *)"[selfc-test] capability(link): a unit naming "
                  "pfs_dag_save resolves entry=%s — p-fs is NOT in the API "
                  "table, so it cannot link (§1.2)\n", e ? "OK(BUG!)" : "NULL(refused)");
        if (e) tm_printf((const UB *)"[selfc-test] WARNING: p-fs linked — boundary breach\n");
    }

    /* ================= [selfc-isolated] (CURE) ====================== */
    {
        selfc_sup_reset();
        selfc_sup_set_probation(10000);          /* default-ish; crash is instant */
        U4 r0 = selfc_reaped_count;

        /* save + germinate the crash unit (the supervisor task compiles+forks
         * it; the cert never forks). */
        INT cs = pfs_dag_save((const UB *)"unit/crash", 10,
                              selfc_crash_src, (UW)s_len(selfc_crash_src));
        selfc_note_local("crash");
        INT clause_ok = (cs == PFS_OK);
        if (clause_ok) selfc_germ_launch("crash", 1);

        /* wait for exactly one reap (bounded), yielding to the supervisor task
         * that does the fork + reap. */
        for (INT t = 0; t < 120 && selfc_reaped_count == r0; t++)
            tk_dly_tsk(SELFC_T_POLL_MS);

        U4 reaped_delta = selfc_reaped_count - r0;

        /* sentinel: a fresh kdds round-trip AFTER the reap — kernel alive. */
        W sh = kdds_open_poll("selfc/sentinel", KDDS_QOS_LATEST_ONLY);
        INT sentinel_ok = 0;
        if (sh >= 0) {
            const char *ping = "PING";
            UB rb[8];
            if (kdds_pub(sh, ping, 4) == 0) {
                for (INT t = 0; t < 10; t++) {
                    W g = kdds_sub(sh, rb, sizeof rb, 0);
                    if (g == 4 && rb[0]=='P' && rb[1]=='I') { sentinel_ok = 1; break; }
                    tk_dly_tsk(50);
                }
            }
            kdds_close(sh);
        }

        INT pass = clause_ok
                && (reaped_delta == 1)
                && selfc_last_signaled
                && (selfc_last_termsig == SIGSEGV)
                && sentinel_ok;
        tm_printf((const UB *)"[selfc-test] isolated: reaped_delta=%u(==1) "
                  "signaled=%d termsig=%d(==%d SIGSEGV) sentinel=%d\n",
                  (unsigned)reaped_delta, selfc_last_signaled,
                  selfc_last_termsig, SIGSEGV, sentinel_ok);
        if (pass) tm_printf((const UB *)"[selfc-isolated] PASS\n");
        else      tm_printf((const UB *)"[selfc-isolated] FAIL\n");
    }

    /* ================= [selfc-rollback] ============================= */
    INT roll_pass = 0;
    {
        selfc_sup_reset();
        selfc_sup_set_probation(3000);           /* short probation for CI time */

        /* unit short name = "gate"; its SOURCE lives at p-fs ref "unit/gate"
         * and its topics under "unit/gate/" (§1.1). save v1 (good) then v2
         * (bad) — head becomes seq 2. */
        INT s1 = pfs_dag_save((const UB *)"unit/gate", 9,
                              selfc_gate_v1_src, (UW)s_len(selfc_gate_v1_src));
        INT s2 = pfs_dag_save((const UB *)"unit/gate", 9,
                              selfc_gate_v2_src, (UW)s_len(selfc_gate_v2_src));
        selfc_note_local("gate");

        U4 head = selfc_head_seq("gate");        /* should be 2 */
        /* germinate the head (v2): the supervisor task compiles + forks it. */
        selfc_germ_launch("gate", head);

        /* wait for v2 to die in probation and seq 1 to take over. */
        INT ran1 = 0;
        for (INT t = 0; t < 120; t++) {
            if (selfc_sup_running_seq("gate") == 1) { ran1 = 1; break; }
            tk_dly_tsk(SELFC_T_POLL_MS);
        }

        INT seq2_bad = selfc_sup_seq_is_bad("gate", 2);
        INT deaths   = selfc_sup_deaths("gate");

        /* served-token-after-rollback: subscribe unit/gate/out, see A:1 from
         * the v1 germ's OWN process (cannot be faked by a parent print). The
         * pump drains the v1 germ's PUB frames into the real kdds topic. */
        INT served = 0;
        W gh = kdds_open_poll("unit/gate/out", KDDS_QOS_LATEST_ONLY);
        if (gh >= 0) {
            UB rb[8];
            for (INT t = 0; t < 60; t++) {
                W g = kdds_sub(gh, rb, sizeof rb, 0);
                if (g == 3 && rb[0]=='A' && rb[1]==':' && rb[2]=='1') { served = 1; break; }
                tk_dly_tsk(SELFC_T_POLL_MS);
            }
            kdds_close(gh);
        }

        roll_pass = (s1 == PFS_OK) && (s2 == PFS_OK) && (head == 2)
                 && ran1 && seq2_bad && served && (deaths == 1);
        tm_printf((const UB *)"[selfc-test] rollback: head=%u(==2) ran_seq1=%d "
                  "seq2_bad=%d served_A:1=%d deaths=%d(==1)\n",
                  (unsigned)head, ran1, seq2_bad, served, deaths);
        if (roll_pass) tm_printf((const UB *)"[selfc-rollback] PASS\n");
        else           tm_printf((const UB *)"[selfc-rollback] FAIL\n");
    }

    /* reap the long-running v1 germ before the read-only lineage gate so no
     * germ child lingers across the (fork-free) lineage walk. */
    selfc_sup_reset();

    /* ================= [selfc-lineage] ============================= */
    {
        /* version chain walkable: read unit/gate @2 and @1; seqs contiguous,
         * content distinct. */
        static UB b1[PFS_BLOCK_MAX], b2[PFS_BLOCK_MAX];
        INT r2 = pfs_dag_read_at((const UB *)"unit/gate", 9, 2, b2, sizeof b2);
        INT r1 = pfs_dag_read_at((const UB *)"unit/gate", 9, 1, b1, sizeof b1);
        INT chain_walk = (r1 > 0) && (r2 > 0) && (r1 != r2 ||
                          memcmp(b1, b2, (size_t)(r1 < r2 ? r1 : r2)) != 0);

        /* self/lin chain hash-verifies AND carries the unit events in order:
         * at least germ@1, germ@2, reap@2, rollback (the rollback flow). */
        INT ng = 0, nr = 0, nrb = 0, okc = 0;
        INT verify = lm_self_unit_lineage_check(&ng, &nr, &nrb, &okc);
        INT events_ok = verify && okc && (ng >= 2) && (nr >= 1) && (nrb >= 1);

        tm_printf((const UB *)"[selfc-test] lineage: chain_walk=%d (v1 %d B, v2 "
                  "%d B, distinct) self/lin verify=%d germ=%d reap=%d rollback=%d\n",
                  chain_walk, r1, r2, okc, ng, nr, nrb);
        if (chain_walk && events_ok)
            tm_printf((const UB *)"[selfc-lineage] PASS\n");
        else
            tm_printf((const UB *)"[selfc-lineage] FAIL\n");
    }

    /* ================= [sign-fleet] (the headline unlock) ============ */
    /* signing.md §4.2: a self-compiled unit AUTHORED + SIGNED by node A may
     * germinate on node B once B has ADOPTED A's key — dropping LOCAL-ONLY for
     * signed+adopted units. Unsigned / wrong-key / un-adopted units are
     * REFUSED. Modeled in-process: "node A" is a derived test keypair; the unit
     * source + its signed manifest are gossiped objects (saved to p-fs but
     * NOT noted local), exactly as a remote unit arrives. The germ sandbox
     * still wraps the unit (signing is provenance; the germ is the boundary). */
    {
        INT pass = 1;
        selfc_sup_reset();
        selfc_sup_set_probation(10000);
        static SIGN_ALLOW_SAVE kept;
        sign_allow_save(&kept);
        sign_allow_clear();

        /* derive node A's keypair (the remote author) + an EVIL keypair. */
        U1 a_seed[ED25519_SEED_LEN], a_pk[ED25519_PUBLIC_KEY_LEN], a_sk[ED25519_SECRET_KEY_LEN];
        U1 e_seed[ED25519_SEED_LEN], e_pk[ED25519_PUBLIC_KEY_LEN], e_sk[ED25519_SECRET_KEY_LEN];
        for (INT i = 0; i < ED25519_SEED_LEN; i++) { a_seed[i] = (U1)(0x21 + i*5u); e_seed[i] = (U1)(0x42 + i*9u); }
        ed25519_keypair_from_seed(a_seed, a_pk, a_sk);
        ed25519_keypair_from_seed(e_seed, e_pk, e_sk);

        /* the gossiped unit source lands at unit/fleetu (NOT noted local). */
        INT su = pfs_dag_save((const UB *)"unit/fleetu", 11,
                              selfc_fleet_src, (UW)s_len(selfc_fleet_src));
        U4 fseq = selfc_head_seq("fleetu");
        U1 uid[PFS_ID_LEN];
        INT have_id = selfc_unit_id("fleetu", fseq, uid);

        /* (1) DISEASE — UNSIGNED + non-local: no manifest, allowlist empty. */
        INT unsigned_refused = !selfc_is_accepted("fleetu")
                            && !selfc_signed_accept("fleetu", fseq);
        tm_printf((const UB *)"[sign-test] fleet: unsigned+non-local refused=%d\n",
                  unsigned_refused);
        if (!unsigned_refused) pass = 0;

        /* helper: publish a manifest for fleetu signed by an explicit key. */
        /* body = artifact_id(32) || ver_le(4) — must match sign.c exactly. */
        #define FLEET_PUBLISH_SIG(SK, PK) do { \
            SIGN_MANIFEST _m; _m.magic = SIGN_MANIFEST_MAGIC; _m.version = SIGN_MANIFEST_VER; \
            _m.artifact_ver = fseq; _m._pad = 0; \
            memcpy(_m.artifact_id, uid, PFS_ID_LEN); memcpy(_m.signer_pk, (PK), 32); \
            U1 _b[36]; memcpy(_b, uid, PFS_ID_LEN); \
            _b[32]=(U1)(fseq&0xFF);_b[33]=(U1)((fseq>>8)&0xFF);_b[34]=(U1)((fseq>>16)&0xFF);_b[35]=(U1)((fseq>>24)&0xFF); \
            ed25519_sign(_m.sig, _b, sizeof _b, (SK)); \
            (void)pfs_dag_save((const UB *)"unitsig/fleetu", 14, &_m, (UW)sizeof _m); \
        } while (0)

        /* (2) DISEASE — signed by EVIL, who is NOT adopted: a VALID signature
         *     but the operator never adopted that key -> REFUSED. */
        FLEET_PUBLISH_SIG(e_sk, e_pk);
        INT evil_refused = !selfc_signed_accept("fleetu", fseq);
        tm_printf((const UB *)"[sign-test] fleet: valid sig by NON-adopted (evil) "
                  "key refused=%d\n", evil_refused);
        if (!evil_refused) pass = 0;

        /* (3) re-publish the manifest signed by author A, and adopt A's key. */
        FLEET_PUBLISH_SIG(a_sk, a_pk);
        sign_allow_add(a_pk);                       /* `selfc adopt key <A>` */
        INT adopted_accept = selfc_signed_accept("fleetu", fseq);
        tm_printf((const UB *)"[sign-test] fleet: signed-by-adopted-A accept=%d "
                  "(non-local!)\n", adopted_accept);
        if (!adopted_accept) pass = 0;

        /* (3b) DISEASE — POISONED body: change the gossiped source AFTER A
         *      signed it, so its content-id moves -> the A signature no longer
         *      binds the bytes -> REFUSED even though A is adopted. */
        {
            static char poison[sizeof selfc_fleet_src + 4];
            INT pl = 0; for (; selfc_fleet_src[pl]; pl++) poison[pl] = selfc_fleet_src[pl];
            poison[1] ^= 0x01;                      /* mutate one source byte */
            INT sp = pfs_dag_save((const UB *)"unit/fleetu", 11, poison, (UW)pl);
            U4 pseq = selfc_head_seq("fleetu");     /* head moved to the poison */
            INT poison_refused = !selfc_signed_accept("fleetu", pseq);
            tm_printf((const UB *)"[sign-test] fleet: poisoned body (sig no longer "
                      "binds) refused=%d\n", poison_refused);
            if (!(sp == PFS_OK) || !poison_refused) pass = 0;
            /* restore the genuine source + A's manifest as the head for the run. */
            (void)pfs_dag_save((const UB *)"unit/fleetu", 11,
                               selfc_fleet_src, (UW)s_len(selfc_fleet_src));
            fseq = selfc_head_seq("fleetu");
            have_id = selfc_unit_id("fleetu", fseq, uid);
            FLEET_PUBLISH_SIG(a_sk, a_pk);
        }

        /* (4) CURE — actually germinate the signed+adopted non-local unit and
         *     prove it RUNS inside the germ sandbox (its OWN process publishes
         *     F:1 — a parent print cannot fake it). selfc_run_germ enforces the
         *     same gate the shell does; here we go straight to germ_launch with
         *     the gate already asserted (adopted_accept). */
        INT served = 0;
        if (adopted_accept && have_id && su == PFS_OK) {
            selfc_germ_launch("fleetu", fseq);
            W gh = kdds_open_poll("unit/fleetu/out", KDDS_QOS_LATEST_ONLY);
            if (gh >= 0) {
                UB rb[8];
                for (INT t = 0; t < 80; t++) {
                    W g = kdds_sub(gh, rb, sizeof rb, 0);
                    if (g == 3 && rb[0]=='F' && rb[1]==':' && rb[2]=='1') { served = 1; break; }
                    tk_dly_tsk(SELFC_T_POLL_MS);
                }
                kdds_close(gh);
            }
        }
        tm_printf((const UB *)"[sign-test] fleet: signed+adopted unit RAN in germ "
                  "sandbox served_F:1=%d\n", served);
        if (!served) pass = 0;

        #undef FLEET_PUBLISH_SIG
        sign_allow_restore(&kept);
        selfc_sup_reset();
        if (pass) tm_printf((const UB *)"[sign-fleet] PASS\n");
        else      tm_printf((const UB *)"[sign-fleet] FAIL\n");
    }

    /* tidy up: ensure no germ lingers; restore the shipped probation. The
     * certs' names lose their free pass: an unsigned unit/gate from a peer
     * would have run here for the rest of the boot. */
    selfc_sup_reset();
    selfc_sup_set_probation(10000);
    selfc_nlocal = 0;
}

/* ================= [selfc-rlimit] (ROADMAP 0-5) ======================
 * The germ's RESOURCE boundary (selfc_proc.c setrlimit) had no test: it was
 * written down, never made red. Three arms, each a unit run in a germ:
 *   cpu  : spins forever; with a 1 s RLIMIT_CPU it must be reaped by a
 *          signal (SIGXCPU, or SIGKILL — Linux sends SIGKILL when the hard
 *          limit is reached and cur==max)
 *   fsize: raw syscalls (bypassing the API table on purpose — the resource
 *          boundary must hold even when the link-time one is dodged):
 *          open a /tmp file and write 1 byte; RLIMIT_FSIZE=0 -> SIGXFSZ
 *          (or exit 27 = EFBIG if SIGXFSZ is ignored)
 *   as   : raw mmap of 128 MiB > the 64 MiB RLIMIT_AS -> exit 12 (ENOMEM)
 * Negative control: -DSELFC_NO_RLIMIT (no setrlimit) -> all three FAIL.
 * fsize/as use x86_64 inline asm; on other hosts they print SKIP. */
/* (SELFC_RL_SYS, the raw-syscall helper text, is defined at the top: the
 * `selfc save ... write|noisy` sources of [selfc-eval] use it too.) */
static const char selfc_rl_cpu_src[] =
    "void selfc_main(void){ volatile unsigned long x = 0; for(;;) x++; }\n";
#if defined(__x86_64__)
static const char selfc_rl_fsz_src[] =
    SELFC_RL_SYS
    "void selfc_main(void){\n"
    "  const char *p = \"/tmp/selfc-rlimit-probe\";\n"
    "  long fd = sc6(2, (long)p, 01|0100|01000, 0600, 0, 0, 0);  /* open */\n"
    "  if (fd < 0) sc6(231, 3, 0, 0, 0, 0, 0);       /* exit 3: could not open */\n"
    "  long w = sc6(1, fd, (long)\"x\", 1, 0, 0, 0);    /* write 1 byte */\n"
    "  sc6(87, (long)p, 0, 0, 0, 0, 0);               /* unlink */\n"
    "  sc6(231, w == 1 ? 0 : (w < 0 ? -w : 4), 0, 0, 0, 0, 0);\n"
    "}\n";
static const char selfc_rl_as_src[] =
    SELFC_RL_SYS
    "void selfc_main(void){\n"
    "  long m = sc6(9, 0, 128L<<20, 3, 0x22, -1, 0);  /* mmap anon 128 MiB */\n"
    "  sc6(231, (m < 0 && m > -4096) ? -m : 0, 0, 0, 0, 0, 0);\n"
    "}\n";
#endif

/* run one unit in a germ, wait up to wait_ms for its reap.
 * Returns 1 if reaped (signaled/termsig/exitcode valid), 0 if still alive. */
static int selfc_rl_run(const char *name, const char *src, INT wait_ms)
{
    char key[PFS_NAME_MAX + 1];
    s_copy(key, "unit/", (INT)sizeof key);
    s_copy(key + 5, name, (INT)sizeof key - 5);
    selfc_sup_reset();
    U4 r0 = selfc_reaped_count;
    if (pfs_dag_save((const UB *)key, (UW)s_len(key), src, (UW)s_len(src)) != PFS_OK) {
        tm_printf((const UB *)"[selfc-rlimit] %s: p-fs save failed\n", (const UB *)name);
        return 0;
    }
    selfc_note_local(name);
    selfc_germ_launch(name, selfc_head_seq(name));
    for (INT t = 0; t * SELFC_T_POLL_MS < wait_ms && selfc_reaped_count == r0; t++)
        tk_dly_tsk(SELFC_T_POLL_MS);
    return selfc_reaped_count != r0;
}

static void selfc_rlimit_test(void)
{
    INT ok_cpu, ok_fsz = -1, ok_as = -1, r;
    tm_printf((const UB *)"[selfc-rlimit] ==== the germ's resource boundary "
              "(ROADMAP 0-5, resource-budget.md) ====\n");
    selfc_sup_set_probation(10000);
    selfc_sup_set_cpu_budget(1);
    r = selfc_rl_run("rlcpu", selfc_rl_cpu_src, 6000);
    ok_cpu = r && selfc_last_signaled
          && (selfc_last_termsig == SIGXCPU || selfc_last_termsig == SIGKILL);
    tm_printf((const UB *)"[selfc-rlimit] cpu: reaped=%d signaled=%d termsig=%d "
              "(want SIGXCPU %d or SIGKILL %d within 6 s) -> %s\n",
              r, selfc_last_signaled, selfc_last_termsig, SIGXCPU, SIGKILL,
              (const UB *)(ok_cpu ? "PASS" : "FAIL"));
    selfc_sup_set_cpu_budget(0);
#if defined(__x86_64__)
    r = selfc_rl_run("rlfsz", selfc_rl_fsz_src, 3000);
    ok_fsz = r && ((selfc_last_signaled && selfc_last_termsig == SIGXFSZ)
                   || (!selfc_last_signaled && selfc_last_exitcode == 27));
    tm_printf((const UB *)"[selfc-rlimit] fsize: reaped=%d signaled=%d termsig=%d "
              "exit=%d (want SIGXFSZ %d or exit 27 EFBIG) -> %s\n",
              r, selfc_last_signaled, selfc_last_termsig, selfc_last_exitcode,
              SIGXFSZ, (const UB *)(ok_fsz ? "PASS" : "FAIL"));
    r = selfc_rl_run("rlas", selfc_rl_as_src, 3000);
    ok_as = r && !selfc_last_signaled && selfc_last_exitcode == 12;
    tm_printf((const UB *)"[selfc-rlimit] as: reaped=%d signaled=%d exit=%d "
              "(want exit 12 ENOMEM for 128 MiB > 64 MiB) -> %s\n",
              r, selfc_last_signaled, selfc_last_exitcode,
              (const UB *)(ok_as ? "PASS" : "FAIL"));
#else
    tm_printf((const UB *)"[selfc-rlimit] fsize/as: SKIP (x86_64 inline asm only)\n");
#endif
    selfc_sup_reset();
    selfc_sup_set_probation(10000);
    selfc_nlocal = 0;                       /* as at the end of selfc_test */
    if (ok_cpu && ok_fsz != 0 && ok_as != 0)
        tm_printf((const UB *)"[selfc-rlimit] ALL PASS\n");
    else
        tm_printf((const UB *)"[selfc-rlimit] FAIL\n");
}

/* DISEASE driver (selfc-ring3.md §5.1): compile the crash unit and run it
 * LEGACY in-kernel (no crash boundary). The fault re-executes and the whole
 * ./p-kernel process dies — the measurable disease the germ boundary cures.
 * Used by samples/11_distributed/run_selfc_isolation.sh. */
static void selfc_crashdemo(void)
{
    tm_printf((const UB *)"[selfc] crashdemo: running a null-deref unit LEGACY "
              "in-kernel (NO boundary) — this should KILL the node (§5.1 disease)\n");
    selfc_compile_and_run(selfc_crash_src, "selfc_main", "crashdemo");
    /* yield so the unguarded crash task gets the CPU and faults; if the
     * disease is real this never returns (the process dies). */
    for (INT i = 0; i < 20; i++) tk_dly_tsk(100);
    tm_printf((const UB *)"[selfc] crashdemo: node SURVIVED (unexpected — the "
              "unguarded fault did not kill it)\n");
}

#else /* !HAVE_LIBTCC ------------------------------------------------ */

ER selfc_compile_and_run(const char *src, const char *entry_sym,
                         const char *what)
{
    (void)src; (void)entry_sym; (void)what;
    tm_printf((const UB *)"[selfc] this build has no libtcc "
              "(HAVE_LIBTCC off) — cannot self-compile.\n"
              "[selfc] install libtcc-dev and rebuild boot/linux.\n");
    return E_NOSPT;
}

static void selfc_ls(void)
{
    tm_printf((const UB *)"[selfc] no libtcc in this build — 0 units\n");
}

/* no-libtcc stubs for the verbs selfc_cmd dispatches (the NO_LIBTCC stub
 * pattern, selfc.c:270 historic). selfc/ring3 is hosted+libtcc only; the
 * Play tier reaches these via SELFC_TIER_PLAY -> codegen off (§4). */
static int  selfc_isolation_on(void) { return 1; }
#if defined(SELFC_NC_SAVE_RUNS)
static void selfc_note_local(const char *name)  { (void)name; }
#endif
static U4 selfc_note_adopt(const char *name, U4 seq)
{
    (void)name; (void)seq;
    tm_printf((const UB *)"[selfc] no libtcc — adopt is a no-op (cannot "
              "germinate units without a compiler)\n");
    return 0;
}
static int selfc_retire(const char *name)
{
    (void)name;
    tm_printf((const UB *)"[selfc] no libtcc — nothing runs, nothing to retire\n");
    return -2;
}
static void selfc_sign_adopted(const char *name)
{
    (void)name;
    tm_printf((const UB *)"[selfc] no libtcc — nothing is adopted, so nothing "
              "is signed\n");
}
static void selfc_run_germ(const char *name)
{
    (void)name;
    tm_printf((const UB *)"[selfc] this build has no libtcc — cannot "
              "germinate units. install libtcc-dev and rebuild.\n");
}
/* the demo `save` writes the unit/<name> ref on every build (so a no-libtcc
 * node's save still replicates to a compiler-equipped peer under the name
 * that peer's `selfc run` reads). Same body as the libtcc-side helper. */
static INT selfc_unit_ref(const char *name, char *out, INT max)
{
    INT i = 0;
    const char *pfx = "unit/";
    for (INT k = 0; pfx[k] && i < max - 1; k++) out[i++] = pfx[k];
    for (INT k = 0; name[k] && i < max - 1; k++) out[i++] = name[k];
    out[i] = '\0';
    return i;
}
/* signing the unit manifest needs no compiler, but on a no-libtcc node the
 * manifest publish stays a no-op (honest: such a node has no germination
 * path of its own; a compiler-equipped peer that adopts its key would
 * re-sign on its own save). 2-2: the save no longer signs, so only the head
 * probe stays a stub (the save says version 0 on such a node). */
static U4   selfc_head_seq(const char *name) { (void)name; return 0; }
static void selfc_test(void)
{
    tm_printf((const UB *)"[selfc] no libtcc in this build — selfc-ring3 "
              "gates need a compiler. (native-only; see CI ump-x86_64)\n");
}
static void selfc_crashdemo(void)
{
    tm_printf((const UB *)"[selfc] no libtcc — cannot run the crash unit\n");
}
static void selfc_rlimit_test(void)
{
    tm_printf((const UB *)"[selfc-rlimit] SKIP (no libtcc in this build)\n");
}
/* 2-3 states: nothing runs without a compiler (selfc_proc.c still links
 * the two supervisor hooks). */
void selfc_state_note_bad(const char *name, U4 seq) { (void)name; (void)seq; }
int  selfc_state_rollback_target(const char *name, U4 from) { (void)name; (void)from; return -1; }
static int  selfc_state_refuses(const char *name, U4 want) { (void)name; (void)want; return 0; }
static void selfc_state_adopted(const char *name, U4 seq) { (void)name; (void)seq; }
static void selfc_state_retire(const char *name) { (void)name; }
static void selfc_try(const char *name, U4 seq)
{
    (void)name; (void)seq;
    tm_printf((const UB *)"[selfc] no libtcc — cannot try units\n");
}
static void selfc_hist(void)
{
    tm_printf((const UB *)"[selfc] no libtcc — no unit states\n");
}
/* 2-5: nothing can be evaluated without a compiler; adopt goes on as 2-2. */
static void selfc_eval(const char *name, U4 seq)
{
    (void)name; (void)seq;
    tm_printf((const UB *)"[selfc-eval] no libtcc — cannot evaluate units\n");
}
static int  selfc_eval_refuses(const char *name, U4 want) { (void)name; (void)want; return 0; }
static void selfc_eval_hist(void)
{
    tm_printf((const UB *)"[selfc-eval] no libtcc — no evals\n");
}

#endif /* HAVE_LIBTCC */

/* ------------------------------------------------------------------ */
/* shell command                                                       */
/* ------------------------------------------------------------------ */

/* scratch for `selfc run` — p-fs objects are <= PFS_BLOCK_MAX bytes,
 * static so it never burdens the shell task's stack
 * (feedback_hosted_relay_stack_overflow) */
static UB selfc_srcbuf[PFS_BLOCK_MAX + 1];

static void selfc_usage(void)
{
    tm_printf((const UB *)
        "usage: selfc demo            compile+run the built-in demo (LEGACY in-task)\n"
        "       selfc save <name> [crash|long|echo|spin|write|noisy|oom|broken]  write demo C source to p-fs unit/<name> (a new version; not run, not signed)\n"
        "       selfc try <name> [<ver>]    run one version on trial (not adopted; dying in probation makes it BAD)\n"
        "       selfc eval <name> [<ver>]   run one version twice and keep its musts (M1-M4) and shoulds (S1-S3); adopt refuses a failed must\n"
        "       selfc eval hist       the evals kept in self/lin\n"
        "       selfc adopt <name> [<ver>]  accept THIS version (default the head; an older one rolls back; a BAD one is refused)\n"
        "       selfc hist            the unit state changes kept in self/lin\n"
        "       selfc sign <name>     publish a signed manifest for the adopted version (peers that adopted the key)\n"
        "       selfc retire <name>   take the accept away (run refuses) and stop its running germ\n"
        "       selfc adopt key <hex> adopt a signer key (fleet evolution, §4.2)\n"
        "       selfc pubkey          print this node's signer pubkey\n"
        "       selfc run <name>      germinate <name> in a germ process (crash boundary)\n"
        "       selfc test            run the selfc-ring3 acceptance gates (§5)\n"
        "       selfc ls              list compiled units + germ reaps\n");
}


/* extract a <name> token into nm (NUL-terminated); returns len or 0 */
static INT selfc_token(const UB **pp, const UB *end, char *nm, INT max)
{
    const UB *p = *pp;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    INT i = 0;
    while (p < end && *p != ' ' && *p != '\t' && i < max - 1)
        nm[i++] = (char)*p++;
    nm[i] = '\0';
    *pp = p;
    return i;
}

/* a unit's name: the p-fs ref is "unit/<name>" in PFS_NAME_MAX characters, so
 * a longer name was cut there and two units with the same first 11 characters
 * shared one source (adopt of one ran the other). 0 = none, or too long. */
#define SELFC_UNIT_NAME_MAX (PFS_NAME_MAX - 5)
static INT selfc_name_token(const UB **pp, const UB *end, char *nm, INT max)
{
    INT nl = selfc_token(pp, end, nm, max);
    if (nl == 0) { selfc_usage(); return 0; }
    if (nl > SELFC_UNIT_NAME_MAX) {
        tm_printf((const UB *)"[selfc] unit name too long (at most %d characters) "
                  "— nothing done\n", SELFC_UNIT_NAME_MAX);
        return 0;
    }
    return nl;
}

void selfc_cmd(const UB *line, INT n)
{
    const UB *p   = line + 5;          /* skip "selfc" */
    const UB *end = line + n;
    while (p < end && (*p == ' ' || *p == '\t')) p++;

    if (p < end && tok_is(p, end, "crashdemo")) {
        /* §5.1 disease driver: a crash unit run LEGACY in-kernel (kills node).*/
        selfc_crashdemo();

    } else if (p < end && tok_is(p, end, "demo")) {
        selfc_compile_and_run(selfc_demo_src, "selfc_main", "demo");

    } else if (p < end && tok_is(p, end, "save")) {
        p += 4;
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        /* the unit source lives at p-fs ref "unit/<name>" (§1.1) — the ref
         * selfc_head_seq / selfc_unit_id / selfc run read. Saving at "<name>"
         * left save -> run disconnected even on this node (D5-e, 2026-10-24). */
        char uref[PFS_NAME_MAX + 1];
        INT  ul = selfc_unit_ref(nm, uref, sizeof uref);
        const char *src = selfc_demo_src;
        char kind[8];
        INT  kl = selfc_token(&p, end, kind, sizeof kind);
        if (kl > 0) {
            const UB *kp = (const UB *)kind;
            if (tok_is(kp, kp + kl, "crash"))      src = selfc_save_crash_src;
            else if (tok_is(kp, kp + kl, "long"))  src = selfc_save_long_src;
            else if (tok_is(kp, kp + kl, "echo"))  src = selfc_save_echo_src;
            else if (tok_is(kp, kp + kl, "spin"))  src = selfc_save_spin_src;
            else if (tok_is(kp, kp + kl, "broken")) src = selfc_save_broken_src;
#if defined(__x86_64__)
            else if (tok_is(kp, kp + kl, "write")) src = selfc_save_write_src;
            else if (tok_is(kp, kp + kl, "noisy")) src = selfc_save_noisy_src;
            else if (tok_is(kp, kp + kl, "oom"))   src = selfc_save_oom_src;
#else
            else if (tok_is(kp, kp + kl, "write") || tok_is(kp, kp + kl, "noisy")
                     || tok_is(kp, kp + kl, "oom")) {
                tm_printf((const UB *)"[selfc] save %s: x86_64 hosts only\n",
                          (const UB *)kind);
                return;
            }
#endif
            else { selfc_usage(); return; }
        }
        INT r = pfs_dag_save((const UB *)uref, (UW)ul,
                             src, (UW)s_len(src));
        if (r == PFS_OK) {
            /* ROADMAP 2-2: writing is not running and not deploying. The
             * save neither accepts the unit here (`selfc adopt`) nor signs
             * it for peers (`selfc sign`). */
#if defined(SELFC_NC_SAVE_RUNS)
            selfc_note_local(nm);          /* falsifier: save accepts ([selfc-split] q1) */
#endif
            tm_printf((const UB *)"[selfc] %s source (%d bytes of C) "
                      "saved as p-fs object '%s' (version %u) — written only "
                      "(`selfc adopt %s` to run it, `selfc sign %s` to let an "
                      "adopting peer run it); it replicates like any block\n",
                      (const UB *)(kl > 0 ? kind : "demo"), s_len(src), (const UB *)uref,
                      (unsigned)selfc_head_seq(nm), (const UB *)nm, (const UB *)nm);
        } else
            tm_printf((const UB *)"[selfc] pfs save failed (%d)\n", r);

    } else if (p < end && tok_is(p, end, "adopt")) {
        p += 5;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p < end && tok_is(p, end, "key")) {
            /* signing.md §3.2/§4.2: `selfc adopt key <64-hex>` adopts a SIGNER
             * NODE KEY into the allowlist. A unit signed by this key may now
             * germinate here EVEN IF non-local (fleet evolution). The key
             * belongs to a NODE, never a human (§0): no profile/handle. */
            p += 3;
            U1 pk[ED25519_PUBLIC_KEY_LEN];
            if (selfc_parse_hexkey(&p, end, pk) != ED25519_PUBLIC_KEY_LEN) {
                tm_printf((const UB *)"[selfc] adopt key: expected a 64-hex-char "
                          "node pubkey\n");
            } else if (sign_allow_add(pk)) {
                tm_printf((const UB *)"[selfc] ADOPTED signer key — units signed "
                          "by it may now germinate here even if non-local "
                          "(signing.md §4.2 fleet evolution; germ sandbox "
                          "still wraps execution)\n");
            } else {
                tm_printf((const UB *)"[selfc] adopt key: allowlist full\n");
            }
            return;
        }
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        /* `selfc adopt <name> [<version>]` (2-2): pin one version; an older
         * number is the rollback. Without a number: the head now. */
        char vs[12];
        INT  vl = selfc_token(&p, end, vs, sizeof vs);
        U4   want = 0;
        for (INT k = 0; k < vl; k++) {
            if (vs[k] < '0' || vs[k] > '9' || want > 99999999u) { selfc_usage(); return; }
            want = want * 10u + (U4)(vs[k] - '0');
        }
        if (vl > 0 && want == 0) { selfc_usage(); return; }
        if (selfc_state_refuses(nm, want)) return;   /* 2-3: a bad version */
        if (selfc_eval_refuses(nm, want)) return;    /* 2-5: a failed must */
        U4 got = selfc_note_adopt(nm, want);
        if (got == 0) {
            tm_printf((const UB *)"[selfc] adopt '%s': no version %u in p-fs "
                      "(or the table is full) — not adopted\n",
                      (const UB *)nm, (unsigned)want);
            return;
        }
        tm_printf((const UB *)"[selfc] ADOPTED '%s' version %u — explicit "
                  "operator accept of THIS version (selfc-ring3.md §3, ROADMAP "
                  "2-2): `selfc run` germinates it until adopted again. (A "
                  "non-local unit needs `selfc adopt key <hex>` + a signature.)\n",
                  (const UB *)nm, (unsigned)got);
        selfc_state_adopted(nm, got);

    } else if (p < end && tok_is(p, end, "sign")) {
        p += 4;
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        selfc_sign_adopted(nm);

    } else if (p < end && tok_is(p, end, "retire")) {
        p += 6;
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        selfc_state_retire(nm);         /* 2-3: kept, and the germ is stopped */
        int r = selfc_retire(nm);
        if (r > 0)
            tm_printf((const UB *)"[selfc] RETIRED '%s' — `selfc run` refuses "
                      "it until a version is adopted again\n", (const UB *)nm);
        else if (r == 0)
            tm_printf((const UB *)"[selfc] retire '%s': it was not adopted "
                      "(marked retired: signed versions are refused too)\n",
                      (const UB *)nm);
        else if (r == -1)
            tm_printf((const UB *)"[selfc] retire '%s': the retired table is "
                      "full — NOT retired\n", (const UB *)nm);

    } else if (p < end && tok_is(p, end, "run")) {
        p += 3;
        char nm[PFS_NAME_MAX + 1];
        INT  nl = selfc_token(&p, end, nm, sizeof nm);
        if (nl == 0) { selfc_usage(); return; }
        if (!selfc_isolation_on()) {
            /* DISEASE path (SELFC_ISOLATE=0): legacy in-kernel task — a crash
             * kills the node. Kept exactly so [selfc-isolated] can capture the
             * real death (selfc-ring3.md §5.1). */
            INT len = -1;
            for (INT t = 0; t < 6; t++) {
                len = pfs_dag_read((const UB *)nm, (UW)nl,
                                   selfc_srcbuf, PFS_BLOCK_MAX);
                if (len >= 0) break;
                tk_dly_tsk(400);
            }
            if (len < 0) {
                tm_printf((const UB *)"[selfc] p-fs object '%s' not found (%d)\n",
                          (const UB *)nm, len);
                return;
            }
            selfc_srcbuf[len] = '\0';
            tm_printf((const UB *)"[selfc] SELFC_ISOLATE=0 — running '%s' "
                      "LEGACY in-kernel (no crash boundary)\n", (const UB *)nm);
            selfc_compile_and_run((const char *)selfc_srcbuf, "selfc_main", nm);
        } else {
            if (nl > SELFC_UNIT_NAME_MAX) {      /* as selfc_name_token */
                tm_printf((const UB *)"[selfc] unit name too long (at most %d "
                          "characters) — nothing done\n", SELFC_UNIT_NAME_MAX);
                return;
            }
            selfc_run_germ(nm);            /* v1 default: the crash boundary */
        }

    } else if (p < end && tok_is(p, end, "try")) {
        p += 3;
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        char vs[12];
        INT  vl = selfc_token(&p, end, vs, sizeof vs);
        U4   want = 0;
        for (INT k = 0; k < vl; k++) {
            if (vs[k] < '0' || vs[k] > '9' || want > 99999999u) { selfc_usage(); return; }
            want = want * 10u + (U4)(vs[k] - '0');
        }
        if (vl > 0 && want == 0) { selfc_usage(); return; }
        selfc_try(nm, want);

    } else if (p < end && tok_is(p, end, "hist")) {
        selfc_hist();

    } else if (p < end && tok_is(p, end, "eval")) {
        p += 4;
        char nm[PFS_NAME_MAX + 1];
        if (selfc_name_token(&p, end, nm, sizeof nm) == 0) return;
        if (tok_is((const UB *)nm, (const UB *)nm + s_len(nm), "hist")) {
            selfc_eval_hist();
            return;
        }
        char vs[12];
        INT  vl = selfc_token(&p, end, vs, sizeof vs);
        U4   want = 0;
        for (INT k = 0; k < vl; k++) {
            if (vs[k] < '0' || vs[k] > '9' || want > 99999999u) { selfc_usage(); return; }
            want = want * 10u + (U4)(vs[k] - '0');
        }
        if (vl > 0 && want == 0) { selfc_usage(); return; }
        selfc_eval(nm, want);

    } else if (p < end && tok_is(p, end, "test")) {
        selfc_test();

    } else if (p < end && tok_is(p, end, "rlimit")) {
        selfc_rlimit_test();

    } else if (p < end && tok_is(p, end, "ls")) {
        selfc_ls();

    } else if (p < end && tok_is(p, end, "pubkey")) {
        /* print this node's signer pubkey so a peer can `selfc adopt key`. */
        const U1 *pk = (sign_node_key_ensure() ? sign_node_pubkey() : 0);
        if (!pk) { tm_printf((const UB *)"[selfc] no node key\n"); return; }
        static const char hx[] = "0123456789abcdef";
        char out[ED25519_PUBLIC_KEY_LEN * 2 + 1];
        for (INT i = 0; i < ED25519_PUBLIC_KEY_LEN; i++) {
            out[i*2]   = hx[(pk[i] >> 4) & 0xF];
            out[i*2+1] = hx[pk[i] & 0xF];
        }
        out[ED25519_PUBLIC_KEY_LEN * 2] = '\0';
        tm_printf((const UB *)"[selfc] node pubkey: %s\n", (const UB *)out);

    } else {
        selfc_usage();
    }
}
