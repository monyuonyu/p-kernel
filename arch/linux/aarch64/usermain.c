/*
 *  arch/linux/aarch64/usermain.c
 *
 *  Initial task for the UMP build. Brings up the AI primitives, the
 *  pub/sub layer, and the Distributed Transformer in single-node
 *  mode, then drops into an interactive shell that the user drives
 *  over the host terminal (termios stdin/stdout).
 *
 *  Distributed-layer task creation (SWIM / Raft / DRPC echo etc.) is
 *  intentionally absent — those need a real NIC, and arch/linux only
 *  stubs that out. Phase B (TUN/TAP or Android NDK with a relay)
 *  re-enables them.
 */

#include "kernel.h"
#include "tk_conform.h"
INT pool_preempt_run(void (*out)(const char *));   /* arch/linux/pool_preempt.c */
INT nosw_run(void (*out)(const char *));           /* arch/linux/pool_preempt.c */
INT fp_preserve_run(void (*out)(const char *));    /* arch/linux/pool_preempt.c */
INT nosw_relay_run(void (*out)(const char *));     /* arch/linux/pool_preempt.c */
INT rx_bounds_run(void (*out)(const char *));      /* rx_bounds_test.c (0-9) */
INT swarm_stop_selftest(void (*out)(const char *)); /* swarm_stop.c (0-14 S2) */
void swarm_stop_cmd(const UB *a, UW n, void (*out)(const char *)); /* S2 stage 2a */
INT swarm_stop_refuses_mind(const UB *a, UW n);     /* S2 stage 2a */
void swarm_stop_restore(void (*out)(const char *)); /* S2 persist */
void swarm_leave_cmd(const UB *a, UW n, void (*out)(const char *)); /* swarm_leave.c (0-14 S1) */
void swarm_join_cmd(void (*out)(const char *));                       /* S1 */
void swarm_leave_origins(void (*out)(const char *));                  /* S1: `pfs origins` */
INT  swarm_leave_is_left(void);                                       /* S1: the leave mark */
void swarm_leave_restore(void (*out)(const char *));                  /* S1: the start-up sweep */
#include <tmonitor.h>
#include "arch_reboot.h"
#include "rtl8139.h"
#include "netstack.h"
#include "drpc.h"
#include "swim.h"
#include "pk_node_row.h"
#include "region.h"
#include "lookup.h"
#include "placement.h"
#include "kdds.h"
#include "moe.h"
#include "spec.h"   /* R3b breathing params */
#include "world.h"
#include "reflex.h"
#include "pmesh.h"
#include "demo_kdds.h"
#include "pfs_block.h"
#include "pfs_repl.h"
#include "pfs_dag.h"
#include "protect.h"
#include "guard.h"
#include "dmn.h"
#include "ga.h"      /* Phase 14: Evolution-layer GA (ga_init/ga_step/ga_test) */
#include "galaxy.h"  /* galaxy v1: the observation window task */
#include "interocept.h" /* interoception: the S_n stress bus (`intero` verb) */
#include "selfc.h"
#ifdef HAVE_LIBTCC
#include "selfc_proc.h"
#endif
#include "genome.h"
#include "self_access.h"   /* self-access R0: the `body` introspection verb */
#include "perm.h"          /* ROADMAP 2-1: `perm`, the allowed levels and their history */
#include "fed_id.h"  /* federation F1: candidate (region_id,local_id) encoding, `fed test` */

IMPORT void sio_send_frame(const UB *buf, INT size);
IMPORT INT  sio_read_line(UB *buf, INT maxlen);

IMPORT void ai_kernel_init(void);
IMPORT void ai_stats_print(void);
IMPORT void kdds_init(void);
IMPORT INT  mt_wide_self_test(void (*emit)(const char *));   /* N2 (c)(3), r3_incontext.c */
IMPORT int  pk_node_ip_self_test(void (*emit)(const char *));   /* N2, drpc.c */
IMPORT INT  pfs_repl_ann_self_test(void (*emit)(const char *));   /* R-KDDSQ stage 2, pfs_repl.c */
IMPORT INT  mq_wide_self_test(void (*emit)(const char *));   /* N2 (c)(3) want, r3_incontext.c */
IMPORT INT  pfs_repl_wide_self_test(void (*emit)(const char *));   /* N2 "まだ" 7, pfs_repl.c */
IMPORT INT  mh_wide_self_test(void (*emit)(const char *));   /* N2 (c)(3) have, r3_incontext.c */
IMPORT INT  mh_queue_self_test(void (*emit)(const char *));   /* X3H, mind/have reads every summary, r3_incontext.c */
IMPORT INT  mt_queue_self_test(void (*emit)(const char *));   /* X3F, mind/teach reads every packet, r3_incontext.c */
IMPORT INT  r3_row_clear_self_test(void (*emit)(const char *)); /* N3 4b, the reuse hook clears r3 rows */
IMPORT INT  protect_row_clear_self_test(void (*emit)(const char *)); /* N3 4b second slice, and protect's holders */
IMPORT INT  protect_row_push_self_test(void (*emit)(const char *));  /* N3 4b seventh slice */
IMPORT INT  pfs_repl_row_clear_self_test(void (*emit)(const char *)); /* N3 4b third slice, and pfs_repl's dedup marks */
IMPORT INT  mq_queue_self_test(void (*emit)(const char *));   /* X3F, mind/want reads every packet, r3_incontext.c */
IMPORT INT  mw_queue_self_test(void (*emit)(const char *));   /* N2MIX-XW, mind/w reads every announce, r3_incontext.c */
IMPORT INT  net_onlink_self_test(void (*emit)(const char *));   /* N2, netstack.c */
IMPORT void kdds_list(void);
IMPORT void dtr_init(void);
IMPORT void dtr_stat(void);
IMPORT void dtr_task(INT stacd, void *exinf);
IMPORT W    dtr_infer(const B input[4]);
IMPORT void dtr_train_cmd(const UB *args, UW len);   /* R3a training  */
IMPORT void dtr_worker_task(INT stacd, void *exinf); /* guarded worker */
IMPORT void dtr_recover_weights(void);               /* guard recover  */
IMPORT void r3_cmd(const UB *args, UW len);           /* R3 in-context  */
IMPORT void r3_handoff_test(void);                    /* LM-4 fast->slow */
IMPORT void r3_stream_test(void);                     /* LM-5 stream     */
#if defined(R3WP_MIGRATE_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT void r3_migrate_forward_test(void);            /* [migrate-forward] */
#endif
#if defined(OTA_GATE_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT void compat_ota_gate_test(void);               /* [signed-ota-gate] */
#endif
#if defined(LMSELF_MIGRATE_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT void lm_self_migrate_forward_test(void);       /* [selflineage-migrate] */
#endif
#if defined(NOFLEETSPLIT_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT INT  swim_nofleetsplit_self_test(void (*)(const char *)); /* [no-fleet-split] */
#endif
#if defined(SWIM_SELFSUSPECT_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT INT  swim_selfsuspect_self_test(void (*)(const char *)); /* [swim-selfsuspect] */
#endif
#if defined(ARKFS_GAP_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT void compat_arkfs_gap_test(void);              /* [arkfs-version-gap] */
#endif
#if defined(GEN_SURVIVE_CERT) && defined(_TK_HOSTED_LIBC_)
IMPORT void gen_survive_test(void);                   /* [generation-survives] */
#endif
IMPORT INT  r3_weights_restore_or_pretrain(void);     /* persistence S2  */
IMPORT void mind_cmd(const UB *args, UW len);         /* LM-6 the mouth  */
IMPORT void mind_net_open(void);                      /* LM-7 reserve topic */
IMPORT void mind_net_task(INT stacd, void *exinf);    /* LM-7 shared mind */
IMPORT void mind_merge_task(INT stacd, void *exinf);  /* LM-10 Path W merge */
IMPORT void student_region_task(INT stacd, void *exinf); /* B5 wire stage 2 */
IMPORT void cradle_net_open(void);                    /* T-fix-b reserve topic */
IMPORT void cradle_net_task(INT stacd, void *exinf);  /* T-fix-b lesson bridge */
IMPORT INT  cradle_teach_emit(const UB *body, UW len);/* T-fix-b teacher emit */
IMPORT int  cradle_teach_self_test(void (*emit)(const char *)); /* [cradle-teach] */
IMPORT void cradle_live_probe(void (*emit)(const char *));      /* [cradle-live] probe */
IMPORT void cradle_live_probe_canon(void (*emit)(const char *)); /* canonical held probe */
IMPORT void cradle_set_enabled(int on);                         /* [cradle-live] arm A */
IMPORT int  cradle_compose_canon(UB *out, int cap, int *probe_off); /* T-fix-c canon */
IMPORT int  cradle_canon_budget(void);                          /* T-fix-c canon budget */
/* [cradle-live] Arm B scramble body length: must be >= CRADLE's live threshold
 * (4*CRADLE_SEQLEN=128) so the ring goes live, and matches the cure-lesson size
 * the harness emits via `cradle emit-canon` (CT_CERT_BUDGET=1280) so the scrambled
 * control is the SAME #bytes / #updates — only the SEQUENCE differs. */
#define CL_SCRAMBLE_LEN  1280
/* T-fix-c: the canonical CURE lesson emit buffer. file-static (.bss), NEVER a
 * stack local (the hosted-relay stack-overflow lesson). CT_LESSON_MAX (4096,
 * dtr.h) bounds the wire body; the canonical lesson is CT_CERT_BUDGET=1280. */
#define CL_CANON_MAX  4096
IMPORT void lm_test(void);                            /* living-mind DMN */
/* arch/common/llm/llm_shell.c — the real SmolLM2 inference engine bridge.
 * Loads the GGUF (env PKERNEL_LLM_GGUF, default /tmp/smollm2-135m.gguf),
 * tokenizes the prompt, runs the self-built forward + sampler, prints text.
 * Built with the REAL system libc (host/Android tier); the kernel side only
 * NUL-terminates the arg tail and passes a plain line-printer. The bridge
 * parses the sampler flags (temp<=0 => greedy; >0 => sampled). */
IMPORT int  llm_shell_cmd(const char *args, void (*emit)(const char *));
/* CT-2 (conversational-teaching.md §7): same engine, but returns ONLY the
 * generated continuation text (greedy) into a caller buffer instead of
 * printing a transcript — the seam `cradle emit-live` uses to feed a real
 * generated lesson into cradle_teach_emit(). Strong def only (llm_shell.c);
 * NO weak stub — every target that compiles this usermain.c (hosted x86_64/
 * aarch64, Android) also links llm_shell.c (LLM_TEACHER_SRC), so a weak
 * no-op would be permanently dead code. Bare metal (arch/x86/usermain.c)
 * never references this symbol at all. */
IMPORT int  llm_generate_text(const char *prompt, int max_gen, char *out, int out_cap);
/* arch/common/llm/student_shell.c — the RESIDENT, PERSISTED Cradle baby
 * (NS-1). student_boot_restore() restores-or-inits the in-kernel student at
 * boot (no-op without PKERNEL_PFS_DIR); student_shell_cmd() runs one bounded
 * distillation round from a small teacher fixture, prints held-out loss
 * before/after, and saves the baby durably (it survives a reboot). Host tier;
 * the kernel side passes a plain line-printer. */
IMPORT int  student_boot_restore(void (*emit)(const char *));
IMPORT int  student_shell_cmd(const char *args, void (*emit)(const char *));
IMPORT void lm_self_test(void);                       /* living-mind Self */
IMPORT void sign_self_test(void);                      /* signing.md sign suite */
IMPORT void sign_key_show(void);                       /* N2c: `sign key`        */
IMPORT void tcb_churn(W cycles, W concurrency);        /* KILL-CHURN-CRASH repro */
IMPORT void tcb_churn_pri(W cycles, W concurrency, W vpri);
static void print_dec_s(W v);   /* fwd: used by cmd_net for multi-digit node id */
IMPORT void degrade_init(void);
IMPORT void degrade_stat(void);
IMPORT INT  capacity_self_test(void);   /* capacity(N) cert (regions.md §3.2) */
IMPORT void dkva_init(void);
IMPORT void dkva_task(INT stacd, void *exinf);
IMPORT void dkva_set_resp_global(INT on);   /* [fed-2cluster][live] R0.1 responder-side falsifier */
IMPORT void dkva_cmd(const UB *args, UW len);
IMPORT void ss6live_cmd(const char *args, void (*emit)(const char *));      /* SS-6 LIVE cert */
IMPORT void ss6live_responder_init(INT stacd, void *exinf);                  /* SS-6 LIVE responder task body */
IMPORT void ss6_live_set_enabled(int on);                                    /* SS-6 LIVE opt-in toggle */
IMPORT void snf_install(void);                                               /* N-2c supernode forwarding: bind SNF_PORT */
IMPORT void supernode_forward_self_test(void (*print)(const char *));        /* N-2c forwarding-plane cert */
IMPORT void nat_punch_self_test(void (*print)(const char *));                /* N-3 NAT hole-punch cert    */
IMPORT void snf_cmd(const UB *args, UW len, void (*print)(const char *));     /* N-2c live driver (snf send/sink/recv/stat) */
#ifdef SEED_BOOTSTRAP_CERT
IMPORT void seed_bootstrap_self_test(void (*print)(const char *));            /* N-4 seed-bootstrap cert (pure selection + degrade) */
#endif

extern char *getenv(const char *);

/* Receive-side relay authenticity counters (defined in net_relay.c):
 *   ok     = authenticated + fresh frames delivered to the stack
 *   badmac = inbound frames dropped for failing HMAC verification (G4)
 *   replay = inbound frames dropped as nonce replays (wave-11 window) */
IMPORT void net_relay_stats(unsigned long *ok, unsigned long *badmac,
                            unsigned long *replay);

