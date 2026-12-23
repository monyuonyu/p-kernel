/*
 *  swim.h (x86)
 *  SWIM — Scalable Weakly-consistent Infection-style Membership
 *
 *  Phase 1: Biotic Mesh Network
 *
 *  既存の drpc ハートビートに以下を追加する:
 *    - 直接プローブ   (SWIM_PING / SWIM_ACK) — 1 ラウンドに 1 ノードを選択
 *    - 間接プローブ   (SWIM_PING_REQ) — K=2 台のヘルパーに代理プローブを依頼
 *    - ゴシップ伝播   — 全 SWIM パケットにメンバーシップ変化をピギーバック
 *
 *  ノードテーブル: drpc と共有 (dnode_table[] / drpc_my_node)
 *  UDP ポート    : SWIM_PORT 7375
 *
 *  プローブラウンド (SWIM_PROBE_INTERVAL_MS ごと):
 *    1. ラウンドロビンで次のピアを選ぶ
 *    2. SWIM_PING を送り、SWIM_PROBE_TMO_MS 以内の SWIM_ACK を待つ
 *    3. ACK なし → K 台のヘルパーに SWIM_PING_REQ を送り、SWIM_IND_TMO_MS 待つ
 *    4. それでも無応答 → 状態を ALIVE→SUSPECT→DEAD に昇格 + ゴシップ
 *    5. 正常応答があれば ALIVE を確認 + 状態変化があればゴシップ
 */

#pragma once
#include "drpc.h"   /* dnode_table[], DNODE_MAX, DNODE_*, drpc_my_node */
#include "pk_node.h"   /* pk_node_t, pk_node8_t (N2a) */

/* ------------------------------------------------------------------ */
/* 定数                                                                */
/* ------------------------------------------------------------------ */

#define SWIM_PORT              7375
#define SWIM_GOSSIP_MAX        3        /* 1 パケットあたりのゴシップ数      */
#define SWIM_K_HELPERS         2        /* 間接プローブのヘルパー数          */
#define SWIM_PROBE_INTERVAL_MS 1000     /* プローブラウンド間隔 (ms)         */
#define SWIM_PROBE_TMO_MS      400      /* 直接プローブタイムアウト          */
#define SWIM_IND_TMO_MS        500      /* 間接プローブタイムアウト          */
#define SWIM_ACKR_N            32       /* 代理プローブの依頼を覚える数 (依頼元ごとに 1) */
#define SWIM_SUSPECT_ROUNDS    2        /* ALIVE 連続無応答 → SUSPECT       */
#define SWIM_DEAD_ROUNDS       3        /* SUSPECT ラウンド数 → DEAD        */

/* ------------------------------------------------------------------ */
/* パケットフォーマット                                                */
/* ------------------------------------------------------------------ */

#define SWIM_MAGIC    0x4D494D53UL   /* "SWIM" little-endian */
/* N-2b: NOT bumped. The capability bit reuses the already-reserved zero
 * `_pad` byte of SWIM_GOSSIP_EVT, so the wire layout/size are byte-identical
 * to v1. Bumping the version would make v1 nodes (which gate on
 * `version != SWIM_VERSION` in swim_rx) DROP the whole packet — losing
 * membership/gossip interop — for a strictly-additive, zero-default field.
 * Mixed fleet: an old node emits capability=0 → read as non-capable →
 * relay fallback (safe); a new node ignores the field on old peers and
 * never crashes. So compatibility is best served by keeping v1. */
#define SWIM_VERSION  1

#define SWIM_PING      0x20   /* 直接プローブ; SWIM_ACK を期待         */
#define SWIM_ACK       0x21   /* 生存確認の返答                         */
#define SWIM_PING_REQ  0x22   /* probe_target への代理プローブを依頼    */

