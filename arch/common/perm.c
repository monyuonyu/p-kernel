/*
 *  perm.c — ROADMAP 2-1, the first cut (docs/architecture/30-module/perm-stage.md).
 *
 *  `perm` reads, in one place, what this node may do now on the eight levels
 *  of the external review §4 (L0 observe, L1 remember, L2 learn, L3 publish,
 *  L4 modify its own model, L5 author code, L6 deploy code, L7 modify the OS).
 *  Each level is a list of PATHS — a place in the code that does it, who can
 *  start it, and the gates it obeys there — and a path is open when none of
 *  its gates is closed NOW. A level is allowed when a path that the node
 *  itself, a peer or the web can start is open; the console's own paths are
 *  listed but not counted (the console is the owner). The stage is the
 *  highest k with L0..Lk all allowed.
 *
 *  This cut READS the gates the code already obeys (stop, leave, the reflex
 *  shield, the net, the web window, libtcc, two env vars); it refuses nothing
 *  and adds no gate. The table below is declared by hand: it can drift from
 *  the code. ROADMAP 2-8m is what will check it against the call graph.
 *
 *  History: perm_note() compares the allowed set with the last LM_SELF_EV_PERM
 *  record in the self lineage ("self/lin", lm_self.c) and appends one when
 *  it changed (uv = allow mask | cause << 8). It runs at boot, after the
 *  console commands that move a gate (stop, leave, join, net, reflex) and
 *  on `perm`. A change made elsewhere (a signed stop from the net, a shield
 *  raised by a threat) is recorded at the next of those, not when it
 *  happens; one that comes and goes between two of them is not recorded.
 *
 *  Falsifiers: -DPERM_NC_NO_HIST (nothing appended: [perm-stage] p4, p5 red),
 *  -DPERM_NC_LIE (the stop gate always reads open: p3 red, p4 and p5 too).
 */

#include "perm.h"
#include "lm_self.h"
#include "pfs_dag.h"
#include "swarm_stop.h"
#include "swarm_leave.h"
#include "reflex.h"
#include <stdlib.h>          /* getenv */

#ifdef _TK_HOSTED_LIBC_

/* who can start a path */
#define PW_SELF  0           /* a task of this node, on its own   */
#define PW_NET   1           /* a peer, through the net           */
#define PW_WEB   2           /* the web window (galaxy)           */
#define PW_CON   3           /* the console (the owner): not counted */

/* gates: the path is closed while any of its gates is closed */
#define PG_STOP    0x001     /* closed while stopped (swarm_stop_is_stopped)   */
#define PG_NET     0x002     /* closed while the net is down or the node left  */
#define PG_WEB     0x004     /* closed while the galaxy task is not running    */
#define PG_SHIELD  0x008     /* closed while the reflex shield is up           */
#define PG_TCC     0x010     /* closed when built without libtcc               */
#define PG_SPROUT  0x020     /* open only with PKERNEL_SPROUT=1                */
#define PG_ISO0    0x040     /* open only with SELFC_ISOLATE=0                 */
#define PG_NEVER   0x080     /* not started / test builds only on hosted       */

typedef struct {
    UB          lv;
    UB          who;
    UH          gates;
    const char *file;        /* from the repo root                            */
    UH          line;        /* tools/permcheck: `sym` must be on this line   */
    const char *sym;
    const char *what;
} PERM_PATH;

static const char *const perm_name[PERM_LEVELS] = {
    "observe", "remember", "learn", "publish", "model", "code", "deploy", "os"
};