/* connect-anywhere SLICE 1: the UNCONDITIONAL relay keepalive (net_relay.c).
 * A dedicated hosted task beats this regardless of peer discovery or cluster
 * admission so the NAT/AP return mapping stays open. Depends only on the
 * sock_fd + cur_relay set in net_relay_init. */
IMPORT void net_relay_heartbeat(void);
#ifdef HEARTBEAT_CERT
IMPORT void net_relay_heartbeat_self_test(void (*print)(const char *));   /* SLICE 1 cert */
#endif

/* connect-anywhere SLICE 4: the periodic relay-transport re-eval + hysteresis
 * (net_dispatch.c). Folded into the heartbeat task; a no-op unless the auto
 * selector is currently on relay-tcp. */
IMPORT void net_xport_reeval(void);
#ifdef AUTOXPORT_CERT
IMPORT void net_xport_select_self_test(void (*print)(const char *));   /* SLICE 4 cert */
#endif

/* N-2d measured-capability supernode auto-promotion (supernode-autopromote.md).
 * The evaluator runs at the 5 s heartbeat cadence and AUTO-SETS the self's
 * supernode capability bit from measured fitness (reachable / public-or-cone /
 * stable). Hosted-only; the election + gossip + forwarding are unchanged. */
IMPORT void sap_evaluate(void);
#ifdef SAP_CERT
IMPORT void sap_self_test(void (*print)(const char *));   /* N-2d in-proc cert */
#endif

static void print(const char *s)
{
    sio_send_frame((const UB *)s, (INT)__builtin_strlen(s));
}

/* Case-sensitive prefix match: true if `a` starts with `b` and `b`
 * is a complete token (followed by '\0' / space / end-of-line). */
static int starts_with(const UB *a, INT alen, const char *b)
{
    INT i = 0;
    for (; b[i] != '\0'; i++) {
        if (i >= alen) return 0;
        if (a[i] != (UB)b[i]) return 0;
    }
    return 1;
}

static void cmd_help(void)
{
    print("commands:\r\n");
    print("  help   - this list\r\n");
    print("  ai     - AI primitive statistics (inferences, jobs, FL rounds)\r\n");
    print("  dtr    - Distributed Transformer status\r\n");
    print("  dtr eval  - accuracy + cross-entropy on the labelled dataset\r\n");
    print("  dtr train [epochs] - REAL training: SGD + analytic backprop\r\n");
    print("  dtr save  - trained weights -> versioned p-fs object dtr/weights\r\n");
    print("  dtr load  - load weights from p-fs (works on replicas too)\r\n");
    print("  dtr grad  - verify analytic gradient vs finite differences\r\n");
    print("  dtr remember - store engrams (memory the forward pass reads) in p-fs\r\n");
    print("  dtr ret [on|off|reload] - retrieval blend: forward votes with p-fs engrams\r\n");
    print("  dtr crash - fault-inject the guarded worker (NULL write); guard recovers\r\n");
    print("  guard  - guarded-task table (fault isolation + auto-respawn)\r\n");
    print("  infer [a b c d] - run a Transformer inference on 4 int8 sensors\r\n");
    print("  moe [a b c d] - route to best expert (locality MoE); `moe test` = §7/§8 property tests\r\n");
    print("  breathe - R3b: expert specialization; join smarter / leave graceful (numbers)\r\n");
    print("  dkva [infer [a b c d]] - distributed KV attention from THIS node\r\n");
    print("  ss6live [single|live]  - SS-6 LIVE cross-node expert firing cert\r\n");
    print("  organ [serve A B|gen N ids|stop] - a public model's layers shared between nodes\r\n");
    print("  llm <prompt> - real SmolLM2-135M text gen INSIDE the kernel (greedy)\r\n");
    print("  llm -t 0.8 [-k 40 -p 0.95 -r 1.1 -s 42 -n 32] <prompt> - sampled gen\r\n");
    print("  dist   - distributed degrade level (SOLO/REDUCED/FULL)\r\n");
    print("  kdds   - K-DDS topic table\r\n");
    print("  kdemo  - cross-arch K-DDS heartbeat demo (pub+sub on demo/heartbeat)\r\n");
    print("  pfs    - p-fs block store self-test (dedup)\r\n");
    print("  pfs put <text> - store <text> as a block; replicates to region peers\r\n");
    print("  pfs ls - list stored blocks (id prefix / len / origin)\r\n");
    print("  pfs save <name> <text> - new VERSION of <name> (old ones survive)\r\n");
    print("  pfs log <name> - version history (walk the prev chain)\r\n");
    print("  pfs cat <name> [@<seq>] - head (or version <seq>) content\r\n");
    print("  selfc demo - compile C INSIDE the running kernel (libtcc) + run it\r\n");
    print("  selfc save <name> - save the demo C source as p-fs object <name>\r\n");
    print("  selfc run <name> - compile+run C source from p-fs object <name>\r\n");
    print("  selfc ls - list units compiled this boot\r\n");
    print("  genome - cell DNA status (role / manifest)\r\n");
    print("  genome publish <role> - this cell's DNA (weights+code) -> p-fs manifest\r\n");
    print("  genome sprout - empty plate germinates from the swarm's manifest\r\n");
    print("  net    - bring up the AF_UNIX virtual NIC and DRPC stack\r\n");
    print("  world  - whole-network situational map (alias: map), from gossip, no central\r\n");
    print("  body   - self-access R0: READ-ONLY introspection (tasks/files/devices/stats); logs to self/lin\r\n");
    print("  perm   - ROADMAP 2-1: what this node may do now (L0 observe .. L7 os); `perm history` from self/lin\r\n");
    print("  reflex [on|off|table|stat] - §8 reflex layer: inference -> local defence\r\n");
    print("  protect <text>|ls|on|off|test - §2/G28 protected unit: ground threat in under-replication; actuator evacuates it\r\n");
    print("  hrw    - lookup L0 HRW responsible(k,r) self-test (deterministic, cross-ABI)\r\n");
    print("  place  - SS-5 deterministic expert placement map self-test (NOCENTRAL)\r\n");
    print("  rx     - RX/TX frame counters\r\n");
    print("  ver    - build identity\r\n");
    print("  exit   - terminate the UMP process\r\n");
    print("  (any other text is echoed back)\r\n");
}

/* N5 (research/n5-entry.md §3): the node-side send/receive counters of
 * net_dispatch.c. One [net-io] line (totals), then one [net-io-t] line per
 * topic (UDP destination port; port=0 is everything else). */
extern int net_io_row(int k, unsigned *port, unsigned long long c[4]);
static void nio_print(void)
{
    static const char *const nm[4] = { " txf=", " txb=", " rxf=", " rxb=" };
    unsigned long long c[4];
    unsigned port;
    int k;
    for (k = -1; net_io_row(k, &port, c); k++) {
        char b[160]; int i = 0, j, t;
        const char *h = (k < 0) ? "[net-io]" : "[net-io-t] port=";
        while (*h) b[i++] = *h++;
        if (k >= 0) {
            char d[12]; unsigned p = port; t = 0;
            do { d[t++] = (char)('0' + p % 10); p /= 10; } while (p);
            while (t) b[i++] = d[--t];
        }
        for (j = 0; j < 4; j++) {
            char d[24]; unsigned long long v = c[j]; const char *s = nm[j];
            while (*s) b[i++] = *s++;
            t = 0;
            do { d[t++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v);
            while (t) b[i++] = d[--t];
        }
        b[i++] = '\r'; b[i++] = '\n';
        sio_send_frame((const UB *)b, i);
    }
}

static void cmd_rx(void)
{
    char buf[80]; INT i = 0;
    #define APPEND(s) do { const char *p = s; while (*p) buf[i++] = *p++; } while (0)
    #define APPEND_DEC(v) do { UW vv = (v); if (vv == 0) buf[i++] = '0'; \
        else { char tmp[12]; INT t = 0; while (vv > 0) { tmp[t++] = '0' + (vv % 10); vv /= 10; } \
        while (t > 0) buf[i++] = tmp[--t]; } } while (0)
    APPEND("[rx] frames="); APPEND_DEC(rtl_rx_count);
    APPEND("  tx="); APPEND_DEC(rtl_tx_count);
    APPEND("  initialized="); APPEND_DEC((UW)rtl_initialized);
    buf[i++] = '\r'; buf[i++] = '\n';
    sio_send_frame((const UB *)buf, i);

    /* Relay-transport authenticity counters (only meaningful when running
     * over the relay backend; all zero otherwise). */
    {
        unsigned long ok = 0, badmac = 0, replay = 0;
        net_relay_stats(&ok, &badmac, &replay);
        i = 0;
        APPEND("[rx-relay] ok="); APPEND_DEC((UW)ok);
        APPEND("  badmac="); APPEND_DEC((UW)badmac);
        APPEND("  replay="); APPEND_DEC((UW)replay);
        buf[i++] = '\r'; buf[i++] = '\n';
        sio_send_frame((const UB *)buf, i);
    }
    #undef APPEND
    #undef APPEND_DEC
    nio_print();
}

static void cmd_ver(void)
{
    print("p-kernel UMP — User-Mode p-kernel\r\n");
    print("  host arch    : aarch64-linux\r\n");
    print("  T-Kernel core: microT-Kernel 3.00 + p-kernel layers\r\n");
    print("  context-switch: raw asm (cooperative)\r\n");
    print("  IRQ source   : SIGALRM @ 100 Hz\r\n");
}

static ID create_sem(INT isemcnt, INT maxsem)
{
    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                  .isemcnt = isemcnt, .maxsem = maxsem };
    return tk_cre_sem(&cs);
}

static ID create_task(FP fn, INT pri, INT stksz)
{
    T_CTSK ct = { .exinf = NULL, .tskatr = TA_HLNG | TA_RNG0,
                  .task = fn, .itskpri = pri, .stksz = stksz };
    ID id = tk_cre_tsk(&ct);
    if (id >= E_OK) tk_sta_tsk(id, 0);
    return id;
}

/* connect-anywhere SLICE 1: a tiny dedicated task that beats the relay
 * keepalive on its OWN cadence, decoupled from net_task's recv-poll loop and
 * from cluster admission. net_relay_heartbeat() self-gates to one keepalive
 * per KEEPALIVE_SEC (15 s in net_relay.c), so we poll on a tighter 5 s cadence
 * — well under both KEEPALIVE_SEC and the ~30 s NAT/AP mapping lifetime — so
 * scheduler jitter can never stretch a real gap past the window. A solo node
 * with no relay configured is a clean no-op (the udp_send_to guard). */
EXPORT void net_heartbeat_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    for (;;) {
        net_relay_heartbeat();
        /* connect-anywhere SLICE 4: re-evaluate the relay transport. A no-op
         * unless the auto selector is currently on relay-tcp; it self-gates to
         * RE_EVAL_PERIOD_S internally, so beating it at the 5 s heartbeat
         * cadence is cheap. */
        net_xport_reeval();
        /* N-2d: measured-capability supernode auto-promotion. Sets the self's
         * super_capable bit from measured fitness (60 s/30 s dwell, so beating
         * it at 5 s is the intended cadence). A solo / relay-less / forced node
         * is a clean no-op. */
        sap_evaluate();
        tk_dly_tsk(5000);
    }
}

static INT net_up = 0;

/* env を符号なし10進としてパース。未設定/空なら dflt。 */
static UW env_uint(const char *name, UW dflt)
{
    const char *v = getenv(name);
    if (!v || !*v) return dflt;
    UW r = 0;
    for (const char *p = v; *p >= '0' && *p <= '9'; p++)
        r = r * 10 + (UW)(*p - '0');
    return r;
}