/* ゴシップイベント 1 件 */
typedef struct {
    pk_node8_t node_id;
    UB  state;          /* DNODE_ALIVE / DNODE_SUSPECT / DNODE_DEAD */
    UB  incarnation;    /* より新しい incarnation で古い疑惑を上書き */
    /* Capability bitfield (was the reserved zero `_pad`; reusing it is
     * WIRE-COMPATIBLE — the layout, size (24B packet) and SWIM_VERSION are
     * unchanged, and old emitters already zero this byte. An old node sends 0
     * and a new node reads it as "non-capable" on EVERY bit → safe degrade).
     *
     *   bit 0 = supernode-capable (N-2b, p2p-overlay.md "Supernodes (N-2)")
     *   bit 1 = teacher-capable   (T-fix-a, thread-t-impl-plan.md §2.3:
     *           this node holds a successfully lm_load'ed teacher GGUF —
     *           a verifiable runtime property, NOT a bare env decree)
     *   bits 2..7 reserved (must stay 0 on the wire; future caps extend here
     *           without a layout/size/version change — same Option-A choice).
     *
     * SELF-AUTHORITATIVE: only node X's own gossip about X sets real bits
     * here; every other node relays the byte VERBATIM (epidemic), it never
     * originates a peer's capability. Each bit converges in lock-step with
     * membership state under the SAME (incarnation,state) last-writer-wins
     * gate, so a stale rumor cannot flip either bit. Old nodes emit 0 →
     * (supernode=0, teacher=0) → safe degrade on both axes. */
    UB  capability;     /* bit0=supernode-capable  bit1=teacher-capable */
} __attribute__((packed)) SWIM_GOSSIP_EVT;

/* SWIM パケット本体 (24 bytes) */
typedef struct {
    UW  magic;                               /* SWIM_MAGIC              */
    UB  version;                             /* SWIM_VERSION            */
    UB  type;                                /* SWIM_PING/ACK/PING_REQ  */
    UH  seq;                                 /* PING↔ACK 照合用         */
    pk_node8_t src_node;
    pk_node8_t probe_target;   /* PING_REQ: プローブ対象; ACK: 確認対象       */
    UB  gossip_cnt;     /* gossip[] の有効エントリ数 (0..SWIM_GOSSIP_MAX) */
    UB  _pad;
    SWIM_GOSSIP_EVT gossip[SWIM_GOSSIP_MAX]; /* ピギーバックイベント    */
} __attribute__((packed)) SWIM_PKT;

/* N-2b wire-identity tripwire: the capability bit reused the reserved `_pad`,
 * so the on-wire layout MUST stay byte-identical (entry=4B, packet=24B) or
 * old↔new membership interop silently breaks. Make that claim self-enforcing
 * at compile time (an audit nit: the docs said "static-checked" — now it is). */
_Static_assert(sizeof(SWIM_GOSSIP_EVT) == 4,
               "SWIM_GOSSIP_EVT must stay 4 bytes (wire-compatible with pre-N-2b nodes)");
_Static_assert(sizeof(SWIM_PKT) == 24,
               "SWIM_PKT must stay 24 bytes (wire-compatible with pre-N-2b nodes)");

#ifdef _TK_HOSTED_LIBC_
/* N2b, research/n2-wire16.md: the v2 packet, 16-bit ids. Only a wide id's own
 * beacon and the news of wide ids ride it; everything else stays v1. An old
 * node drops it at the version check. */
#define SWIM2_VERSION 2

typedef struct {
    UH  node_id;        /* 0xFFFF = not a node */
    UB  state;
    UB  incarnation;
    UB  capability;
} __attribute__((packed)) SWIM2_GOSSIP_EVT;

typedef struct {
    UW  magic;
    UB  version;        /* SWIM2_VERSION */
    UB  type;
    UH  seq;
    UH  src_node;
    UH  probe_target;
    UB  gossip_cnt;
    UB  _pad;
    SWIM2_GOSSIP_EVT gossip[SWIM_GOSSIP_MAX];
} __attribute__((packed)) SWIM2_PKT;

_Static_assert(sizeof(SWIM2_GOSSIP_EVT) == 5, "SWIM2_GOSSIP_EVT layout");
_Static_assert(sizeof(SWIM2_PKT) == 29, "SWIM2_PKT layout");