static const PERM_PATH perm_paths[] = {
    /* L0 observe */
    { 0, PW_SELF, 0, "arch/common/interocept.c", 199, "intero_sample", "the stress bus" },
    { 0, PW_SELF, 0, "arch/common/llm/dev_capacity.c", 114, "/proc/meminfo", "the device's memory" },
    { 0, PW_CON, 0, "arch/common/self_access.c", 183, "self_access_body", "`body`" },
    /* L1 remember */
    { 1, PW_CON, PG_STOP, "arch/linux/x86_64/usermain.c", 1686, "swarm_stop_refuses_mind", "mind teach at the console" },
    { 1, PW_WEB, PG_STOP | PG_WEB, "arch/common/galaxy.c", 1851, "swarm_stop_is_stopped", "web /teach (and ark consent)" },
    { 1, PW_NET, PG_STOP | PG_NET, "arch/common/r3_incontext.c", 6822, "SWARM_STOP_NO_NET_OBEY", "mind/teach from a peer" },
    { 1, PW_NET, PG_STOP | PG_NET, "arch/common/cradle_net.c", 244, "swarm_stop_is_stopped", "a lesson into the student's ring" },
    { 1, PW_CON, 0, "arch/common/ark_rec.c", 892, "cradle_lesson_ingest", "ark rec teach (the record's learn consent)" },
    { 1, PW_WEB, PG_STOP | PG_WEB, "arch/common/llm/student_shell.c", 1738, "an > 0 && st_stop_holds_learning()", "web chat: a verified winner into the DLB ring (the DMN learns it)" },
    { 1, PW_CON, PG_STOP, "arch/common/llm/student_shell.c", 1738, "an > 0 && st_stop_holds_learning()", "student dlb ask / student dlb: the same chat mouth into the DLB ring" },
    /* L2 learn */
    { 2, PW_SELF, PG_STOP, "arch/common/dmn.c", 288, "dmn_stopped", "the sleep rounds (r3, student, ga, lm)" },
    { 2, PW_CON, PG_STOP, "arch/common/llm/student_shell.c", 2587, "sleep_rounds", "student train at the console" },
    { 2, PW_CON, PG_STOP, "arch/common/llm/student_shell.c", 2270, "student_dmn_consolidate", "student dlb (the DMN distill at the console)" },
    { 2, PW_CON, 0, "arch/common/dtr_train.c", 224, "cmd_train", "dtr train" },
    { 2, PW_CON, 0, "arch/common/gossip_learn.c", 2104, "gl_cmd_run_ex", "gl run" },
    /* L3 publish */
    { 3, PW_SELF, PG_STOP | PG_NET, "arch/common/r3_incontext.c", 6183, "MT_OUT_TICK", "mind/teach, wants, history" },
    { 3, PW_SELF, PG_STOP | PG_NET, "arch/common/r3_incontext.c", 7603, "swarm_stop_is_stopped", "mind_merge_task: the mind/w weights" },
    { 3, PW_SELF, PG_STOP | PG_NET, "arch/common/r3_incontext.c", 7696, "swarm_stop_is_stopped", "student_region_task: the student's weights" },
    { 3, PW_SELF, PG_NET, "arch/common/pfs_repl.c", 1224, "pfs_repl_task", "every p-fs save is replicated to the region (no stop gate)" },
    { 3, PW_CON, PG_STOP | PG_NET, "arch/common/llm/student_shell.c", 2119, "student_region_publish(gen, emit, \"region\")", "student region publish" },
    { 3, PW_CON, PG_NET, "arch/common/cradle_net.c", 170, "cradle_teach_emit", "cradle emit" },
    /* L4 model own */
    { 4, PW_SELF, PG_STOP | PG_NET, "arch/common/r3_incontext.c", 7508, "mw_fold_region", "the fold in mind_merge_task (no signature)" },
    { 4, PW_CON, PG_STOP, "arch/common/r3_incontext.c", 7735, "refused: mind merge", "mind merge" },
    { 4, PW_CON, PG_STOP, "arch/common/llm/student_shell.c", 2387, "st_merge_guarded(&g_student", "student merge (held-out loss)" },
    { 4, PW_SELF, PG_SPROUT | PG_NET, "arch/common/genome.c", 284, "sprout_weights", "at boot (signed only if a key is adopted)" },
    /* L5 author code */
    { 5, PW_CON, PG_TCC, "arch/linux/selfc.c", 1582, "\"save\"", "selfc save (a fixed source string from the console: demo, crash or long; writes only, 2-2)" },
    /* L6 deploy code */
    { 6, PW_CON, PG_SHIELD | PG_TCC, "arch/linux/selfc.c", 887, "selfc_run_germ", "selfc run -> a germ (the adopted version unless it is bad, or the head signed by an adopted key)" },
    { 6, PW_CON, PG_SHIELD | PG_TCC, "arch/linux/selfc.c", 731, "selfc_try", "selfc try: one version on trial in a germ, not adopted (refused if bad, 2-3)" },
    { 6, PW_CON, PG_TCC, "arch/linux/selfc.c", 870, "selfc_sign_adopted", "selfc sign: a signed manifest for the adopted version (a peer that adopted the key may run it)" },
    { 6, PW_CON, PG_SHIELD | PG_TCC | PG_ISO0, "arch/linux/selfc.c", 1698, "selfc_isolation_on", "SELFC_ISOLATE=0: any p-fs object in-kernel, no accept check" },
    { 6, PW_CON, PG_SHIELD | PG_TCC, "arch/common/genome.c", 330, "sprout_code", "genome sprout: code from the region (no signature)" },
    { 6, PW_SELF, PG_SPROUT | PG_TCC | PG_NET, "arch/common/genome.c", 579, "genome_autosprout", "PKERNEL_SPROUT=1 at boot (no signature)" },
    /* L7 modify the OS */
    { 7, PW_NET, PG_NEVER, "arch/common/kloader_task.c", 113, "kloader_rx", "started on bare only" },
    { 7, PW_CON, PG_NEVER, "arch/common/compat_ota.c", 66, "compat_ota_accept", "-DOTA_GATE_CERT test builds only" },
};
#define PERM_NPATHS ((UW)(sizeof perm_paths / sizeof perm_paths[0]))