static void cmd_net(void)
{
    /* 0-14 S1: a node that left the swarm stays off the net until `join` */
    if (swarm_leave_is_left()) {
        print("[leave] left: this node left the swarm (`join`, then restart, to come back)\r\n");
        return;
    }
    if (net_up) {
        print("[net] already up\r\n");
        return;
    }

    ID rx_sem = create_sem(0, 64);
    if (rx_sem < E_OK) {
        print("[net] sem create failed\r\n");
        return;
    }

    if (rtl8139_init(rx_sem) != E_OK) {
        print("[net] rtl8139_init failed (PKERNEL_NODE_ID issue?)\r\n");
        return;
    }

    UB mac[6];
    rtl8139_get_mac(mac);
    print("[net] node MAC = 52:54:00:00:00:0");
    {
        char d[2] = { (char)('0' + mac[5]), '\0' };
        print(d);
    }
    print("\r\n");

    /* Init the IP/UDP/ARP stack so it knows our identity.
     * node id = mac[5] (1..DNODE_MAX); internal index nid = mac[5]-1 must be
     * < DNODE_MAX. The cap tracks DNODE_MAX (was hard-wired to 8 before the
     * 8->32 scale-up — that bound, not any kdds resource limit, was what
     * stranded nodes 9+ in single-node mode at runtime). */
    if (mac[3] == 0 && mac[4] == 0 && mac[5] >= 1 && mac[5] <= DNODE_MAX) {
        pk_node_t nid = (UB)(mac[5] - 1);
        UW  nip = ((UW)mac[5] << 24) | 0x0000010AUL;   /* 10.1.0.N */
        drpc_init(nid, nip);
        print("[net] DRPC initialised (10.1.0.");
        print_dec_s((W)mac[5]);
        print(")\r\n");
    } else if (mac[3] == 0 && mac[4] != 0) {
        /* N2b: a wide id. drpc runs as itself (drpc_my_node = the wide id);
         * a table sized DNODE_MAX gives it no row (pk_node_row.h), and its v1
         * fields say "not a node" (pk_node_v1). Peers: SWIM's membership
         * knows wide ids, the other parts know only the narrow ones yet. */
        pk_node_t nid = (pk_node_t)((((UW)mac[4] << 8) | mac[5]) - 1);
        swim_wide_self(nid, pk_node_ip(nid));
        drpc_init(nid, pk_node_ip(nid));
        print("[net] wide node "); print_dec_s((W)nid + 1);
        print(": drpc as itself, wide peers in SWIM only\r\n");
    } else if (mac[3] == 0 && mac[4] == 0 && mac[5] > DNODE_MAX) {
        /* G7: a valid relay-wire node id (1..255) that exceeds the cluster
         * cap. This node joins the relay transport but its index nid=mac[5]-1
         * would overflow dnode_table[DNODE_MAX], so drpc/pmesh/kdds can't see
         * it. Say so loudly — this is the silent single-node dropout the audit
         * flagged (net_relay_init already warns on the transport side). */
        print("[net] node id ");
        print_dec_s((W)mac[5]);
        print(" > DNODE_MAX(");
        print_dec_s((W)DNODE_MAX);
        print("): joins relay transport but NOT the cluster logic; "
              "single-node mode only\r\n");
    } else {
        print("[net] no cluster MAC; single-node mode only\r\n");
    }

    netstack_start();
    create_task((FP)net_task, 3, 4096);

    /* connect-anywhere SLICE 1: start the unconditional relay heartbeat task.
     * It fires regardless of peer discovery or cluster admission so the NAT/AP
     * return mapping stays open and an inbound admission grant can arrive. */
    create_task((FP)net_heartbeat_task, 5, 4096);

    /* Bring up SWIM so the two nodes actively discover each other via
     * periodic gossip — without it the only traffic would be the
     * one-shot ARP at netstack_start, which is one-way until someone
     * happens to send a reply. */
    swim_init();
    create_task((FP)swim_task, 6, 4096);
    print("[net] SWIM gossip task started\r\n");

    /* RTT シミュレーション (テスト用): PKERNEL_RTT_ZONE_SIZE>0 で
     * ノードを zone = id/size に分割し、異 zone へ合成 RTT を上乗せして
     * localhost でも複数 region が形成されるようにする (region 検証用)。 */
    {
        UW zs = env_uint("PKERNEL_RTT_ZONE_SIZE", 0);
        if (zs > 0) {
            swim_set_sim_zone((UB)zs, env_uint("PKERNEL_RTT_ZONE_PENALTY", 200));
            print("[net] RTT sim zones enabled (region partitioning test)\r\n");
        }
    }
    /* Test-only region τ (region.h, CI-F): PKERNEL_REGION_TAU_MS>0 widens the
     * region RTT threshold for multi-node certs on a loaded runner. */
    {
        UW tau = env_uint("PKERNEL_REGION_TAU_MS", 0);
        if (tau > 0) {
            region_set_tau_ms(tau);
            print("[net] region tau="); print_dec_s((W)region_tau_ms());
            print("ms (env PKERNEL_REGION_TAU_MS, test only)\r\n");
        }
    }

    /* pmesh_init() already ran at boot (before kdds_init() so its
     * pmesh_socks[] zero-clear didn't wipe K-DDS's bind). Here we just
     * spawn the housekeeping task that periodically beacons routes
     * across the mesh — needs drpc_my_node to be set first. */
    create_task((FP)pmesh_task, 7, 2048);
    print("[net] pmesh routing task started\r\n");

    /* Distributed Transformer worker. Needs drpc_my_node set (done by
     * drpc_init above) so it can pick its role: node 0 (even id) drives
     * inference from the shell, node 1 (odd id) answers as the K-DDS
     * worker. Once SWIM sees a peer, degrade flips SOLO -> REDUCED and
     * `infer` runs tensor-parallel across the mesh. */
    create_task((FP)dtr_task, 6, 4096);
    print("[net] dtr distributed-inference worker started\r\n");

    /* DKVA responder — every node answers distributed-KV-attention queries
     * over its local cache. With 3+ nodes degrade goes FULL and dtr_infer's
     * DKVA path broadcasts Q, aggregating partial attention from the mesh. */
    create_task((FP)dkva_task, 7, 4096);
    print("[net] dkva attention responder started\r\n");

    /* SS-6 LIVE remote-expert transport (wave-ss6-live): build the
     * deterministic cert model + bind SS6L_PORT so this node serves remote
     * experts from boot (responder role). The hook fail-closes unless
     * PKERNEL_REMOTE_EXPERTS=1, so a default node is byte-unchanged. drpc/
     * region are up by here, so st_expert_owner placement is live. */
    ss6_live_set_enabled((int)env_uint("PKERNEL_REMOTE_EXPERTS", 0));
    /* spawn the SS-6-live responder on a BIG stack (model build + st_forward
     * need real stack; NOT the deep init stack — student_birth_warmup hazard). */
    create_task((FP)ss6live_responder_init, 7, 262144);
    print("[net] ss6-live remote-expert responder task started\r\n");

    /* N-2c supernode packet forwarding (p2p-overlay.md): bind SNF_PORT so this
     * node can act as the elected supernode (re-forward SNF_FWD -> SNF_DELIVER)
     * AND as a destination. drpc/region are up by here. No env opt-in needed —
     * binding is harmless; a node only routes THROUGH a supernode when
     * region_supernode() elects a capable peer (PKERNEL_SUPERNODE on it), else
     * the sender degrades DIRECT (today's central-relay path). */
    snf_install();
    print("[net] supernode-forward port bound (N-2c)\r\n");

    /* MoE score gossip — broadcasts this node's per-class accuracy and
     * collects peers'. `moe` then routes a query to the best expert by
     * locality-aware utility (accuracy minus RTT penalty, regions R1). */
    create_task((FP)moe_task, 7, 4096);
    print("[net] moe score-gossip task started\r\n");

    /* World map — each node beacons a compact self-descriptor on its own
     * per-source topic "world/beacon/<id>" and assembles its own whole-
     * network view from received beacons. No central collector: the same
     * symmetric task runs on every node, so killing any node never
     * destroys the map (see world.h NO-CENTRAL invariant). */
    /* Test hook (G12 demo): PKERNEL_WORLD_BEACON_HOLD_MS>0 suppresses this
     * node's self-beacon for the first N ms, holding world-gossip intentionally
     * unconverged so samples/21_honest_degraded can prove degraded(k/n) honesty
     * does not depend on gossip freshness. Default 0 = no change in production. */
    {
        UW hold = env_uint("PKERNEL_WORLD_BEACON_HOLD_MS", 0);
        if (hold > 0) {
            world_set_beacon_hold(hold);
            print("[net] world beacon hold enabled (G12 honesty test)\r\n");
        }
    }
    create_task((FP)world_task, 7, 4096);
    print("[net] world situational-awareness beacon task started\r\n");

    /* Reflex layer (wave 9 配線②) — wires inference completion to local
     * immediate-defence actions (§8). Same symmetric task on every node:
     * it polls peers' "reflex/alarm/<id>" topics and reacts with an
     * attenuated reflex of its own. No central commander (alarms are
     * information, not orders). */
    create_task((FP)reflex_task, 7, 4096);
    print("[net] reflex (thought->action) task started\r\n");

    /* p-fs P1 replication — polls the region-scoped announce/want/sync
     * topics so a block put on any region peer is pulled in here too.
     * Same symmetric task on every node: no master copy. */
    create_task((FP)pfs_repl_task, 7, 4096);
    print("[net] pfs block replication task started\r\n");

    /* LM-7 (living-mind.md Part VIII) — the shared mind. Polls the region-
     * scoped "mind/teach" topic; a fact taught on any region peer enters
     * THIS node's queue through r3_fact_learn and THIS node's DMN
     * consolidates it. Symmetric on every node (no teacher of record). */
    /* 16K stack: the arrival path runs the FULL R3 substrate (m_boot's
     * s_pretrain + r3_fact_learn's frozen reads), the same deep call chain
     * the DMN task uses an 8K stack for — give margin (the 4K net-task
     * default overflows it; the hosted-relay stack-overflow lesson). */
    create_task((FP)mind_net_task, 7, 16384);
    print("[net] mind shared-teach (LM-7) task started\r\n");

    /* Thread T (T-fix-b) — the lesson BRIDGE. Polls the region-scoped
     * "cradle/teach" topic; a TEXT lesson a teacher-capable node (SWIM bit 1,
     * T-fix-a) emits is pulled here and fed into the resident baby's lesson
     * ring -> the DMN sleep distills it WEIGHT-RESIDENT. Symmetric on every
     * node; NO-OP-safe (no baby / no teacher -> falls back to the fixture). */
    create_task((FP)cradle_net_task, 7, 8192);
    print("[net] cradle lesson-bridge (T-fix-b) task started\r\n");

    /* LM-10 (living-mind.md Part XI) — Path W: the one mind. The fleet-DMN
     * slow-band weight-merge pulse ("collective sleep"): each node publishes
     * its rw[] (84 KB, 22 chunks) and gl_merge()s the region into ONE shared
     * weight-state. Symmetric, no aggregator, region-scoped. 16K stack: the
     * fold path holds the 84 KB transfer buffers in .bss (file-static, NOT on
     * the task stack — the hosted-relay stack lesson) but still runs the R3
     * publish/fetch + gl_merge call chain. */
    create_task((FP)mind_merge_task, 7, 16384);
    print("[net] mind one-mind weight-merge (LM-10 Path W) task started\r\n");

    /* B5 wire stage 2 (research/b5-wire2.md §2 2): the resident student's
     * periodic round with its region. Opt-in (PKERNEL_B5_ROUND_S, seconds);
     * unset, the task returns at once. Low priority and a big stack, as the
     * DMN task (st_round_adopt runs the forward). */
    create_task((FP)student_region_task, 13, 262144);

    /* p-fs P2 ref gossip — beacons this node's name->head-manifest refs
     * on the region topic and merges peers' (LWW by version seq). Same
     * symmetric task everywhere: refs are gossip, not a registry. */
    /* 8K stack (was 4K): a CROSS-NODE ref adoption (e.g. a peer's self/prov
     * replicated in by P1 — LM-7 is the first slice to exercise it) walks
     * merge_entry -> ref_set -> refs_persist -> pfs_dur_write, whose 2x1KB
     * path[] locals overflowed the 4K stack (garbage-PC crash, the hosted-
     * relay stack lesson). 8K matches the DMN task's depth budget. */
    create_task((FP)pfs_dag_task, 7, 8192);
    print("[net] pfs ref (version DAG) gossip task started\r\n");


    /* G28 — protected-object actuator. While a declared unit is under-
     * replicated it re-announces it to drive replication into neighbours'
     * durable store; the grounded threat falls as replicas reach R.
     * Symmetric on every node (no central commander). */
    /* control hook: PKERNEL_PROTECT_OFF=1 disables the actuator. */
    if (env_uint("PKERNEL_PROTECT_OFF", 0)) protect_set_enabled(0);
    create_task((FP)protect_task, 7, 4096);
    print("[net] protect actuator task started\r\n");

    print("[net] up. Run a second ./p-kernel with PKERNEL_NODE_ID=2 to mesh.\r\n");
    net_up = 1;
    perm_set_net(1);     /* 2-1: the net paths can open */
}

/* Print a signed decimal over the sio frame channel. */
static void print_dec_s(W v)
{
    UW uv;
    if (v < 0) { print("-"); uv = (UW)(-v); } else uv = (UW)v;
    if (uv == 0) { print("0"); return; }
    char tmp[12]; INT t = 0;
    while (uv > 0) { tmp[t++] = (char)('0' + (uv % 10)); uv /= 10; }
    char out[13]; INT i = 0;
    while (t > 0) out[i++] = tmp[--t];
    out[i] = '\0';
    print(out);
}

/* Parse one signed decimal from [*pp, end); advance *pp past it.
 * Returns 1 if a number was consumed, 0 otherwise. */
static int parse_int(const UB **pp, const UB *end, INT *out)
{
    const UB *p = *pp;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    if (p >= end) return 0;
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    if (p >= end || *p < '0' || *p > '9') return 0;
    INT v = 0;
    while (p < end && *p >= '0' && *p <= '9') { v = v * 10 + (INT)(*p - '0'); p++; }
    *out = neg ? -v : v;
    *pp  = p;
    return 1;
}

/* `infer [a b c d]` — run a Transformer inference on 4 int8 sensor
 * values. With no peers this is local (SOLO); once a second node has
 * meshed in, dtr_infer transparently distributes it (REDUCED/FULL).
 * The detailed scores are printed by dtr_infer itself. */
static void cmd_infer(const UB *line, INT n)
{
    const UB *p   = line;
    const UB *end = line + n;
    while (p < end && *p != ' ' && *p != '\t') p++;   /* skip the verb */

    B input[4] = { 40, 80, 30, 10 };   /* default demo sensor vector */
    for (INT i = 0; i < 4; i++) {
        INT v;
        if (!parse_int(&p, end, &v)) break;
        if (v >  127) v =  127;
        if (v < -128) v = -128;
        input[i] = (B)v;
    }

    print("[infer] sensors = [");
    for (INT i = 0; i < 4; i++) { if (i) print(" "); print_dec_s(input[i]); }
    print("]\r\n");

    W cls = dtr_infer(input);
    if (cls < 0) {
        print("[infer] no result (timeout or busy)\r\n");
    } else {
        static const char *cn[] = { "normal", "alert", "critical" };
        print("[infer] => class "); print_dec_s(cls);
        print(" ("); print(cn[cls < 3 ? cls : 0]); print(")\r\n");
    }
}

/* `moe [a b c d]` — route a query to the best expert node via locality-aware
 * MoE gating (accuracy minus RTT penalty, regions R1). moe_infer logs each
 * candidate's utility and the chosen expert.
 * `moe test` — run the §7/§8 property self-tests (I7/I8/D0/§5). */