/* A wide node says who it is (usermain, before drpc_init). */
void swim_wide_self(pk_node_t id, UW ip);
/* Smoothed v2 round trip to a wide peer (ms), 0xFFFFFFFF if not measured. */
UW swim_wide_rtt(pk_node_t id);
/* The wide peers SWIM holds ALIVE now (not self), up to max, into out; returns the
 * count. region_recompute reads it (N2b step (b): a wide peer within tau is a member). */
INT swim_wide_alive(pk_node_t *out, INT max);
#if defined(DNODE_ROWS_IN_SLOTS)
/* N3 step 3: the narrow ids with a row (not UNKNOWN), up to max; returns the count */
INT swim_row_ids(pk_node_t *out, INT max);
#endif
/* `nodes wide`: the v2 receive path with crafted packets. 0 = all pass. */
INT swim_wide_self_test(void (*emit)(const char *));
/* N2 (ii)(a): TRUE if a one-node v2 frame may go to id (a narrow peer that said
 * capability bit 2 about itself, or a wide peer SWIM knows). */
BOOL swim_peer_reads_v2(pk_node_t id);
/* `nodes v2cap`: bit 2 sent, read under the LWW gate, relayed. 0 = all pass. */
INT swim_v2cap_self_test(void (*emit)(const char *));
/* N4 `nodes n4cap`: bit 3 (speaks N4) read under the LWW gate, relayed. 0 = all pass. */
INT swim_n4cap_self_test(void (*emit)(const char *));
/* N4: a narrow peer SWIM holds ALIVE that said bit 3 (speaks N4). */
BOOL swim_peer_speaks_n4(pk_node_t id);
/* CAP-RELAY: `nodes caprelay` — an id with a slot and no row relays its
 * slot's capability bits (cap_byte). 0 = all pass. */
INT swim_cap_relay_self_test(void (*emit)(const char *));
#endif

/* ------------------------------------------------------------------ */
/* 公開 API                                                            */
/* ------------------------------------------------------------------ */

/* drpc_init() の後に呼ぶ。SWIM_PORT へ UDP バインドする。 */
void swim_init(void);

/* T-Kernel タスク本体 (優先度 6, スタック 4096)。
 * プローブループを実行し dnode_table[] を in-place 更新する。 */
void swim_task(INT stacd, void *exinf);

/* UDP 受信コールバック (swim_init() が SWIM_PORT に登録する)。 */
void swim_rx(UW src_ip, UH src_port, const UB *data, UH len);

/* SWIM 強化版クラスタ表示 (shell `nodes` から呼ぶ)。 */
void swim_nodes_print(void);

/* ノードへの平滑化 RTT (ms)。直接プローブの往復から EWMA で推定。
 * 未実測のノードは 0xFFFFFFFF を返す。
 * (R0, regions design — docs/architecture/20-architecture/regions.md。region 形成と
 *  locality-aware MoE ゲーティングが消費する。) */
UW swim_rtt_ms(pk_node_t node);

#ifdef _TK_HOSTED_LIBC_
/* Capability bits 0 (supernode) and 1 (teacher) of a peer, kept in its SWIM
 * slot too: region reads them for a live id the full ring gave no row
 * ([n3-rowfull] F6). 0 = no slot or not capable. */
void swim_cap_note(pk_node_t n, UB bit, BOOL yes);
UB   swim_cap_of(pk_node_t n);

/* N5-REGION-VIEW (research/n5-entry.md §10): the RTT region membership reads,
 * the lowest of the last SWIM_RTT_WIN samples (+ the sim-zone penalty), not the
 * EWMA. Queueing and scheduling delay only ever add to a sample, so the floor
 * of a short window estimates the path; the EWMA kept one slow sample (one per
 * ~N s of round-robin probing) above tau for minutes (64 nodes: 21 of 21 missing
 * same-zone pairs were ALIVE at 51..371 ms). 0xFFFFFFFF = not measured.
 * -DRGV_NC_EWMA: the floor is the EWMA (the negative control of [region-floor]).
 * swim_rtt_floor_self_test drives it through region_contains ([region-floor]). */