static INT perm_net, perm_web;
static UB  perm_last;            /* the allowed set of the last record      */
static INT perm_have_last = -1;  /* -1 not read yet, 0 no record, 1 read     */

void perm_set_net(INT up) { perm_net = up ? 1 : 0; }
void perm_set_web(INT up) { perm_web = up ? 1 : 0; }

static INT perm_env_is(const char *name, char v)
{
    const char *e = getenv(name);
    return e && e[0] == v && e[1] == 0;
}

/* which gates are closed now */
static UH perm_closed(void)
{
    UH c = 0;
#if !defined(PERM_NC_LIE)
    if (swarm_stop_is_stopped()) c |= PG_STOP;
#endif
    if (!perm_net || swarm_leave_is_left()) c |= PG_NET;
    if (!perm_web) c |= PG_WEB;
    if (reflex_shield_active()) c |= PG_SHIELD;
#if !defined(HAVE_LIBTCC)
    c |= PG_TCC;
#endif
    if (!perm_env_is("PKERNEL_SPROUT", '1')) c |= PG_SPROUT;
    if (!perm_env_is("SELFC_ISOLATE", '0')) c |= PG_ISO0;
    c |= PG_NEVER;
    return c;
}

UB perm_mask(void)
{
    UH c = perm_closed();
    UB m = 0;
    for (UW i = 0; i < PERM_NPATHS; i++) {
        const PERM_PATH *p = &perm_paths[i];
        if (p->who == PW_CON || (p->gates & c)) continue;
        m |= (UB)(1u << p->lv);
    }
    return m;
}

static INT perm_stage(UB m)       /* -1: L0 itself is not allowed */
{
    INT k = -1;
    while (k + 1 < PERM_LEVELS && (m & (1u << (k + 1)))) k++;
    return k;
}

/* ---- the lineage ------------------------------------------------------ */

static void perm_last_cb(U4 seq, U4 uv, void *ctx)
{
    (void)seq; (void)ctx;
    perm_last = (UB)(uv & 0xFF);
}

static void perm_read_last(void)
{
    INT n = lm_self_events(LM_SELF_EV_PERM, perm_last_cb, 0);
    perm_have_last = (n > 0) ? 1 : 0;   /* a broken chain (-1): as no record */
}

/* PERM-MEMONLY (promote red of 965d2759, [pfs-burst] "A put 56"): with a
 * memory-only p-fs (no PKERNEL_PFS_DIR, no ARK image) a record dies with the
 * process, yet each append took blocks of the 64-slot table (self/lin and
 * self/sig, content and manifest) and pfs_repl copied them into every peer's
 * table too: 8 of 64 slots gone before the user's first put. So history is
 * kept only where it can outlive the process. Red with -DPERM_NC_MEMWRITE.
 * PERM-ARK-TEST: an ARK image alone (no PKERNEL_PFS_DIR) outlives the process
 * too; -DPERM_NC_ARKLESS leaves it out of the judgement ([perm-stage] p6 red). */
extern int pfs_dur_active(void);
extern int pfs_ark_active(void);
#if defined(PERM_NC_ARKLESS)
#define PERM_KEEPS() (pfs_dur_active())
#else
#define PERM_KEEPS() (pfs_dur_active() || pfs_ark_active())
#endif

void perm_note(UB cause)
{
    UB m = perm_mask();
#if !defined(PERM_NC_MEMWRITE)
    if (!PERM_KEEPS()) return;
#endif
    if (perm_have_last < 0) perm_read_last();
    if (perm_have_last == 1 && m == perm_last) return;
#if !defined(PERM_NC_NO_HIST)
    if (lm_self_append_unit_event(LM_SELF_EV_PERM, (U4)m | ((U4)(cause & 0xF) << 8), 0) != PFS_OK)
        return;                         /* not recorded: try again next time */
#endif
    (void)cause;
    perm_last = m;
    perm_have_last = 1;
}

/* ---- the console -------------------------------------------------------- */

static void (*perm_out)(const char *);