static void cmd_moe(const UB *line, INT n)
{
    const UB *p   = line;
    const UB *end = line + n;
    while (p < end && *p != ' ' && *p != '\t') p++;   /* skip the verb */
    while (p < end && (*p == ' ' || *p == '\t')) p++; /* skip spaces      */

    /* `moe test` — NO-CENTRAL gating / two-layer low-pass / oscillation /
     * simultaneous-event property tests. CI greps the [moe-*] PASS lines. */
    if (p < end && starts_with(p, (INT)(end - p), "test")) {
        moe_self_test();
        return;
    }

    B in[4] = { 40, 80, 30, 10 };
    for (INT i = 0; i < 4; i++) {
        INT v;
        if (!parse_int(&p, end, &v)) break;
        if (v >  127) v =  127;
        if (v < -128) v = -128;
        in[i] = (B)v;
    }
    UB cls = moe_infer(in[0], in[1], in[2], in[3]);
    print("[moe] => class "); print_dec_s((W)cls); print("\r\n");
}

/* `pfs` family — p-fs block store + P1 replication:
 *   pfs            -> P0 self-test (dedup / round-trip / miss)
 *   pfs put <text> -> store <text>; new blocks announce to region peers
 *   pfs ls         -> list blocks (id prefix / len / origin)
 *   pfs save/log/cat -> P2 version DAG (pfs_dag_cmd) */
static void cmd_pfs(const UB *line, INT n)
{
    const UB *p   = line + 3;          /* skip "pfs" */
    const UB *end = line + n;
    while (p < end && (*p == ' ' || *p == '\t')) p++;

    if (p < end && (starts_with(p, (INT)(end - p), "save") ||
                    starts_with(p, (INT)(end - p), "log")  ||
                    starts_with(p, (INT)(end - p), "cat"))) {
        /* P2 version-DAG verbs — parsed + printed by pfs_dag.c */
        pfs_dag_cmd(p, (UW)(end - p));
    } else if (p < end && starts_with(p, (INT)(end - p), "put")) {
        p += 3;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p >= end) {
            print("usage: pfs put <text>\r\n");
            return;
        }
        pfs_repl_put_cmd(p, (UW)(end - p));
    } else if (p < end && starts_with(p, (INT)(end - p), "get")) {
        /* `pfs get <text>` — recompute the block-id = sha256(text) and fetch
         * via pfs_get. After a remount the P0 table is empty, so this
         * exercises the durable backend's fall-through (ARK / flat). */
        p += 3;
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        if (p >= end) {
            print("usage: pfs get <text>\r\n");
            return;
        }
        {
            U1 gid[PFS_ID_LEN];
            pfs_id_compute(p, (UW)(end - p), gid);
            static UB gbuf[PFS_BLOCK_MAX + 1];
            INT gr = pfs_get(gid, gbuf, (UW)PFS_BLOCK_MAX);
            if (gr < 0) {
                print("[pfs] get: NOT FOUND\r\n");
            } else {
                UW gl = (UW)gr;
                if (gl > PFS_BLOCK_MAX) gl = PFS_BLOCK_MAX;
                gbuf[gl] = '\0';
                print("[pfs] get: ");
                print((const char *)gbuf);
                print("\r\n");
            }
        }
    } else if (p < end && starts_with(p, (INT)(end - p), "durtest")) {
        /* DUR-SWALLOW cert: a failed durable write must be reported non-OK and
         * the sole copy must survive eviction. Meaningful only with a durable
         * backend active (PKERNEL_PFS_DIR / ARK). */
        pfs_durswallow_self_test(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "dagtest")) {
        /* DUR-REFTAB cert: a torn-but-same-length refs.tab must be REJECTED at
         * load (CRC), a clean refs.tab must round-trip. */
        pfs_dag_self_test(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "droptest")) {
        /* PFS-FULL-SILENT-DROP cert: a full table refuses AND counts it;
         * pfs_drop frees the slot. Memory-only (no PKERNEL_PFS_DIR). */
        pfs_drop_self_test(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "flattest")) {
        /* PFS-FLAT-FULL cert: with PKERNEL_PFS_DIR a full table evicts, the
         * evicted blocks read back from their files, a drop removes them. */
        pfs_flatfull_self_test(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "orgtest")) {
        /* PFS-ORIGIN-SELF-ON-SEND (O4): the origin a block is sent with */
        pfs_repl_origin_self_test(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "origins")) {
        /* 0-14 S1: who the stored blocks came from (swarm-leave.md) */
        swarm_leave_origins(print);
    } else if (p < end && starts_with(p, (INT)(end - p), "ls")) {
        pfs_repl_ls();
    } else {
        pfs_self_test(print);
    }
}

/* `rgnpub` — regions R0 demo: publish to a GLOBAL topic and a REGION-scoped
 * topic and report each pub's fanout (peers actually sent to). In a
 * partitioned cluster the region pub reaches only same-region peers. */
static void cmd_rgnpub(void)
{
    static W hg = -1, hr = -1;
    if (hg < 0) hg = kdds_open("demo/global", KDDS_QOS_BEST_EFFORT);
    if (hr < 0) hr = kdds_open_scoped("demo/region", KDDS_QOS_BEST_EFFORT,
                                      KDDS_SCOPE_REGION);
    UB payload = 0x42;
    kdds_pub(hg, &payload, 1);
    print("[rgnpub] global fanout = "); print_dec_s((W)kdds_pub_fanout());
    print(" peers\r\n");
    kdds_pub(hr, &payload, 1);
    print("[rgnpub] region fanout = "); print_dec_s((W)kdds_pub_fanout());
    print(" peers (same-region only)\r\n");
}