#define SWIM_RTT_WIN 4
UW   swim_rtt_floor_ms(pk_node_t node);
INT  swim_rtt_floor_self_test(void (*emit)(const char *));
#endif

/* RTT シミュレーション注入 (テスト専用)。zone = node_id / zone_size とし、
 * 異 zone のピアへの観測 RTT に penalty_ms を上乗せする。zone_size==0 で
 * 無効。localhost で人工的に複数 region を作って region 形成を検証するため。
 * arch 非依存を保つため env は読まず、linux usermain が呼ぶ。 */
void swim_set_sim_zone(UB zone_size, UW penalty_ms);

/* SWIM-INCARN cert (external audit 2026-06-13): drives the REAL gossip_apply
 * with crafted SWIM_PKTs and asserts canonical anti-stale-rumor behaviour —
 * a fresh-incarnation ALIVE refutes a stale DEAD rumor about SELF (the node
 * is NOT marked dead) and a peer's stale lower-incarnation DEAD does not
 * override a higher-incarnation ALIVE. Emits "[swim-incarn] PASS"/"FAIL ...".
 * Returns 0 on PASS, else the fail count. */
INT swim_incarn_self_test(void (*emit)(const char *));

/* N2c stage 2 (hosted, `nodes life`): a DEAD peer comes back only with a
 * newer incarnation of its own (research/n2c-identity.md §10, I7 a-g).
 * Emits "[swim-life] PASS"/"FAIL". Returns 0 on PASS, else the fail count. */
INT swim_life_self_test(void (*emit)(const char *));

#if !defined(_TK_HOSTED_LIBC_)
/* bare metal: the last probe of n was answered through a helper only, so
 * drpc_task's own watch (3 s without a heartbeat) does not count for it */
BOOL swim_by_helper(pk_node_t n);
#endif

/* inbox #62-1 (hosted, `nodes ackrelay`): the helper of an indirect probe
 * passes the peer's ACK on to who asked. Emits "[swim-ackr] PASS"/"FAIL".
 * Returns 0 on PASS, else the fail count. */
INT swim_ack_relay_self_test(void (*emit)(const char *));

/* N2c stage 3 (hosted, `nodes idpin`): the same wide id is the same key
 * (research/n2c-identity.md §11, I6u). Emits "[idpin] ALL PASS"/"RED". */
INT swim_idpin_self_test(void (*emit)(const char *));

/* N-2b cap-gossip cert (p2p-overlay.md "Supernodes (N-2)"): drives the REAL
 * gossip_apply() with crafted SWIM_PKTs carrying the capability bit and
 * asserts (a) a fresh self-rumor with capability=1 makes the receiver report
 * region_is_super_capable(X)==TRUE and region_supernode() select X (multi-node
 * convergence, NO vote / NOCENTRAL); (b) a STALE lower-incarnation rumor does
 * NOT flip capability (reuses the incarnation gate), a fresh higher one does;
 * (c) FALSIFIABLE — the same craft FAILS if the apply ignored the byte or let
 * a third party originate it. Emits "[cap-gossip] ..." lines; returns 0 on
 * PASS else the fail count. */
INT swim_cap_gossip_self_test(void (*emit)(const char *));

/* T-fix-a teacher-gossip cert (thread-t-impl-plan.md §2.3): the EXACT mirror
 * of swim_cap_gossip_self_test for bit 1 (teacher-capable). Drives the REAL
 * gossip_apply() with crafted SWIM_PKTs carrying capability bit 1 and asserts:
 *  [teacher-converge]    a fresh self-rumor with teacher-bit=1 about X makes
 *      the receiver report region_is_teacher_capable(X)==TRUE AND its
 *      region_teacher() select X; two receivers fed the SAME bits converge on
 *      the SAME teacher (NO vote — NOCENTRAL).
 *  [teacher-selector] / [teacher-determinism]  region_teacher() = lowest-id
 *      teacher-capable MEMBER, identical no matter who computes it.
 *  [teacher-staleness]   a stale LOWER-incarnation rumor that would flip X's
 *      teacher-capability is IGNORED (no regress); a fresh HIGHER one does —
 *      reuses the exact incarnation gate.
 *  [teacher-falsifiable] a teacher-bit=0 self-rumor must NOT make a node a
 *      teacher; cap=1 and cap=0 through the SAME apply give DIFFERENT results,
 *      and bit 0 (supernode) carried alongside is left UNCHANGED (no leakage
 *      between the two capability axes).
 * Emits "[teacher-gossip] ..." lines; returns 0 on PASS else the fail count. */