static void perm_dec(U4 v)
{
    char b[12]; INT i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 0);
    perm_out(b + i);
}

static const char *perm_cause_name(UB c)
{
    switch (c) {
    case PERM_CAUSE_BOOT:   return "boot";
    case PERM_CAUSE_STOP:   return "stop";
    case PERM_CAUSE_LEAVE:  return "leave";
    case PERM_CAUSE_NET:    return "net";
    case PERM_CAUSE_REFLEX: return "reflex";
    case PERM_CAUSE_LOOK:   return "look";
    default:                return "unknown";
    }
}

static const char *const perm_who[4] = { "self", "net", "web", "console" };

static void perm_gate_names(UH g, UH closed)
{
    static const char *const nm[8] = {
        "stop", "net", "web", "shield", "libtcc", "PKERNEL_SPROUT=1", "SELFC_ISOLATE=0", "never"
    };
    INT any = 0;
    for (INT b = 0; b < 8; b++) {
        if (!(g & (1u << b))) continue;
        perm_out(any ? "," : " gate ");
        perm_out(nm[b]);
        if (closed & (1u << b)) perm_out("(closed)");
        any = 1;
    }
    if (!any) perm_out(" no gate");
}

static void perm_table(void)
{
    UH c = perm_closed();
    UB m = perm_mask();
    perm_out("[perm] what this node may do now (ROADMAP 2-1, perm-stage.md); "
             "a level is allowed when a path the node, a peer or the web can start is open\r\n");
    for (INT lv = 0; lv < PERM_LEVELS; lv++) {
        perm_out("[perm] L"); perm_dec((U4)lv); perm_out(" ");
        perm_out(perm_name[lv]);
        perm_out((m & (1u << lv)) ? " allow\r\n" : " deny\r\n");
        for (UW i = 0; i < PERM_NPATHS; i++) {
            const PERM_PATH *p = &perm_paths[i];
            if (p->lv != lv) continue;
            perm_out("[perm]     ");
            perm_out((p->gates & c) ? "shut " : "open ");
            perm_out(perm_who[p->who]); perm_out(" ");
            perm_out(p->file); perm_out(":"); perm_dec(p->line);
            perm_out(" "); perm_out(p->sym); perm_out(" - "); perm_out(p->what);
            perm_gate_names(p->gates, c);
            perm_out("\r\n");
        }
    }
    INT k = perm_stage(m);
    if (k < 0) perm_out("[perm] stage none (L0 is not allowed)\r\n");
    else {
        perm_out("[perm] stage L"); perm_dec((U4)k);
        perm_out(" (L0..L"); perm_dec((U4)k); perm_out(" allowed)\r\n");
    }
}

static void perm_hist_cb(U4 seq, U4 uv, void *ctx)
{
    (void)ctx;
    perm_out("[perm]   rec seq "); perm_dec(seq);
    perm_out(" cause "); perm_out(perm_cause_name((UB)((uv >> 8) & 0xF)));
    for (INT lv = 0; lv < PERM_LEVELS; lv++) {
        perm_out(" L"); perm_dec((U4)lv);
        perm_out((uv & (1u << lv)) ? " allow" : " deny");
    }
    perm_out("\r\n");
}

static void perm_history(void)
{
    perm_out("[perm] history of the allowed set in the self lineage (self/lin)\r\n");
    INT n = lm_self_events(LM_SELF_EV_PERM, perm_hist_cb, 0);
    if (n < 0) { perm_out("[perm] history: the self lineage does not verify (nothing read)\r\n"); return; }
    perm_out("[perm] history: "); perm_dec((U4)n); perm_out(" record(s)");
    if (n > 256) perm_out(" (the oldest not listed)");
    if (!pfs_dur_active() && !pfs_ark_active())
        perm_out(" (memory-only p-fs: no history is kept)");
    perm_out("\r\n");
}

static INT perm_word_is(const UB *a, UW n, const char *w)
{
    UW i = 0;
    for (; w[i]; i++) if (i >= n || a[i] != (UB)w[i]) return 0;
    return i == n || a[i] == ' ' || a[i] == '\t';
}

void perm_cmd(const UB *a, UW n, void (*out)(const char *))
{
    perm_out = out;
    while (n && (*a == ' ' || *a == '\t')) { a++; n--; }
    perm_note(PERM_CAUSE_LOOK);         /* what is seen is what is recorded */
    if (n == 0) { perm_table(); return; }
    if (perm_word_is(a, n, "history")) { perm_history(); return; }
    out("usage: perm [history]\r\n");
}

#endif /* _TK_HOSTED_LIBC_ */