EXPORT INT usermain(void)
{
    print("\r\n p-kernel  [linux / aarch64 userspace]\r\n\r\n");

    /* AI Body layer — tensor pool, ai_job queue, pipeline, MLP. */
    ai_kernel_init();
    /* pmesh routing MUST come before kdds_init(): pmesh_init() zeros
     * pmesh_socks[], which would otherwise wipe out the kdds_rx
     * binding kdds_init() installs via pmesh_bind(). */
    pmesh_init();
    /* K-DDS — pub/sub. Single-node mode without a NIC. */
    kdds_init();
    /* LM-7 — reserve the cluster-wide "mind/teach" topic slot NOW, before
     * dkva_init()'s per-node pre-opens saturate the bounded topic table. */
    mind_net_open();
    /* Thread T (T-fix-b) — reserve the "cradle/teach" lesson-bridge topic in
     * the SAME singleton budget, before dkva floods the topic table. */
    cradle_net_open();
    /* DTR — distributed Transformer (the AI brain layer). */
    dtr_init();
    /* DKVA — distributed KV attention topics (FULL-mode responder).
     * [fed-2cluster][live] R0.1 falsifier hook: PKERNEL_DKVA_RESP_GLOBAL=1
     * degenerates resp/<n> REGION→GLOBAL so the responder-side locality gate
     * goes RED. Must be set BEFORE dkva_init (it picks the scope at pre-open).
     * Default 0 → byte-identical. */
    dkva_set_resp_global((INT)env_uint("PKERNEL_DKVA_RESP_GLOBAL", 0));
    dkva_init();
    /* Degrade controller — derives SOLO/REDUCED/FULL from the live node
     * count SWIM observes. Starts at SOLO until a peer appears. */
    degrade_init();
    /* MoE router — per-class accuracy scoreboard + locality-aware expert
     * selection (regions R1). The score-gossip task starts in cmd_net. */
    moe_init();
    /* World map — decentralized whole-network situational awareness. The
     * beacon task starts in cmd_net once the node ID is known. */
    world_init();
    /* Reflex layer (§8) — thought->action wiring. The reflex_task itself
     * starts in cmd_net once the node ID is known; here we just clear state
     * so reflex_is_shielded()/reflex_threat_level() are safe pre-mesh. */
    reflex_init();
    /* p-fs P1 — region-scoped block replication. Opens its control
     * topics + chunk port and hooks pfs_put; must follow pmesh_init()
     * and kdds_init(). The poll task starts in cmd_net. */
    pfs_repl_init();
#ifndef _WINDOWS_X86_64_
    /* ark-handover.md §8 4a slice 2: the ark key record's pmesh port (ark_peer.c) */
    { extern void ark_peer_init(void); ark_peer_init(); }
#endif
    region_rows_init();   /* N3 4b fourth slice: region's row-clear hook, before any row is handed over */
    /* p-fs P2 — version DAG + ref gossip on "pfs/ref". Manifests ride
     * the P1 block replication; only refs are mutable. */
    pfs_dag_init();
    /* G24 — make the library non-volatile. If PKERNEL_PFS_DIR is set,
     * reload content-addressed blocks (sha256-verified) and the named-ref
     * table from disk: the swarm's memory survives a total power loss and
     * comes back on reboot. No-op (memory-only) when the env is unset. */
    pfs_durable_restore(print);
    pfs_dag_restore();
    /* 0-14 S2 persist: the stop, its epoch and the stop-key table come back
     * before any task that obeys the stop starts. No-op without PKERNEL_PFS_DIR. */
    swarm_stop_restore(print);
    /* 0-14 S1 (swarm-leave.md, audit-181): a node that left removes again what
     * is not its own, and keeps refusing it. Before any net (cmd_net). */
    swarm_leave_restore(print);
    { extern void gl_gc_boot(void); gl_gc_boot(); }   /* before a peer's boot SYNC can be answered */
    /* persistence SLICE 2 (docs/architecture/30-module/persistence.md): the LEARNED
     * mind survives the reboot. If a durable weights blob exists AND its
     * header matches THIS build (version + R_NP + vocab content-id), load
     * rw[] now (so `ask sky`->blue answers WITHOUT a re-learn, and the lazy
     * pretrain is skipped). On any mismatch it refuses + one honest line +
     * lazy pretrain rebuilds (the wave-47 stale-weights trap, sealed).
     * No-op without PKERNEL_PFS_DIR. Must follow pfs_durable_restore (same
     * dir resolution). */
    r3_weights_restore_or_pretrain();

    /* galaxy v1 (docs/architecture/30-module/galaxy.md) — the per-node observation
     * window: a loopback HTTP/1.0 server (port 7800+(id-1)) serving THIS
     * node's gossip-bounded view + an SSE event stream of real organism
     * events. Default ON for hosted builds; PKERNEL_GALAXY=0 opts out.
     * Priority 8: below net/swim (3/6), above the dmn (13) — a web `mind`
     * verb cannot be preempted by the prio-13 consolidation round (§3.3,
     * §6). Bind is 127.0.0.1 ONLY (galaxy_posix.c, hard-coded).
     *
     * ORDERING (wave-note10-boot): open the port + create the server task
     * BEFORE the heavy student birth/warmup below. The "lighting your star"
     * splash probes this port to know the star is lit; on a slow device,
     * doing the ~30MB baby st_init + birth warmup first delayed the port
     * open and hung the splash. The galaxy server only needs the gossip view
     * (already initialised above), not the baby; the baby chat bridge tolerates
     * a not-yet-resident student (gentle placeholder) for the brief window
     * before student_boot_restore() runs. */
    galaxy_init();
    if (galaxy_on) {
        /* BIG stack (256KB), same st_forward hazard as the DMN task below:
         * galaxy_task is a SINGLE task that handles a {"t":"chat"} message
         * SYNCHRONOUSLY -> student_chat_generate() -> st_generate_stream() ->
         * st_forward over the resident baby (float[DMAX]/float[DFFMAX] per
         * layer). Chatting with a real baby on the old 8KB stack overflows it. */
        if (create_task((FP)galaxy_task, 8, 262144) < E_OK)
            print("[ERR] galaxy task\r\n");
        else {
            print("[OK]  galaxy observation window task\r\n");
            perm_set_web(1); /* 2-1: the web paths can open */
        }
    } else {
        print("[net] galaxy disabled (PKERNEL_GALAXY=0)\r\n");
    }

    /* Step ③ (wave-student-in-kernel): the RESIDENT NS-1 Cradle baby. Restore
     * the durable student blob (ns1_student.bin) over a fresh st_init so a node
     * that slept yesterday wakes up remembering; falls back to fresh init when
     * absent / on a memory-only node. Off the critical path; one honest line.
     * Must follow pfs_durable_restore (same dir resolution). */
    student_boot_restore(print);
    /* G28 — protected-object registry. Registers the pfs_repl announce-hook
     * so heard announces feed the holder count that grounds the threat.
     * Must follow pfs_repl_init(). protect_task starts in cmd_net. */
    protect_init();
    /* guard — ring-0 task fault isolation + auto-respawn (wave 7).
     * The dtr worker is guarded with recover_fn = reload the trained
     * weights from the p-fs object "dtr/weights": a fault kills the
     * task, never the node, and the brain comes back from p-fs. */
    guard_init();
    guard_register("dtr-worker", (FP)dtr_worker_task, 4096, 6,
                   dtr_recover_weights);

    /* DMN — the idle-time organ (Phase 13; living-mind Part VI VI.0 #3
     * / COMMANDER DECISION 1). Until LM-5 this was x86-only dead code:
     * the hosted fleet (the binary CI actually tests) never created the
     * task, so the live sleep hooks (lm_consolidate_idle_round + the
     * LM-5 r3_consolidate_idle_round) could never fire. Lowest priority
     * (13, below every 3-7 task above): it runs only when everything
     * else blocks, and consolidation runs only when engrams/facts are
     * pending. Params mirror arch/x86/usermain.c (DMN_PRIORITY/STACK). */
    /* Phase 14 (Evolution layer): seed the GA stats/LCG before the DMN
     * task starts — dmn_idle_work() calls ga_step() on the idle heartbeat. */
    ga_init();
    dmn_init();
    /* BIG stack (256KB), matching the SS-6-live responder precedent above:
     * the DMN idle tick runs student_dmn_consolidate() -> sleep_rounds() ->
     * st_forward/st_backward over the ~30MB resident baby, whose per-layer
     * float[DMAX=256]/float[DFFMAX=512] scratch overflows the old 8KB task
     * stack the moment a node actually trains a wire-delivered lesson (the
     * student_birth_warmup hazard). 8192 was latent only because prior certs
     * drove the training math from host test binaries (8MB main stack), never
     * this autonomous in-kernel dmn_task. */
    if (create_task((FP)dmn_task, 13, 262144) < E_OK)
        print("[ERR] DMN task\r\n");
    else
        print("[OK]  DMN task\r\n");

#ifdef HAVE_LIBTCC
    /* selfc-ring3 §2.1: the germ supervisor task — runs at BOOT (not just
     * after `net`) so `selfc test`/`selfc run` work standalone. It owns ALL
     * germ lifecycle: it is the task that fork()s germs, waitpid(WNOHANG)s
     * them, drains their capability frames and rolls back bad builds (§1.4).
     * CRUCIAL: germ fork()s happen in THIS task, NOT the shell task — forking
     * from the shell task corrupts the shell's stdin (the COW child can
     * re-enter the cooperative scheduler and steal console input). */
    create_task((FP)selfc_proc_task, 7, 65536);
    print("[OK]  selfc germ supervisor task\r\n");
#endif

    /* If PKERNEL_AUTONET is set, bring up the network automatically
     * so a backgrounded node-2 process doesn't have to be driven via
     * its shell. */
    if (getenv("PKERNEL_AUTONET")) {
        print("\r\n[autonet] PKERNEL_AUTONET set — bringing up net\r\n");
        cmd_net();
    }

    /* §3 self-regeneration: PKERNEL_SPROUT=1 makes an empty plate wait
     * for the swarm's genome manifest and germinate from it. Runs here
     * (shell task, before the shell loop) so the pfs_dag scratch rule
     * holds; default OFF, so every existing demo is untouched. */
    genome_autosprout();

    /* ROADMAP 2-1 (perm-stage.md): the allowed set at the start goes into
     * self/lin when it differs from the last record there */
    perm_note(PERM_CAUSE_BOOT);

    print("\r\n  T-Kernel is alive inside a Linux process.\r\n");
    print("  Type 'help' for commands.\r\n\r\n");

    UB line[128];
    for (;;) {
        print("p-kernel> ");
        INT n = sio_read_line(line, sizeof(line));
        if (n <= 0) {
            print("\r\n");
            continue;
        }

        if (starts_with(line, n, "help")) {
            cmd_help();
        } else if (starts_with(line, n, "ai")) {
            ai_stats_print();
        } else if (starts_with(line, n, "infer")) {
            cmd_infer(line, n);
        } else if (starts_with(line, n, "dkva")) {
            /* "dkva" -> stats; "dkva infer [a b c d]" -> distributed
             * attention with THIS node as the requester (any node may
             * be the origin — survival, wave 8) */
            dkva_cmd(line + 4, (UW)(n - 4));
        } else if (starts_with(line, n, "capacity")) {
            /* capacity(N) cert (regions.md §3.2): `capacity test` runs the
             * product-identity / monotonicity / boundary-clamp assertions. */
            const UB *a = line + 8; UW al = (UW)(n - 8);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') capacity_self_test();
            else degrade_stat();
        } else if (starts_with(line, n, "dist")) {
            degrade_stat();
        } else if (starts_with(line, n, "nodes")) {
            /* SWIM-INCARN cert (external audit 2026-06-13): `nodes test` drives
             * the REAL gossip_apply and proves the anti-stale-rumor mechanism
             * is alive — a fresh-incarnation ALIVE refutes a stale DEAD rumor
             * about self (node NOT marked dead) and stale lower-incarnation
             * peer rumors lose the (incarnation,state) LWW. */
            const UB *a = line + 5; UW al = (UW)(n - 5);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            /* N-2b cap-gossip cert (p2p-overlay.md): `nodes cap` drives the REAL
             * gossip_apply with capability-bearing SWIM_PKTs and proves the bit
             * converges under the SAME (incarnation,state) LWW gate as state.
             * T-fix-a teacher cert (thread-t-impl-plan.md §2.3): `nodes teacher`
             * is the EXACT mirror for capability bit 1 (teacher-capable) +
             * region_teacher() — converge/selector/determinism/staleness/
             * falsifiable. `teacher` starts "tea", distinct from "tes"t. */
            /* N2 (ii)(a): `nodes v2cap` checks capability bit 2 (reads v2). */
            /* audit-227 m2: `nodes ownrow` (the own row is outside the SWIM slots). */
#if defined(DNODE_ROWS_IN_SLOTS)
            if (al >= 3 && a[0]=='o'&&a[1]=='w'&&a[2]=='n') swim_ownrow_self_test(print);
            else
#endif
            if (al >= 2 && a[0]=='v'&&a[1]=='2') swim_v2cap_self_test(print);
            /* N4: `nodes n4cap` checks capability bit 3 (speaks N4) is read and relayed. */
            else if (al >= 2 && a[0]=='n'&&a[1]=='4') swim_n4cap_self_test(print);
            /* N2 (ii)(b): `nodes pmv2` checks the one-node DATA frame v2 (pmesh.c). */
            else if (al >= 4 && a[0]=='p'&&a[1]=='m'&&a[2]=='v'&&a[3]=='2') pmesh_v2_self_test(print);
            /* CAP-RELAY: `nodes caprelay` (cap_byte reads the slot of an id with no row) */
            else if (al >= 4 && a[0]=='c'&&a[1]=='a'&&a[2]=='p'&&a[3]=='r') swim_cap_relay_self_test(print);
            else if (al >= 3 && a[0]=='c'&&a[1]=='a'&&a[2]=='p') swim_cap_gossip_self_test(print);
            else if (al >= 3 && a[0]=='t'&&a[1]=='e'&&a[2]=='a') swim_teacher_gossip_self_test(print);
            else if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') swim_incarn_self_test(print);
            /* N2c stage 2: `nodes life` (a DEAD peer comes back only with a newer incarnation). */
            else if (al >= 4 && a[0]=='l'&&a[1]=='i'&&a[2]=='f'&&a[3]=='e') swim_life_self_test(print);
            /* #62-1: `nodes ackrelay` (a helper passes the ACK of an indirect probe on). */
            else if (al >= 4 && a[0]=='a'&&a[1]=='c'&&a[2]=='k'&&a[3]=='r') swim_ack_relay_self_test(print);
            /* N2b: `nodes wide` drives the v2 receive path with crafted packets. */
            else if (al >= 4 && a[0]=='w'&&a[1]=='i'&&a[2]=='d'&&a[3]=='e') swim_wide_self_test(print);
            /* N2b: `nodes rows` checks the id -> table-row map (drpc.c). */
            else if (al >= 4 && a[0]=='r'&&a[1]=='o'&&a[2]=='w'&&a[3]=='s') pk_node_row_self_test(print);
            /* N3 4b fifth slice: `nodes rowgive` (a full table hands its oldest idle row to a new id). */
            else if (al >= 7 && a[0]=='r'&&a[1]=='o'&&a[2]=='w'&&a[3]=='g'&&a[4]=='i'&&a[5]=='v'&&a[6]=='e') pk_node_row_give_self_test(print);
            else if (al >= 7 && a[0]=='r'&&a[1]=='o'&&a[2]=='w'&&a[3]=='p'&&a[4]=='u'&&a[5]=='s'&&a[6]=='h') protect_row_push_self_test(print);
            /* N3 4b first slice: `nodes rowclr` (a handed-over row starts from zero in r3). */
            else if (al >= 6 && a[0]=='r'&&a[1]=='o'&&a[2]=='w'&&a[3]=='c'&&a[4]=='l'&&a[5]=='r') { r3_row_clear_self_test(print); protect_row_clear_self_test(print); pfs_repl_row_clear_self_test(print); region_row_clear_self_test(print); }
            /* X3F: `nodes mtq` / `nodes mqq` check that mind/teach / mind/want read every packet of a tick (r3). */
            else if (al >= 3 && a[0]=='m'&&a[1]=='t'&&a[2]=='q') mt_queue_self_test(print);
            else if (al >= 3 && a[0]=='m'&&a[1]=='q'&&a[2]=='q') mq_queue_self_test(print);
            else if (al >= 3 && a[0]=='m'&&a[1]=='w'&&a[2]=='q') mw_queue_self_test(print);
            /* N2 (c)(3): `nodes mtwide` checks the mind/teach wide origin (r3). */
            else if (al >= 2 && a[0]=='m'&&a[1]=='t') mt_wide_self_test(print);
            /* N2 (c)(3): `nodes mqwide` checks the mind/want wide asker (r3). */
            else if (al >= 2 && a[0]=='m'&&a[1]=='q') mq_wide_self_test(print);
            /* N2 "まだ" 7: `nodes pfwide` checks the pfs_repl wide tails (pfs_repl.c). */
            else if (al >= 3 && a[0]=='p'&&a[1]=='f'&&a[2]=='w') pfs_repl_wide_self_test(print);
            /* N2 (c)(3): `nodes mhwide` checks the mind/have wide ids (r3). */
            /* X3H: `nodes mhq` checks that mind/have reads every summary of a tick (r3). */
            else if (al >= 3 && a[0]=='m'&&a[1]=='h'&&a[2]=='q') mh_queue_self_test(print);
            else if (al >= 2 && a[0]=='m'&&a[1]=='h') mh_wide_self_test(print);
            /* N2c stage 3: `nodes idpin` (the same wide id is the same key). */
            else if (al >= 3 && a[0]=='i'&&a[1]=='d'&&a[2]=='p') swim_idpin_self_test(print);
            /* N2: `nodes ipw` checks the snf/ss6 address of a node (pk_node.h). */
            else if (al >= 3 && a[0]=='i'&&a[1]=='p'&&a[2]=='w') pk_node_ip_self_test(print);
            /* N2: `nodes onlink` checks next_hop for 10.1/16 (netstack.c). */
            else if (al >= 2 && a[0]=='o'&&a[1]=='n') net_onlink_self_test(print);
            /* wave-selfelect cert: `nodes selfelect` proves a teacher node
             * SELF-RECOGNIZES (region_teacher()==self). "sel" distinct. */
            else if (al >= 3 && a[0]=='s'&&a[1]=='e'&&a[2]=='l') swim_selfelect_self_test(print);
            else swim_nodes_print();
        } else if (starts_with(line, n, "snf")) {
            /* N-2c supernode-forward LIVE driver (p2p-overlay.md): drives the
             * REAL UDP wire so a multi-process run proves A->B forwarded BY the
             * elected supernode. snf sink|send <dst>|recv|stat. */
            snf_cmd(line + 3, (UW)(n - 3), print);
        } else if (starts_with(line, n, "seed")) {
            /* N-4 seed-bootstrap cert (thread-N decentralization): `seed test`
             * drives the PURE seed_select_next() in-proc (no sockets) — CURE
             * (join the LIVE seed, not the dead head) + Falsifier-A (single
             * dead seed -> solo, no hang). Gated behind -DSEED_BOOTSTRAP_CERT
             * so the default kernel + crown stay byte-identical; an ungated
             * build prints how to enable it (mirrors `compat test ota`). */
#ifdef SEED_BOOTSTRAP_CERT
            seed_bootstrap_self_test(print);
#else
            print("seed test: rebuild with EXTRA_CFLAGS=-DSEED_BOOTSTRAP_CERT\r\n");
#endif
        } else if (starts_with(line, n, "heartbeat")) {
            /* connect-anywhere SLICE 1 cert: `heartbeat test` drives the
             * SHIPPED net_relay_heartbeat() in-proc (mock clock, NO sockets) —
             * an isolated, un-admitted node STILL beats below the NAT mapping
             * lifetime. Gated behind -DHEARTBEAT_CERT so the default kernel +
             * crown stay byte-identical; the -DHEARTBEAT_FALSIFIER build gates
             * the beat on admission and makes this RESULT: FAIL (teeth). */
#ifdef HEARTBEAT_CERT
            net_relay_heartbeat_self_test(print);
#else
            print("heartbeat test: rebuild with EXTRA_CFLAGS=-DHEARTBEAT_CERT\r\n");
#endif
        } else if (starts_with(line, n, "autoxport")) {
            /* connect-anywhere SLICE 4 cert: `autoxport test` drives the
             * SHIPPED relay-transport selector in-proc (mock clock + mock
             * network, NO sockets) — UDP-open adopts UDP without a TCP connect,
             * UDP-blocked auto-adopts TCP inside the bounded window, and a short
             * UDP blip does NOT flap the transport. Gated behind -DAUTOXPORT_CERT
             * so the default kernel + crown stay byte-identical; the
             * -DAUTOXPORT_NOFALLBACK build makes the UDP-blocked case
             * RESULT: FAIL (teeth). */
#ifdef AUTOXPORT_CERT
            net_xport_select_self_test(print);
#else
            print("autoxport test: rebuild with EXTRA_CFLAGS=-DAUTOXPORT_CERT\r\n");
#endif
        } else if (starts_with(line, n, "autopromote")) {
            /* N-2d measured-capability supernode auto-promotion cert
             * (supernode-autopromote.md §E.1): `autopromote test` drives the
             * SHIPPED pure core sap_step() + live wrapper sap_evaluate() in-proc
             * (mock clock + mock signals, NO sockets) — CONE/public+stable
             * promotes after the 60 s window, SYMMETRIC NEVER promotes (hard
             * block), the 60 s/30 s hysteresis holds, and PKERNEL_SUPERNODE=1
             * forces capable (force>measured). Gated behind -DSAP_CERT so the
             * default kernel + crown stay byte-identical; the
             * -DSAP_NO_SYMBLOCK build drops the symmetric clause -> case B
             * promotes wrongly -> RESULT: FAIL (teeth). */
#ifdef SAP_CERT
            sap_self_test(print);
#else
            print("autopromote test: rebuild with EXTRA_CFLAGS=-DSAP_CERT\r\n");
#endif
        } else if (starts_with(line, n, "region")) {
            /* N-2 supernode-selection cert (p2p-overlay.md): `region test`
             * runs region_supernode_test() (deterministic select / convergence
             * / survives-death / relay-fallback). Plain `region` = view. */
            const UB *a = line + 6; UW al = (UW)(n - 6);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') region_supernode_test();
            /* N-2c forwarding-plane cert (p2p-overlay.md): `region fwd` runs
             * supernode_forward_self_test() — A->B routed THROUGH the elected
             * supernode S (S.forwarded>0, B byte-identical) + the two falsifiers
             * (no supernode -> DIRECT; unreachable S -> fail-closed DIRECT). */
            else if (al >= 3 && a[0]=='f'&&a[1]=='w'&&a[2]=='d') supernode_forward_self_test(print);
            /* N-3 NAT hole-punch cert (p2p-overlay.md): `region punch` runs
             * nat_punch_self_test() — CURE (cone+cone -> PUNCH, broker swaps
             * eps) + Falsifier-A (symmetric -> RELAY) + Falsifier-B (punch
             * timeout -> relay, no loss) + edges. Gated -DNAT_PUNCH_CERT so the
             * default kernel + crown stay byte-identical; an ungated build
             * prints how to enable it (mirrors `seed test`). */
            else if (al >= 5 && a[0]=='p'&&a[1]=='u'&&a[2]=='n'&&a[3]=='c'&&a[4]=='h') {
#ifdef NAT_PUNCH_CERT
                nat_punch_self_test(print);
#else
                print("region punch: rebuild with EXTRA_CFLAGS=-DNAT_PUNCH_CERT\r\n");
#endif
            }
            else region_print();
        } else if (starts_with(line, n, "hrw")) {
            lookup_self_test(print);
            lookup_l1_self_test(print);
        } else if (starts_with(line, n, "place")) {
            st_placement_self_test(print);
        } else if (starts_with(line, n, "rgnpub")) {
            cmd_rgnpub();
        } else if (starts_with(line, n, "world") || starts_with(line, n, "map")) {
            world_print();
        } else if (starts_with(line, n, "moe")) {
            cmd_moe(line, n);
        } else if (starts_with(line, n, "breathe")) {
            /* R3b: expert specialization — join smarter / leave graceful */
            breathe_cmd(line + 7, (UW)(n - 7));
        } else if (starts_with(line, n, "dmn")) {
            /* living-mind first slice (docs/architecture/30-module/living-mind.md II):
             * `dmn test` runs the DMN sleep-consolidation acceptance suite
             * (replay engrams -> distill via gl_merge; no catastrophic
             * forgetting; decentralized; survives kill+rejoin).
             * Step ④ (wave-dmn-student-distill): `dmn distill [N]` drives the
             * REAL sleep path N times and shows the resident NS-1 baby's
             * held-out loss DROP across the sleeps (sleep = learning) while
             * confirming the R3 track still runs. Set PKERNEL_PFS_DIR. */
            const UB *a = line + 3; UW al = (UW)(n - 3);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') lm_test();
            else if (al >= 7 && a[0]=='d'&&a[1]=='i'&&a[2]=='s'&&a[3]=='t'&&a[4]=='i'&&a[5]=='l'&&a[6]=='l') {
                const UB *b = a + 7; UW bl = al - 7;
                while (bl && (*b==' '||*b=='\t')) { b++; bl--; }
                UW cnt = 0;
                while (bl && *b >= '0' && *b <= '9') { cnt = cnt*10 + (UW)(*b - '0'); b++; bl--; }
                if (cnt == 0) cnt = 5;
                dmn_student_distill_test(cnt);
            }
            else if (al >= 5 && a[0]=='p'&&a[1]=='a'&&a[2]=='u'&&a[3]=='s'&&a[4]=='e') {
                /* survival-loop L2 (§6-L2): [dmn-pause] cert -- see dmn.h's
                 * declaration comment. */
                dmn_pause_test();
            }
            else print("usage: dmn test | dmn distill [N] | dmn pause\r\n");
        } else if (starts_with(line, n, "intero") && (n == 6 || line[6] == ' ')) {
            /* interoception slice 1 (docs/architecture/30-module/interoception.md §3.5):
             * `intero`        -> the live S_n scalar + per-axis breakdown;
             * `intero test`   -> [intero-self] (source isolation + EWMA damp)
             *                    AND [intero-tick] (DMN modulation: S_n shrinks
             *                    the effective idle threshold, deadband damps
             *                    oscillation). Production symbols, not a sim. */
            const UB *a = line + 6; UW al = (UW)(n - 6);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') {
                dmn_intero_modulation_test();
            } else {
                INTERO_COMPONENTS c = intero_components();
                print("[intero] S_n=");        print_dec_s((W)intero_scalar());
                print("  axis=");              print_dec_s((W)intero_dominant_axis());
                print("  (threat=");           print_dec_s((W)c.threat);
                print(" latency=");            print_dec_s((W)c.latency);
                print(" surprise=");           print_dec_s((W)c.surprise);
                print(" fault=");              print_dec_s((W)c.fault);
                print(" degrade=");            print_dec_s((W)c.degrade);
                print(")\r\n");
            }
        } else if (starts_with(line, n, "survival") && (n == 8 || line[8] == ' ')) {
            /* survival-loop L0 (docs/architecture/20-architecture/survival-loop.md §6-L0/§9):
             * `survival l0` runs the STATE-bus cert — [state-axis] (axis-
             * dependence is LOAD-BEARING: THREAT@hi -> ACTIVE, the other axes@hi
             * -> STRESSED, only the axis varies) + [state-gossip] (a peer's
             * gossiped state read back via world_peer_state). Built with
             * EXTRA_CFLAGS=-DSURVIVAL_L0_MONOTONE the FSM is forced monotone and
             * the [state-axis] THREAT assertion goes RED (the falsifier).
             * `survival l1` runs the L1 cert — [support-route] (STATE-aware
             * routing sheds work OFF a STRESSED node toward ACTIVE peers, sign on
             * the LOAD axis) + [hysteresis] (two-time-constant damping breaks the
             * coupled-forcing flap). Falsifiers: -DSURVIVAL_L1_SIGN_FLIP (route
             * onto threat -> stressed GAINS work -> RED) and -DSURVIVAL_L1_NO_DAMP
             * (collapse the time-constants -> flap returns -> RED).
             * `survival l2` runs the L2 cert (§6-L2, STATE-FSM half only —
             * see world_survival_l2_test's header comment for the deferred
             * half) — [hibernate-reversible] (sustained DEGRADE escalates
             * STRESSED->HIBERNATING; THREAT rally / resource recovery /
             * explicit world_wake() all reverse it) + [hibernate-gossip]
             * (HIBERNATING gossips over the same 2-bit state mask L0 wired,
             * zero new wire code). */
            const UB *a = line + 8; UW al = (UW)(n - 8);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 2 && a[0]=='l' && a[1]=='0') world_survival_l0_test();
            else if (al >= 2 && a[0]=='l' && a[1]=='1') world_survival_l1_test();
            else if (al >= 2 && a[0]=='l' && a[1]=='2') world_survival_l2_test();
            else print("usage: survival l0|l1|l2\r\n");
        } else if (starts_with(line, n, "tkconf") && (n == 6 || line[6] == ' ')) {
            /* the contract suite v1 (inbox #5, arch/common/tk_conform.c):
             * tk_* task / semaphore / time promises, normal paths + error
             * codes. tests/host/run_tk_conform.sh greps "[tkc] N PASS / 0 FAIL".
             * `tkconf pool` / `tkconf nosw` / `tkconf fp`: the shared matmul
             * pool, the shared states and the FP/SIMD registers under task
             * switches (pool_preempt.c; not tk_* promises, so not in the
             * count). Same as x86_64. */
            const UB *ta = line + 6; UW tal = (UW)(n - 6);
            while (tal && (*ta==' '||*ta=='\t')) { ta++; tal--; }
            if (tal >= 4 && ta[0]=='p'&&ta[1]=='o'&&ta[2]=='o'&&ta[3]=='l')
                pool_preempt_run(print);
            else if (tal >= 4 && ta[0]=='n'&&ta[1]=='o'&&ta[2]=='s'&&ta[3]=='w')
                nosw_run(print);          /* pool_preempt.c, pk_nosw.h */
            else if (tal >= 2 && ta[0]=='f'&&ta[1]=='p')
                fp_preserve_run(print);   /* pool_preempt.c, FP-PRESERVE */
            else if (tal >= 2 && ta[0]=='n'&&ta[1]=='r')
                nosw_relay_run(print);    /* pool_preempt.c, N28-N30 (0-10) */
            else if (tal >= 2 && ta[0]=='r'&&ta[1]=='x')
                rx_bounds_run(print);     /* rx_bounds_test.c, ROADMAP 0-9 */
            else if (tal >= 4 && ta[0]=='s'&&ta[1]=='t'&&ta[2]=='o'&&ta[3]=='p')
                swarm_stop_selftest(print); /* swarm_stop.c, ROADMAP 0-14 S2 */
            else
                tk_conform_run(print);
        } else if (starts_with(line, n, "fed") && (n == 3 || line[3] == ' ')) {
            /* federation F1 (docs/architecture/20-architecture/federation.md
             * §2.2/§4-F1, fed_id.h): `fed test` runs [fed-id-roundtrip], the
             * self-test for the CANDIDATE (region_id,local_id) encoding --
             * pack/unpack round-trips at boundary values, and region_id=0
             * reproduces today's plain GOBJ local field exactly (R=1
             * backward compat). NOT wired into any live GOBJ path yet -- see
             * fed_id.h's header comment for what is deliberately deferred.
             * Rebuilt with EXTRA_CFLAGS=-DFED_ID_BROKEN_PACK the split point
             * moves and round-trip breaks (the falsifier). */
            const UB *fa = line + 3; UW fal = (UW)(n - 3);
            while (fal && (*fa==' '||*fa=='\t')) { fa++; fal--; }
            if (fal >= 4 && fa[0]=='t'&&fa[1]=='e'&&fa[2]=='s'&&fa[3]=='t') {
                print("[fed-id-roundtrip] candidate (region_id,local_id) encoding (federation.md F1)\r\n");
                if (fed_id_self_test_run() == 0)
                    print("[fed-id-roundtrip] PASS\r\n");
                else
                    print("[fed-id-roundtrip] FAIL\r\n");
            } else print("usage: fed test\r\n");
        } else if (starts_with(line, n, "swimtest") && (n == 8 || line[8] == ' ')) {
            /* [swim-selfsuspect] de-storm cert (tests/host/run_swim_selfsuspect.sh):
             * N rapid self-SUSPECT rumors -> [selfsuspect-refute] (my_incarnation
             * advances N times: liveness preserved) + [selfsuspect-throttle] (the
             * replica_scatter_all() 断末魔 fires EXACTLY once for the burst).
             * Rebuilt with EXTRA_CFLAGS=-DSWIM_NO_SCATTER_THROTTLE the throttle is
             * gone -> N scatters -> [selfsuspect-throttle] goes RED (the falsifier).
             * Gated behind -DSWIM_SELFSUSPECT_CERT so the default kernel + crown
             * stay byte-identical; an ungated build prints how to enable it. */
#if defined(SWIM_SELFSUSPECT_CERT) && defined(_TK_HOSTED_LIBC_)
            swim_selfsuspect_self_test(print);
#else
            print("swimtest: rebuild with EXTRA_CFLAGS=-DSWIM_SELFSUSPECT_CERT\r\n");
#endif
        } else if (starts_with(line, n, "ga") && (n == 2 || line[2] == ' ')) {
            /* Phase 14 (Evolution layer): `ga` -> stats; `ga test` runs the
             * GA self-improvement cert (mutation+selection improves a
             * measurable fitness = mean max-softmax over the inference log;
             * prints "[ga-evolve] PASS"). ga.c's ga_step() is the LIVE path
             * driven by dmn_idle_work() on the DMN idle heartbeat. */
            const UB *a = line + 2; UW al = (UW)(n - 2);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') ga_test();
            else ga_stat();
        } else if (starts_with(line, n, "body") && (n == 4 || line[4] == ' ')) {
            /* self-access R0 (docs/architecture/30-module/self-access.md; BACKLOG 🅰):
             * "自分の体を触る" — READ-ONLY introspection of this node's own
             * body. Prints its tasks/processes, p-fs/ark objects (names +
             * versions, NOT contents), devices/sensors, and self-stats
             * (uptime / node id / alive peers). Q3=YES: each invocation
             * appends ONE event to the "self/lin" autobiography so the
             * mind's self-examination joins its honest history. R0 exposes
             * NO write/exec/drive path; the mind invoking this autonomously
             * is R1+ (Q1/Q2-gated, deferred).
             * `body test` (R1, self-access-design.md §7): runs the
             * [self-act-guarded] matched-arm gate for the T1 publish
             * affordance (self_access_publish) instead of printing the
             * introspection report. */
            const UB *ba = line + 4; UW bal = (UW)(n - 4);
            while (bal && (*ba == ' ' || *ba == '\t')) { ba++; bal--; }
            if (bal >= 4 && ba[0]=='t'&&ba[1]=='e'&&ba[2]=='s'&&ba[3]=='t') {
                (void)self_access_r1_self_test();
            } else {
                (void)self_access_body();
            }
        } else if (starts_with(line, n, "self") && (n == 4 || line[4] == ' ')) {
            /* living-mind Self layer (docs/architecture/30-module/living-mind.md III):
             * `self test` runs the distributed-autobiographical-self suite
             * (hash-chained "self/lin" lineage that survives death, is
             * tamper-evident, and reconstructs from a peer excluding the
             * origin). Guarded against shadowing the `selfc` verb below. */
            const UB *a = line + 4; UW al = (UW)(n - 4);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') lm_self_test();
            else print("usage: self test\r\n");
        } else if (starts_with(line, n, "sign") && (n == 4 || line[4] == ' ')) {
            /* signing.md: `sign test` runs the Ed25519 provenance suite —
             * [sign-roundtrip] (incl. the RFC 8032 KATs), [sign-selflayer]
             * (forged-from-genesis by an unpinned key REJECTED), [sign-unit]
             * (unsigned/wrong-key unit refused, adopted-key runs) and
             * [sign-keyrotation] (succession preserves verifiability). The
             * signature attests an ARTIFACT came from a KEY, never a human. */
            const UB *a = line + 4; UW al = (UW)(n - 4);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') sign_self_test();
            else if (al >= 3 && a[0]=='k'&&a[1]=='e'&&a[2]=='y') sign_key_show();
            else print("usage: sign test|key\r\n");
        } else if (starts_with(line, n, "compat") && (n == 6 || line[6] == ' ')) {
            /* compat-migration-chain-plan.md §5: `compat test` runs the
             * migration-chain acceptance suite ([migrate-forward]); `compat
             * test ota` runs the [signed-ota-gate] suite (§5.2: a legal signed
             * successor ACCEPTED; tampered/wrong-key/downgrade REFUSED). Each is
             * gated behind its own cert flag (-DR3WP_MIGRATE_CERT /
             * -DOTA_GATE_CERT), so the default kernel + crown are byte-
             * identical; an ungated build prints how to enable it. */
            const UB *a = line + 6; UW al = (UW)(n - 6);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') {
                const UB *sub = a + 4; UW sl = al - 4;
                while (sl && (*sub==' '||*sub=='\t')) { sub++; sl--; }
                if (sl >= 3 && sub[0]=='o'&&sub[1]=='t'&&sub[2]=='a') {
                    /* [signed-ota-gate] */
#if defined(OTA_GATE_CERT) && defined(_TK_HOSTED_LIBC_)
                    compat_ota_gate_test();
#else
                    print("compat test ota: rebuild with EXTRA_CFLAGS=-DOTA_GATE_CERT\r\n");
#endif
                } else if (sl >= 4 && sub[0]=='s'&&sub[1]=='e'&&sub[2]=='l'&&sub[3]=='f') {
                    /* [selflineage-migrate] — the Self-lineage v1->v2
                     * migration-chain leg (compat-migration-chain-plan.md
                     * §3.3 / §5.1). Gated behind -DLMSELF_MIGRATE_CERT so the
                     * default kernel + crown stay byte-identical. */
#if defined(LMSELF_MIGRATE_CERT) && defined(_TK_HOSTED_LIBC_)
                    lm_self_migrate_forward_test();
#else
                    print("compat test self: rebuild with EXTRA_CFLAGS=-DLMSELF_MIGRATE_CERT\r\n");
#endif
                } else if (sl >= 4 && sub[0]=='w'&&sub[1]=='i'&&sub[2]=='r'&&sub[3]=='e') {
                    /* [no-fleet-split] — the SWIM membership/gossip leg
                     * (compat-migration-chain-plan.md §5.3/§6): same-version
                     * peers stay ONE fleet across an additive change, a
                     * breaking version bump partitions, and an old (cap=0)
                     * emitter degrades rather than being dropped. Gated behind
                     * -DNOFLEETSPLIT_CERT so the default kernel + crown stay
                     * byte-identical. */
#if defined(NOFLEETSPLIT_CERT) && defined(_TK_HOSTED_LIBC_)
                    swim_nofleetsplit_self_test(print);
#else
                    print("compat test wire: rebuild with EXTRA_CFLAGS=-DNOFLEETSPLIT_CERT\r\n");
#endif
                } else if (sl >= 5 && sub[0]=='a'&&sub[1]=='r'&&sub[2]=='k'&&sub[3]=='f'&&sub[4]=='s') {
                    /* [arkfs-version-gap] — the arkfs format-version leg
                     * (compat-migration-chain-plan.md §3.3/§9.2): a foreign-
                     * version image is REJECTED and REFORMATTED (append-only
                     * log: never replay a foreign record stream), never
                     * silently mis-mounted. Gated behind -DARKFS_GAP_CERT so
                     * the default kernel + crown stay byte-identical. */
#if defined(ARKFS_GAP_CERT) && defined(_TK_HOSTED_LIBC_)
                    compat_arkfs_gap_test();
#else
                    print("compat test arkfs: rebuild with EXTRA_CFLAGS=-DARKFS_GAP_CERT\r\n");
#endif
                } else if (sl >= 3 && sub[0]=='g'&&sub[1]=='e'&&sub[2]=='n') {
                    /* [generation-survives] — the Evolution-layer generational
                     * migration succession cert (evolution-migration-design.md
                     * §8): a mind crosses an ARCH gap carrying identity+knowledge
                     * (never raw weights). Gated behind -DGEN_SURVIVE_CERT so the
                     * default kernel + crown stay byte-identical. */
#if defined(GEN_SURVIVE_CERT) && defined(_TK_HOSTED_LIBC_)
                    gen_survive_test();
#else
                    print("compat test gen: rebuild with EXTRA_CFLAGS=-DGEN_SURVIVE_CERT\r\n");
#endif
                } else {
                    /* [migrate-forward] (default `compat test`) */
#if defined(R3WP_MIGRATE_CERT) && defined(_TK_HOSTED_LIBC_)
                    r3_migrate_forward_test();
#else
                    print("compat test: rebuild with EXTRA_CFLAGS=-DR3WP_MIGRATE_CERT\r\n");
#endif
                }
            } else print("usage: compat test [ota|self|wire|arkfs|gen]\r\n");
        } else if (starts_with(line, n, "drpc") && (n == 4 || line[4] == ' ')) {
            /* SEC-OOB-DRPC (external audit 2026-06-13): `drpc test` drives the
             * real drpc_call/dtk_* entry points with a node id >= DNODE_MAX and
             * confirms each rejects it (no out-of-bounds dnode_table access),
             * and that a legitimate id still flows past the bound guard. */
            const UB *a = line + 4; UW al = (UW)(n - 4);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') drpc_oob_self_test(print);
            else print("usage: drpc test\r\n");
        } else if (starts_with(line, n, "handoff") && (n == 7 || line[7] == ' ')) {
            /* living-mind LM-4 (docs/architecture/30-module/living-mind.md Part V):
             * `handoff test` runs the fast->slow handoff acceptance suite
             * (a fact learned ONLY in-context by R3's FAST layer is
             * self-distilled into R3's OWN weights rw[] via r_backward, so
             * after a sleep-consolidation round the mind answers it WITHOUT
             * the prompt; scrambled-teacher control proves the grounding). */
            const UB *a = line + 7; UW al = (UW)(n - 7);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') r3_handoff_test();
            else if (al >= 6 && a[0]=='s'&&a[1]=='t'&&a[2]=='r'&&a[3]=='e'&&a[4]=='a'&&a[5]=='m') r3_stream_test();
            else print("usage: handoff test|stream\r\n");
        } else if (starts_with(line, n, "r3")) {
            /* R3: non-trivial thought — in-context recall capacity cert.
             * `r3 test` proves learned >> any fixed hand-if (by construction). */
            r3_cmd(line + 2, (UW)(n - 2));
        } else if (starts_with(line, n, "llm")) {
            /* Step ① real-LLM chat: drive the self-built SmolLM2-135M engine
             * (arch/common/llm/) FROM INSIDE the kernel. Loads the GGUF (env
             * PKERNEL_LLM_GGUF, default /tmp/smollm2-135m.gguf), tokenizes,
             * runs forward + sampler, detokenizes, prints the text. OFF the
             * boot path — only runs when invoked. Greedy by default; pass
             * `-t <temp>` (e.g. -t 0.8) to sample.
             *   llm The capital of France is
             *   llm -t 0.8 -k 40 -p 0.95 -s 42 Once upon a time          */
            const UB *a = line + 3; INT al = n - 3;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            char argbuf[160];
            if (al < 0) al = 0;
            if (al > (INT)sizeof(argbuf) - 1) al = (INT)sizeof(argbuf) - 1;
            for (INT i = 0; i < al; i++) argbuf[i] = (char)a[i];
            argbuf[al] = '\0';
            llm_shell_cmd(argbuf, print);
        } else if (starts_with(line, n, "organ")) {
            /* organ.c: a public model (PKERNEL_LLM_GGUF) whose back layers another
             * node runs. Nothing starts by itself. */
            extern void organ_cmd(const char *args, void (*emit)(const char *));
            const UB *a = line + 5; INT al = n - 5;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            while (al > 0 && (a[al - 1] == ' ' || a[al - 1] == '\r')) al--;
            char argbuf[256];
            if (al > (INT)sizeof(argbuf) - 1) al = (INT)sizeof(argbuf) - 1;
            for (INT i = 0; i < al; i++) argbuf[i] = (char)a[i];
            argbuf[al > 0 ? al : 0] = '\0';
            organ_cmd(argbuf, print);
        } else if (starts_with(line, n, "ss6live")) {
            /* SS-6 LIVE cert (wave-ss6-live): run st_forward on the deterministic
             * cert model with the LIVE remote-expert transport. With >=2 region
             * members + PKERNEL_REMOTE_EXPERTS=1, WIDE peer-owned experts (SS-5)
             * fire on the owner over the wire; the live logit-hash must equal the
             * single-node hash (byte-identical cross-node forward). A killed owner
             * -> local fallback (honest degraded), no stall.
             *   ss6live          print single then live hash (one-process equiv)
             *   ss6live single   single-node oracle hash only (hook OFF)
             *   ss6live live     live forward hash + remote_fired/fallback/wire   */
            const UB *a = line + 7; INT al = n - 7;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            char argbuf[64];
            if (al < 0) al = 0;
            if (al > (INT)sizeof(argbuf) - 1) al = (INT)sizeof(argbuf) - 1;
            for (INT i = 0; i < al; i++) argbuf[i] = (char)a[i];
            argbuf[al] = '\0';
            ss6live_cmd(argbuf, print);
        } else if (starts_with(line, n, "student") || starts_with(line, n, "baby")) {
            /* Step ③ real living-chat substrate: the RESIDENT, PERSISTED NS-1
             * Cradle baby. Runs ONE bounded distillation round from a small
             * teacher-byte fixture into the in-kernel student, prints held-out
             * loss before/after, and SAVES it durably so the gain survives a
             * reboot ("the ark remembers"). OFF the boot path; teacher is a
             * fixture (live-DMN drive is step ④).
             *   student                  one round @ defaults; print + save
             *   student <rounds> <lr> <seqlen>
             *   student loss             report held-out loss only (no train)   */
            INT kw = starts_with(line, n, "student") ? 7 : 4;
            const UB *a = line + kw; INT al = n - kw;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            char argbuf[64];
            if (al < 0) al = 0;
            if (al > (INT)sizeof(argbuf) - 1) al = (INT)sizeof(argbuf) - 1;
            for (INT i = 0; i < al; i++) argbuf[i] = (char)a[i];
            argbuf[al] = '\0';
            student_shell_cmd(argbuf, print);
        } else if (starts_with(line, n, "cradle")) {
            /* Thread T (T-fix-b) — the lesson BRIDGE.
             *   cradle test          run the [cradle-teach] cert (A teaches a
             *                        lesson, B pulls + trains, B knows a held-out
             *                        probe it was NEVER directly trained on; 3
             *                        falsification arms each go RED).
             *   cradle emit-canon    (teacher only, CURE) emit the CANONICAL
             *                        lesson — the SAME trainable bytes the in-proc
             *                        cert proves (budget=1280); students pull +
             *                        distill it and the held probe drops.
             *   cradle emit <text>   (teacher node only) emit ONE TEXT lesson over
             *                        the mesh; region students pull + distill it.
             *                        NOTE: a <128-byte body is REFUSED by ingest
             *                        (CRADLE_MIN_LIVE) — use emit-canon to teach.
             *   cradle probe         [cradle-live] self-report: print the LIVE
             *                        ring_len + held probe_loss + chance (the
             *                        multi-process harness greps this on S).
             *   cradle off           teaching OFF (Arm A): cradle_set_enabled(0),
             *                        the ring is ignored -> fixture only.
             *   cradle emit-scramble (teacher only) emit a RANDOM-BYTE body of the
             *                        cure-lesson length (Arm B): same #bytes, no
             *                        sequence -> a student must NOT learn the fact.
             *   cradle emit-live <prompt>  (teacher only, CT-2) GENERATE a completion
             *                        for <prompt> with the SmolLM2 engine and emit
             *                        it as a lesson. Needs PKERNEL_LLM_GGUF set to
             *                        a real GGUF (else "nothing generated").
             *   cradle               alias for `cradle test`.                     */
            const UB *a = line + 6; INT al = n - 6;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            if (al >= 11 && a[0]=='p'&&a[1]=='r'&&a[2]=='o'&&a[3]=='b'&&a[4]=='e'
                && a[5]=='-'&&a[6]=='c'&&a[7]=='a'&&a[8]=='n'&&a[9]=='o'&&a[10]=='n') {
                /* `cradle probe-canon`: held probe over the CANONICAL lesson,
                 * whatever the ring holds (D5-j control arm). */
                cradle_live_probe_canon(print);
            } else if (al >= 5 && a[0]=='p'&&a[1]=='r'&&a[2]=='o'&&a[3]=='b'&&a[4]=='e') {
                /* [cradle-live] self-report off the LIVE corpus at train_end. */
                cradle_live_probe(print);
            } else if (al >= 3 && a[0]=='o'&&a[1]=='f'&&a[2]=='f') {
                /* Arm A: teaching OFF — the ring is ignored, window() reads the
                 * fixture. PROVES the cure signal rode the mesh, not local state. */
                cradle_set_enabled(0);
                print("[cradle-live] teaching OFF (Arm A): ring ignored, fixture "
                      "only — a probe now stays at chance\r\n");
            } else if (al >= 10 && a[0]=='e'&&a[1]=='m'&&a[2]=='i'&&a[3]=='t'
                       && a[4]=='-'&&a[5]=='c'&&a[6]=='a'&&a[7]=='n'&&a[8]=='o'
                       && a[9]=='n') {
                /* T-fix-c CURE arm: emit the CANONICAL lesson — the SAME
                 * trainable, train/held-structured bytes the in-proc
                 * [cradle-teach] cert proves (cradle_compose_canon ->
                 * ct_build_lesson, CT_CERT_BUDGET=1280). This is well past the
                 * live threshold (CRADLE_MIN_LIVE=128) so ingest accepts it and
                 * the ring goes live; the held probe lands at the production
                 * train_end (generalization, not rote). Replaces the old short
                 * hand-typed `cradle emit <text>` string that fell below the
                 * threshold and was refused (ring_len stayed 0). */
                static UB cl_canon[CL_CANON_MAX];
                INT poff = 0;
                INT llen = cradle_compose_canon(cl_canon, CL_CANON_MAX, &poff);
                if (llen <= 0) {
                    print("[cradle] canonical compose FAILED (buffer too small)\r\n");
                } else {
                    INT rc = cradle_teach_emit(cl_canon, (UW)llen);
                    if (rc) print("[cradle-live] canonical lesson emitted (CURE): "
                                  "the SAME trainable bytes the in-proc cert proves "
                                  "(budget=1280, probe at train_end)\r\n");
                    else    print("[cradle] not emitted — this node is not the "
                                  "elected region teacher (or solo).\r\n");
                }
            } else if (al >= 12 && a[0]=='e'&&a[1]=='m'&&a[2]=='i'&&a[3]=='t'
                       && a[4]=='-'&&a[5]=='s'&&a[6]=='c'&&a[7]=='r'&&a[8]=='a'
                       && a[9]=='m'&&a[10]=='b'&&a[11]=='l'
                       && (al < 13 || a[12]=='e')) {
                /* Arm B: emit a RANDOM-BYTE body the same length as the cure
                 * lesson, via the EXACT LCG cradle.c/distill_proof.c use (NOT a
                 * shuffle). A student pulls+consolidates it but must NOT learn
                 * the fact: the fact lives in the SEQUENCE, not byte stats. */
                static UB cl_scram[CL_SCRAMBLE_LEN];
                unsigned rng = 0x5EED1234u;   /* 32-bit LCG, wraps mod 2^32 */
                for (INT i = 0; i < CL_SCRAMBLE_LEN; i++) {
                    rng = rng * 1664525u + 1013904223u;
                    cl_scram[i] = (UB)((rng >> 16) & 0xff);
                }
                INT rc = cradle_teach_emit(cl_scram, (UW)CL_SCRAMBLE_LEN);
                if (rc) print("[cradle-live] scrambled lesson emitted (Arm B): "
                              "random bytes, same length — a student must NOT "
                              "learn the fact\r\n");
                else    print("[cradle] not emitted — this node is not the "
                              "elected region teacher (or solo).\r\n");
            } else if (al >= 9 && a[0]=='e'&&a[1]=='m'&&a[2]=='i'&&a[3]=='t'&&a[4]=='-'
                       && a[5]=='l'&&a[6]=='i'&&a[7]=='v'&&a[8]=='e') {
                /* CT-2 (conversational-teaching.md §7, teacher only): ask the
                 * SmolLM2 engine to GENERATE a completion for the given prompt
                 * (greedy, via llm_generate_text — arch/common/llm/llm_shell.c),
                 * then emit it as a lesson exactly like `cradle emit`. Needs
                 * PKERNEL_LLM_GGUF set to a real GGUF; a short generation still
                 * gets refused by ingest below CRADLE_MIN_LIVE, same as `emit`.
                 *   cradle emit-live <prompt...>                             */
                const UB *b = a + 9; INT bl = al - 9;
                while (bl > 0 && (*b == ' ' || *b == '\t')) { b++; bl--; }
                char promptbuf[160];
                INT pl = bl; if (pl < 0) pl = 0;
                if (pl > (INT)sizeof(promptbuf) - 1) pl = (INT)sizeof(promptbuf) - 1;
                for (INT i = 0; i < pl; i++) promptbuf[i] = (char)b[i];
                promptbuf[pl] = '\0';
                static char cl_live[CL_CANON_MAX];   /* file-static, not task stack */
                INT tl = (INT)llm_generate_text(promptbuf, 96, cl_live, (INT)sizeof cl_live);
                if (tl <= 0) {
                    print("[cradle] live generation produced nothing "
                          "(set PKERNEL_LLM_GGUF to a SmolLM2 .gguf)\r\n");
                } else {
                    INT rc = cradle_teach_emit((const UB *)cl_live, (UW)tl);
                    if (rc) print("[cradle-live] live-generated lesson emitted (CT-2)\r\n");
                    else    print("[cradle] not emitted — this node is not the "
                                  "elected region teacher (or solo).\r\n");
                }
            } else if (al >= 4 && a[0]=='e'&&a[1]=='m'&&a[2]=='i'&&a[3]=='t') {
                const UB *b = a + 4; INT bl = al - 4;
                while (bl > 0 && (*b == ' ' || *b == '\t')) { b++; bl--; }
                if (bl <= 0) { print("[cradle] usage: cradle emit <lesson text>\r\n"); }
                else {
                    INT rc = cradle_teach_emit(b, (UW)bl);
                    if (rc) print("[cradle] lesson emitted over the mesh "
                                  "(region students will pull + distill it)\r\n");
                    else    print("[cradle] not emitted — this node is not the "
                                  "elected region teacher (or solo). Set "
                                  "PKERNEL_TEACHER=1 + a teacher GGUF (T-fix-a).\r\n");
                }
            } else {
                /* default / `cradle test`: the in-process [cradle-teach] cert. */
                (void)cradle_teach_self_test(print);
            }
        } else if (starts_with(line, n, "leave") && (n == 5 || line[5] == ' ')) {
            /* ROADMAP 0-14 S1 (swarm-leave.md): leave the swarm, keep nothing of it */
            swarm_leave_cmd(line + 5, (UW)(n - 5), print);
            perm_note(PERM_CAUSE_LEAVE);
        } else if (starts_with(line, n, "join") && n == 4) {
            swarm_join_cmd(print);   /* S1: undo `leave` (the net at the next start) */
            perm_note(PERM_CAUSE_LEAVE);
        } else if (starts_with(line, n, "perm") && (n == 4 || line[4] == ' ')) {
            /* ROADMAP 2-1 (perm-stage.md): what this node may do now, one place */
            perm_cmd(line + 4, (UW)(n - 4), print);
        } else if (starts_with(line, n, "stop") && (n == 4 || line[4] == ' ')) {
            /* ROADMAP 0-14 S2 stage 2a (swarm-stop.md): this node's own stop
             * and the stop-key table, from the console only */
            swarm_stop_cmd(line + 4, (UW)(n - 4), print);
            perm_note(PERM_CAUSE_STOP);
        } else if (starts_with(line, n, "mind")) {
            /* living-mind LM-6 (docs/architecture/30-module/living-mind.md Part VII):
             * the mouth — the OWNER teaches the live mind at this prompt;
             * the DMN task's own idle pulses consolidate (no harness).
             * mind teach <k> <v> | mind ask <k> | mind wait [s] | mind
             * While the node is stopped (S2), `mind teach` is refused. */
            if (swarm_stop_refuses_mind(line + 4, (UW)(n - 4)))
                print("[stop] refused: mind teach (this node is stopped; see `stop`)\r\n");
            else
                mind_cmd(line + 4, (UW)(n - 4));
        } else if (starts_with(line, n, "dtr")) {
            /* "dtr" / "dtr stat" -> stats; eval/train/save/load/grad/
             * remember/ret -> R3a + wave-8 verbs (dtr_train.c) */
            dtr_train_cmd(line + 3, (UW)(n - 3));
        } else if (starts_with(line, n, "guard")) {
            guard_print();
        } else if (starts_with(line, n, "ark")) {
            /* ark-entry.md 3b: `ark crypto` runs the ark crypto parts' known answers
             * here (ark_crypto_selftest.c; hosted only, getrandom) */
#ifdef _WINDOWS_X86_64_
            print("[ark-crypto] not on Windows: the ark crypto parts need getrandom (ark-entry.md 3b)\r\n");
#else
            extern void ark_crypto_self_test(void (*pr)(const char *));
            extern INT ark_rec_cmd(const UB *a, UW al, void (*pr)(const char *));
            const UB *a = line + 3; UW al = (UW)(n - 3);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 6 && a[0]=='c'&&a[1]=='r'&&a[2]=='y'&&a[3]=='p'&&a[4]=='t'&&a[5]=='o') ark_crypto_self_test(print);
            else if (!ark_rec_cmd(a, al, print))   /* ark-entry.md 2.1: ark rec / ark heir */
                print("usage: ark crypto | ark rec ... | ark heir ...\r\n");