INT swim_teacher_gossip_self_test(void (*emit)(const char *));

/* wave-selfelect SELF-RECOGNITION cert: proves a teacher-capable node
 * SELF-ELECTS — after its self-beacon origination applies its OWN capability to
 * the LOCAL table, region_teacher()==drpc_my_node (the cradle teacher-gate
 * fires on the real teacher). Falsifier: -DSELFELECT_SKIP nulls the self-apply
 * → region_teacher()!=self → FAIL (the exact latent production bug). Hosted-only
 * (the simulated teacher-GGUF hook lives under _TK_HOSTED_LIBC_; bare-metal is
 * never a teacher so the cert is moot there). Emits "[selfelect] ..." lines;
 * returns 0 on PASS else the fail count. */
#if defined(_TK_HOSTED_LIBC_)
INT swim_selfelect_self_test(void (*emit)(const char *));
#endif

/* compat [no-fleet-split] cert (compat-migration-chain-plan.md §5.3/§6): drives
 * the REAL swim_rx() (NOT just gossip_apply — the version drop is at swim.c:418,
 * ABOVE gossip_apply) and asserts the "no frozen core; NO FLEET SPLIT" contract:
 *  [split-membership-crosses]  a version==SWIM_VERSION, capability!=0 packet
 *      marks peer P ALIVE (membership crosses an ADDITIVE-change gap).
 *  [split-partition-on-bump]   (FALSIFIER) the SAME packet with
 *      version=SWIM_VERSION+1 does NOT mark P ALIVE — the lone difference is the
 *      version byte, so deleting `pkt->version != SWIM_VERSION` at swim.c:418 is
 *      the UNIQUE thing that flips this PASS->FAIL.
 *  [split-additive-crosses]    the capability byte actually propagated
 *      (region_is_super_capable(P)==TRUE).
 *  [split-degrade-not-drop]    a same-version, capability==0 (OLD emitter)
 *      packet STILL marks P ALIVE — zero degrades, never partitions.
 * HONEST SCOPE: proves the SWIM membership/gossip layer; does NOT retire
 * compatibility.md §7 (replica.c hard-drop), nor prove a 2-OS-process
 * teach->answer ([live] is deferred), nor downgrade-attack auth.
 * Emits "[no-fleet-split] ..." lines; returns 0 on PASS else the fail count. */
INT swim_nofleetsplit_self_test(void (*emit)(const char *));

/* [swim-selfsuspect] SELF-SUSPICION de-storm cert (tests/host/run_swim_selfsuspect.sh):
 *  [selfsuspect-refute]   N rapid self-SUSPECT rumors -> my_incarnation advances by
 *      exactly N (ALIVE re-asserted each time) — liveness/refutation preserved.
 *  [selfsuspect-throttle] CURE build -> the replica_scatter_all() 断末魔 fires EXACTLY
 *      once for the burst (de-storm). FALSIFIER -DSWIM_NO_SCATTER_THROTTLE -> N fires
 *      -> RED, proving the throttle has teeth.
 * HOSTED-ONLY (SWIM_SELFSUSPECT_CERT && _TK_HOSTED_LIBC_); the bare-metal crown stays
 * byte-identical. Emits "[selfsuspect-*]"/"[swim-selfsuspect]"; returns 0 on PASS. */
INT swim_selfsuspect_self_test(void (*emit)(const char *));
#if defined(DNODE_ROWS_IN_SLOTS)
/* `nodes ownrow`: the own row is outside the slots (audit-227 m2). 0 = pass or skip */
INT swim_ownrow_self_test(void (*emit)(const char *));
#endif