#endif
        } else if (starts_with(line, n, "kdds")) {
            /* KDDS-DELCLUSTER cert (external audit 2026-06-13): `kdds test`
             * opens handles on a cluster topic, deletes the cluster via the
             * REAL kdds_delete_cluster, and confirms NO handle to the deleted
             * topic leaks open (the old close-loop body was empty). */
            const UB *a = line + 4; UW al = (UW)(n - 4);
            while (al && (*a==' '||*a=='\t')) { a++; al--; }
            if (al >= 4 && a[0]=='t'&&a[1]=='e'&&a[2]=='s'&&a[3]=='t') kdds_delcluster_self_test(print);
            /* N2 (c)(1): `kdds wide` checks which wide peers a broadcast goes to. */
            else if (al >= 4 && a[0]=='w'&&a[1]=='i'&&a[2]=='d'&&a[3]=='e') kdds_wide_self_test(print);
            /* R-KDDSQ: `kdds queue` checks kdds_sub_next (kdds-queue.md). */
            else if (al >= 5 && a[0]=='q'&&a[1]=='u'&&a[2]=='e'&&a[3]=='u'&&a[4]=='e') kdds_queue_self_test(print);
            /* R-KDDSQ stage 2: `kdds ann` checks the pfs announce reader (pfs_repl.c). */
            else if (al >= 3 && a[0]=='a'&&a[1]=='n'&&a[2]=='n') pfs_repl_ann_self_test(print);
            /* N5-KDDS-WIDE fix (n5-entry.md 19): `kdds n5pub <first> <count>`, test builds */
            else if (al >= 5 && a[0]=='n'&&a[1]=='5'&&a[2]=='p'&&a[3]=='u'&&a[4]=='b') kdds_n5pub(a + 5, al - 5, print);
            else kdds_list();
        } else if (starts_with(line, n, "pfs")) {
            cmd_pfs(line, n);
        } else if (starts_with(line, n, "protect")) {
            /* `protect <text>|ls|stat|on|off|test` — G28 protected-object
             * registry: declare a unit, ground the threat in its under-
             * replication, and drive the actuator that closes the loop. */
            protect_cmd(line + 7, (UW)(n - 7));
        } else if (starts_with(line, n, "reflex")) {
            /* `reflex [on|off|table|stat]` — §8 reflex layer status/control */
            reflex_cmd(line + 6, (UW)(n - 6));
            perm_note(PERM_CAUSE_REFLEX);
        } else if (starts_with(line, n, "selfc")) {
            /* SHIELD (§8): under sustained threat the reflex layer refuses to
             * take in unknown code — don't germinate new self-compiled units
             * while shielded (real defensive action, not a print). */
            if (reflex_is_shielded()) {
                print("[reflex] SHIELD active — refusing new selfc germination "
                      "(no unknown code under attack)\r\n");
            } else {
                selfc_cmd(line, n);
            }
        } else if (starts_with(line, n, "genome")) {
            /* SHIELD (§8): genome sprouting compiles foreign code into this
             * cell (via selfc) — refuse it under sustained threat too. */
            if (reflex_is_shielded()) {
                print("[reflex] SHIELD active — refusing genome germination "
                      "(no foreign DNA under attack)\r\n");
            } else {
                genome_cmd(line, n);
            }
        } else if (starts_with(line, n, "tcbchurn")) {
            /* KILL-CHURN-CRASH portable reproducer (gap-ledger). Strips the
             * historic ring3-daemon kill/heal churn down to portable TCB
             * recycle: spawn timed-wait victims, foreign-kill at varied
             * phase, immediately recycle the freed TCB while its wtmeb may
             * fire. Usage: tcbchurn [cycles] [concurrency]. */
            const UB *a = line + 8; INT al = n - 8;
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            W cyc = 0, con = 0, vpri = 0;
            while (al > 0 && *a >= '0' && *a <= '9') { cyc = cyc*10 + (*a-'0'); a++; al--; }
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            while (al > 0 && *a >= '0' && *a <= '9') { con = con*10 + (*a-'0'); a++; al--; }
            while (al > 0 && (*a == ' ' || *a == '\t')) { a++; al--; }
            while (al > 0 && *a >= '0' && *a <= '9') { vpri = vpri*10 + (*a-'0'); a++; al--; }
            tcb_churn_pri(cyc, con, vpri);
        } else if (starts_with(line, n, "kdemo")) {
            cmd_kdemo("aarch64");
        } else if (starts_with(line, n, "net")) {
            cmd_net();
            perm_note(PERM_CAUSE_NET);
        } else if (starts_with(line, n, "rx")) {
            cmd_rx();
        } else if (starts_with(line, n, "ver")) {
            cmd_ver();
        } else if (starts_with(line, n, "exit")) {
            print("bye.\r\n");
            arch_reboot();   /* exit(0) on Linux */
        } else {
            print("[echo] ");
            sio_send_frame(line, n);
            print("\r\n");
        }
    }
    return 0;
}
