/*
 *  kdds.c (x86)
 *  K-DDS — カーネルネイティブ pub/sub 実装
 *
 *  トピックテーブル (kdds_topics[]) と
 *  ハンドルテーブル (kdds_handles[]) をカーネル空間に保持する。
 *
 *  pub 時のデータフロー:
 *    1. トピックスロットのデータを更新する
 *    2. 同一トピックを指す全サブスクライバのセマフォを signal する
 *    3. 分散モード (drpc_my_node != 0xFF) なら全 ALIVE ノードへ KDDS_PKT を送信
 *
 *  sub 時のデータフロー:
 *    1. セマフォを wait する (timeout_ms 指定可)
 *    2. 起きたらトピックスロットから buf へデータをコピーする
 *    3. RELIABLE/LATEST_ONLY なら既存データがある場合は即時返却する
 */

#include "kdds.h"
#include "netstack.h"
#include "replica.h"
#include "pmesh.h"
#include "region.h"
#include "kernel.h"
#include "pk_nosw.h"
#if defined(_TK_HOSTED_LIBC_)
#include "swim.h"      /* swim_wide_alive (N2 (ii)(c)) */
#endif

/* 直近の kdds_pub() の fanout (UDP 送信したピア数) — スコープ効果の観測用 */
static UW kdds_last_fanout = 0;
UW kdds_pub_fanout(void) { return kdds_last_fanout; }

/* --- 局所性 (locality) 計測カウンタ — wave-12 F隊 / G25 (§4 の数値検証) ----
 * survival-network.md §4 は「region 局所ルーティング = 遠方通信を減らす =
 * 光速とエネルギーへの答え」を掲げるが、その主張を一度も数で測っていない。
 * kdds_pub() の実配送 (delivery) を「同 region 宛 (近傍)」と「異 region 宛
 * (遠方)」に分けて累積する。harness が推論前後でスナップショットを取り差分を
 * 出すことで「1 推論あたり何メッセージ・何バイトが遠方を渡ったか」を測れる。
 * バイトは送出フレーム長 sizeof(KDDS_PKT) 固定 (UDP 上の実バイト)。 */
static UW kdds_tx_msgs       = 0;   /* 配送総数 (= 累積 fanout)           */
static UW kdds_tx_cross      = 0;   /* うち異 region (遠方) への配送数    */
static UW kdds_tx_bytes      = 0;   /* 配送総バイト                       */
static UW kdds_tx_bytes_cross = 0;  /* うち異 region (遠方) への配送バイト */
void kdds_locality_stats(UW *msgs, UW *cross, UW *bytes, UW *bytes_cross)
{
    if (msgs)        *msgs        = kdds_tx_msgs;
    if (cross)       *cross       = kdds_tx_cross;
    if (bytes)       *bytes       = kdds_tx_bytes;
    if (bytes_cross) *bytes_cross = kdds_tx_bytes_cross;
}

IMPORT void sio_send_frame(const UB *buf, INT size);

static void kd_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void kd_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { kd_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    kd_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* テーブル実体                                                        */
/* ------------------------------------------------------------------ */

KDDS_TOPIC       kdds_topics[KDDS_TOPIC_MAX];
KDDS_HANDLE_SLOT kdds_handles[KDDS_HANDLE_MAX];
INT (*kdds_slot_hook)(W tidx, INT what);

/* ------------------------------------------------------------------ */
/* 文字列ユーティリティ (libc なし環境用)                              */
/* ------------------------------------------------------------------ */

static INT kd_strlen(const char *s)
{
    INT n = 0; while (s[n]) n++; return n;
}

static void kd_strcpy(char *dst, const char *src, INT max)
{
    INT i;
    for (i = 0; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static INT kd_streq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

static void kd_memcpy(void *dst, const void *src, INT n)
{
    const UB *s = (const UB *)src;
    UB       *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = s[i];
}

/* ------------------------------------------------------------------ */
/* トピック検索 / 作成                                                 */
/* ------------------------------------------------------------------ */

/* 名前でトピックを検索する (既存のみ)。見つからなければ -1。 */
static W topic_find(const char *name)
{
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        if (kdds_topics[i].open && kd_streq(kdds_topics[i].name, name))
            return i;
    }
    return -1;
}

/* 空きがないとき: ハンドルのないトピックを 1 つ捨てて空ける (いなければ -1)。
 * 網から届いた名前ごとにトピックができ、ハンドルがなければ誰も閉じないので、
 * 捨てないと知らない名前が表を埋め、以後の kdds_open が全部失敗する。 */
static W topic_reclaim(void)
{
    static W next;                       /* 毎回同じ場所を捨てない */
    for (W k = 0; k < KDDS_TOPIC_MAX; k++) {
        W i = (next + k) % KDDS_TOPIC_MAX, h = 0;
        while (h < KDDS_HANDLE_MAX &&
               !(kdds_handles[h].open && kdds_handles[h].topic_idx == i)) h++;
        if (h < KDDS_HANDLE_MAX) continue;
        next = (i + 1) % KDDS_TOPIC_MAX;
        if (kdds_slot_hook) kdds_slot_hook(i, KDDS_SLOT_RECLAIM);
        kdds_topics[i].open = 0;
        return i;
    }
    return -1;
}

/* 名前でトピックを検索する。見つからなければ新規スロットを確保する。
 * 呼び出し側は PK_NOSW の中 (検索と確保の間に他のタスクが同じスロットを
 * 取らないように)。reclaim: 満杯なら topic_reclaim で空ける (この台で開く時。配信では空けない)。
 * 返り値: インデックス (0..KDDS_TOPIC_MAX-1) または -1 (失敗) */
static W topic_find_or_create(const char *name, W qos, W scope, BOOL reclaim)
{
    /* 既存検索 — 見つかればスコープを更新 (REGION への昇格を許す) */
    {
        W i = topic_find(name);
        if (i >= 0) {
            kdds_topics[i].scope = (UB)scope;
            return i;
        }
    }
    /* 空きスロット確保 */
    W i = 0;
    while (i < KDDS_TOPIC_MAX && kdds_topics[i].open) i++;
    if (i == KDDS_TOPIC_MAX) i = reclaim ? topic_reclaim() : -1;
    if (i < 0) return -1;   /* テーブルが満杯 */

    /* 別の名前だったスロット: 前のトピックの data_seq を引き継ぐと、
     * replica.c が相手の新しいデータを古いと判定してしまう */
    if (!kd_streq(kdds_topics[i].name, name)) kdds_topics[i].data_seq = 0;
    kd_strcpy(kdds_topics[i].name, name, KDDS_NAME_MAX);
    kdds_topics[i].data_len = 0;
    kdds_topics[i].qos      = (UB)qos;
    kdds_topics[i].scope    = (UB)scope;
    kdds_topics[i].open     = 1;
    if (kdds_slot_hook) kdds_slot_hook(i, reclaim ? KDDS_SLOT_NEW : KDDS_SLOT_HEARD);
    return i;
}

/* ------------------------------------------------------------------ */
/* kdds_open                                                           */
/* ------------------------------------------------------------------ */

W kdds_open(const char *name, W qos)
{
    return kdds_open_scoped(name, qos, KDDS_SCOPE_GLOBAL);
}

/* 共通実装。blocking != 0 なら subscriber 用セマフォを作る。
 * blocking == 0 (poll-only) なら sem を作らずハンドルだけ確保する。
 * poll-only は LATEST_ONLY + timeout=0 ポーリング購読で使う: kdds_sub は
 * データがあればセマフォに触れず即時返却し、kdds_rx も sub_sem<0 を skip する
 * ので、ブロックしない購読者はセマフォを1個も消費しない。
 * (CFN_MAX_SEMID は TCB ABI に縛られて増やせないため、per-source topic を
 *  大量に開く world/moe のような購読者がセマフォを枯渇させない逃げ道。) */
#ifdef _TK_HOSTED_LIBC_
/* ------------------------------------------------------------------ */
/* R-KDDSQ, stage 1 (kdds-queue.md, hosted only): kdds_sub_next reads a */
/* handle's unread messages oldest first. Before the topic's one slot  */
/* is overwritten while a next-reader of it has not read it, the slot  */
/* goes into a shared ring of KDDS_Q_N. kdds_sub is unchanged.         */
/* -DKDDS_NC_NO_QUEUE: nothing is kept (negative control).             */
/* ------------------------------------------------------------------ */
/* 128 since 2026-11-22 (audit-216; 32 before, about 6.3 KB): the ring is */
/* shared by every topic (pfs announce/want, mind/teach/want/have) and a  */
/* node keeps its own pubs too, so one reader that missed a tick or two   */
/* under host starvation lost a paced peer's announces (run_pfs_origin_   */
/* send.sh node 2: 6-14 lost = the blocks never fetched). 128 holds 4     */
/* missed ticks of 8 + 8 with room ([starve]); about 25 KB, hosted only.  */
/* -DKDDS_NC_RING32: the old size (negative control of [starve]).         */
#ifndef KDDS_NC_RING32
#define KDDS_Q_N 128
#else
#define KDDS_Q_N 32
#endif
typedef struct { W tidx; UH seq; UH len; UB used; UB data[KDDS_DATA_MAX]; } KDDS_QSLOT;
static KDDS_QSLOT kq_ring[KDDS_Q_N];
static INT kq_w;                                /* next slot to write          */
static UB  kq_on[KDDS_HANDLE_MAX];              /* the handle reads with _next */
static UH  kq_seq[KDDS_HANDLE_MAX];             /* the last seq it read        */
static UW  kq_drop[KDDS_TOPIC_MAX];             /* kept messages lost unread   */
/* the queue's own count of the slot's messages (pub and rx both step it). Not
 * data_seq: kdds_rx does not step that one, and replica.c compares it to merge
 * (stepping it on rx would change which replica wins) */
static UH  kq_tseq[KDDS_TOPIC_MAX];

/* d = seq - last in 1..0x7FFF: after `last` (UH wraps) */
static BOOL kq_after(UH seq, UH last) { UH d = (UH)(seq - last); return d >= 1 && d <= 0x7FFF; }
/* is the message seq of topic tidx still unread by some next-reader? */
static BOOL kq_wanted(W tidx, UH seq)
{
    for (W h = 0; h < KDDS_HANDLE_MAX; h++)
        if (kdds_handles[h].open && kq_on[h] && kdds_handles[h].topic_idx == tidx && kq_after(seq, kq_seq[h]))
            return TRUE;
    return FALSE;
}
/* caller holds PK_NOSW: keep the slot's current message before it is overwritten */
static void kq_save(W tidx)
{
#ifndef KDDS_NC_NO_QUEUE
    KDDS_TOPIC *t = &kdds_topics[tidx];
    if (t->data_len > 0 && kq_wanted(tidx, kq_tseq[tidx])) {
        KDDS_QSLOT *q = &kq_ring[kq_w];
        if (q->used && kq_wanted(q->tidx, q->seq)) kq_drop[q->tidx]++;
        q->tidx = tidx; q->seq = kq_tseq[tidx]; q->len = t->data_len; q->used = 1;
        kd_memcpy(q->data, t->data, t->data_len);
        kq_w = (kq_w + 1) % KDDS_Q_N;
    }
#else
    (void)kq_wanted; (void)kq_w;
#endif
    kq_tseq[tidx]++;                            /* the message about to be written */
}
UW kdds_queue_dropped(W handle)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX || !kdds_handles[handle].open) return 0;
    return kq_drop[kdds_handles[handle].topic_idx];
}
/* N5-REDRIVE: how many messages the handle's topic slot took (pub and rx) */
UH kdds_topic_count(W handle)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX || !kdds_handles[handle].open) return 0;
    return kq_tseq[kdds_handles[handle].topic_idx];
}
#define KQ_SAVE(tidx) kq_save(tidx)
#define KQ_OPEN(h)    (kq_on[(h)] = 0)
#else
#define KQ_SAVE(tidx) ((void)0)
#define KQ_OPEN(h)    ((void)0)
#endif

static W kdds_open_core(const char *name, W qos, W scope, int blocking)
{
    /* トピックとハンドルのスロット確保は 1 つの区間 (pk_nosw.h): 別のタスクが
     * 同じ空きを取ったり、まだハンドルのないこのトピックを捨てたりしない。
     * セマフォは先に作り、同じ区間でハンドルに付ける: 後から付けると、その間に
     * 他ノードの tombstone (net タスク) が閉じたスロットや、もう別のトピックが
     * 使っているスロットに付いてしまう。 */
    ID sem = -1;
    if (blocking) {
        /* subscriber 用セマフォを作成する */
        T_CSEM cs = {
            .exinf   = NULL,
            .sematr  = TA_TFIFO,
            .isemcnt = 0,
            .maxsem  = 64
        };
        sem = tk_cre_sem(&cs);
        if (sem < E_OK) return (W)sem;
    }
    W h = 0;
    PK_NOSW_ENTER();
    W tidx = topic_find_or_create(name, qos, scope, TRUE);
    if (tidx >= 0) {
        /* 誰も開いていないトピック (網から届いた、ディスクから戻った) の QoS は
         * 作った側の仮のもの: 最初に開く者の QoS にする */
        W u = 0;
        while (u < KDDS_HANDLE_MAX && !(kdds_handles[u].open && kdds_handles[u].topic_idx == tidx)) u++;
        if (u == KDDS_HANDLE_MAX) kdds_topics[tidx].qos = (UB)qos;
        while (h < KDDS_HANDLE_MAX && kdds_handles[h].open) h++;
        if (h < KDDS_HANDLE_MAX) {
            kdds_handles[h].topic_idx = tidx;
            kdds_handles[h].sub_sem   = sem;
            kdds_handles[h].owner     = 0;   /* 既定: 所有者なし (カーネル所有)。
                                              * ring3 デーモンのハンドルは
                                              * SYS_TOPIC_OPEN が kdds_set_owner()
                                              * で所有タスクを刻む。 */
            kdds_handles[h].open      = 1;
            KQ_OPEN(h);
        }
    }
    PK_NOSW_LEAVE();
    if (sem >= E_OK && (tidx < 0 || h == KDDS_HANDLE_MAX)) tk_del_sem(sem);
    if (tidx < 0) {
        kd_puts("[kdds] topic table full\r\n");
        return -1;
    }
    if (h == KDDS_HANDLE_MAX) {
        kd_puts("[kdds] handle table full\r\n");
        return -1;
    }

    kd_puts("[kdds] open  topic=\""); kd_puts(name);
    kd_puts("\"  handle="); kd_putdec((UW)h);
    if (!blocking) kd_puts(" (poll)");
    kd_puts("\r\n");
    return h;
}

W kdds_open_scoped(const char *name, W qos, W scope)
{
    return kdds_open_core(name, qos, scope, 1);
}

W kdds_open_poll(const char *name, W qos)
{
    return kdds_open_core(name, qos, KDDS_SCOPE_GLOBAL, 0);
}

W kdds_open_poll_scoped(const char *name, W qos, W scope)
{
    return kdds_open_core(name, qos, scope, 0);
}

/* ------------------------------------------------------------------ */
/* kdds_pub                                                            */
/* ------------------------------------------------------------------ */

#if defined(_TK_HOSTED_LIBC_) && !defined(N2_NC_KDDS_NARROW_ONLY)
/* N2 (c)(1): the wide peers a broadcast goes to, out of SWIM's ALIVE list:
 * not myself, not a narrow id (the loop over 0..DNODE_MAX-1 has them), and
 * for a REGION topic only region members. Pure (member is region_is_member
 * in production) so `kdds wide` can hold the region rule: on localhost every
 * peer is inside the RTT line, so a live swarm cannot show it (audit-151).
 * out may be alive (k never runs behind m). -DN2_NC_KDW_NO_REGION: no region
 * rule for wide peers (falsifier, [kdds-wide] region). */
static INT kdds_wide_pick(const pk_node_t *alive, INT n, pk_node_t self, BOOL region_scoped,
                          BOOL (*member)(pk_node_t), pk_node_t *out)
{
    INT m = 0;
    for (INT k = 0; k < n; k++) {
        pk_node_t w = alive[k];
        if (w == self || w < DNODE_MAX) continue;
#ifndef N2_NC_KDW_NO_REGION
        if (region_scoped && !member(w)) continue;
#else
        (void)region_scoped; (void)member;
#endif
        out[m++] = w;
    }
    return m;
}
#endif

#if defined(_TK_HOSTED_LIBC_) && defined(N5_KDDS_TEST)
/* N5-KDDS-WIDE (research/n5-entry.md §18), test builds only: GLOBAL
 * publishes to every node (dst < 0, not REGION) and their sends to wide ids,
 * printed by `kdds` as "[n5-kdds] pubs=P wide=W" (n5_collect.py kdds=1).
 * Read the counts only; no send changes. */
static UW n5_kd_pubs, n5_kd_wide;
/* n5-entry.md §19: receipts of the test topic n5kf/t (`kdds n5pub`), each
 * number 1..64 once: kf_lo 1..20, kf_hi 21..40; a second copy is kf_dup */
static UW n5_kf_lo, n5_kf_hi, n5_kf_dup;
static UB n5_kf_seen[65];
#endif

#if defined(_TK_HOSTED_LIBC_)
#if !defined(N4_NC_FLAT)
/* N4 0x02 (research/n4-hier.md §7): TRUE = the narrow sends of this GLOBAL
 * frame were done the two-stage way; FALSE = send flat as before */
static BOOL n4_pub_global(const KDDS_PKT *pkt, UW *fanout);
#endif

/* one KDDS frame to n, counted as a delivery ([locality], G9: only when
 * pmesh_send handed it to the link layer). Hosted (N4) only: the bare loop
 * below keeps its own inline count, so the bare .text does not move */
/* N4: sends made while passing on someone else's 0x02 (n4_relay_rx) are
 * counted in [locality] like any delivery and ALSO as carried
 * ([n4] carry_near / carry_far), so a reader of one node's own traffic can
 * take them out (run_4node_regions) without the totals hiding them.
 * carry is the caller's own (audit-269: it was a global flag, so a publish of
 * another task made while the rx task was passing a 0x02 on was counted as
 * carried too). The counts are shared by every publishing task and the rx
 * task: pk_nosw.h, the timer may switch in the middle of a ++ */
static UW n4_carry_near, n4_carry_far;

static UW kd_tx(pk_node_t n, const void *buf, UH sz, UB carry)
{
    if (pmesh_send(n, KDDS_PORT, (const UB *)buf, sz) != 0) return 0;
    BOOL far = !region_is_member(n);
    PK_NOSW_ENTER();
#if defined(N5_KDDS_TEST)
    if (n >= DNODE_MAX && !carry) n5_kd_wide++;   /* n5-entry.md §19: my own N4 sends too */
#endif
    kdds_tx_msgs++;
    kdds_tx_bytes += (UW)sz;
    if (far) {
        kdds_tx_cross++;
        kdds_tx_bytes_cross += (UW)sz;
        if (carry) n4_carry_far++;
    } else if (carry) {
        n4_carry_near++;
    }
    PK_NOSW_LEAVE();
    return 1;
}

/* N5-KDDS-WIDE fix (research/n5-kdds-fix.md §2 (b), n5-entry.md §19): the
 * wide peers one N4 stage sends the 0x01 to, out of SWIM's ALIVE wide list.
 * near TRUE (n4_to_region): my region's wide members but self, skip1, skip2.
 * near FALSE (n4_to_far): the far wide ones, only when flat (old_only FALSE):
 * a far wide peer gets it from its own gateway (a wide id is taken to speak
 * N4, n4_speaks_core). Never a narrow id (the loops over 0..DNODE_MAX-1 have
 * those). Pure, for `kdds wide` [n5kf]. */
static INT n4_wide_pick(const pk_node_t *alive, INT n, pk_node_t self, pk_node_t skip1, pk_node_t skip2,
                        BOOL near, BOOL old_only, BOOL (*member)(pk_node_t), pk_node_t *out)
{
    INT m = 0;
    for (INT k = 0; k < n; k++) {
        pk_node_t w = alive[k];
        if (w < DNODE_MAX || w == self || w == skip1 || w == skip2) continue;
#if defined(N5KF_NC_REGION_NARROW)
        if (near) continue;                 /* falsifier: the region stage stays narrow */
#endif
        BOOL mem = member(w);
        if (near ? !mem : (mem || old_only)) continue;
        out[m++] = w;
    }
    return m;
}

/* N5-KDDS-GW-WIDE (n5-entry.md §20): the far wide peers join the nf far narrow
 * ones a gateway's 0x03 is drawn from (kdds_n4_tick); returns the new count.
 * far has room for DNODE_MAX + DREGION_MAX. */
static INT n4_ann_wide(pk_node_t *far, INT nf, const pk_node_t *alive, INT n, pk_node_t self,
                       BOOL (*member)(pk_node_t))
{
#if !defined(N5GW_NC_ANN_NARROW)
    return nf + n4_wide_pick(alive, n, self, PK_NODE_NONE, PK_NODE_NONE, FALSE, FALSE, member, far + nf);
#else
    (void)far; (void)alive; (void)n; (void)self; (void)member;
    return nf;                              /* falsifier: narrow peers only */
#endif
}

/* does c take a 0x02? a narrow id: what SWIM says (bit 3); a wide id: when
 * SWIM holds it ALIVE (wide ids are hosted builds after N2, n5-entry.md §19) */
static BOOL n4_speaks_core(pk_node_t c, BOOL narrow_says, const pk_node_t *alive, INT n)
{
    if (c < DNODE_MAX) return narrow_says;
    for (INT k = 0; k < n; k++) if (alive[k] == c) return TRUE;
    return FALSE;
}

#if !defined(N4_NC_FLAT)
static BOOL n4_speaks(pk_node_t c)
{
    if (c < DNODE_MAX) return swim_peer_speaks_n4(c);
    pk_node_t w[DREGION_MAX];                /* on my stack: many tasks publish */
    INT nw = swim_wide_alive(w, DREGION_MAX);
    return n4_speaks_core(c, FALSE, w, nw);
}
#endif

/* the 0x01 of one N4 stage to the wide peers n4_wide_pick names */
static UW n4_to_wide(const KDDS_PKT *pkt, pk_node_t skip1, pk_node_t skip2, BOOL near, BOOL old_only, UB carry)
{
    pk_node_t w[DREGION_MAX];
    INT nw = swim_wide_alive(w, DREGION_MAX);
    nw = n4_wide_pick(w, nw, drpc_my_node, skip1, skip2, near, old_only, region_is_member, w);
    UW sent = 0;
    for (INT k = 0; k < nw; k++) sent += kd_tx(w[k], pkt, (UH)sizeof(*pkt), carry);
    return sent;
}
#endif

/* dst < 0: 今までどおり (scope の全員)。dst >= 0: 網へは dst の 1 台だけ (N1)。 */
static W kdds_pub_core(W handle, const void *data, W len, INT dst)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX || !kdds_handles[handle].open)
        return E_PAR;
    if (len <= 0 || len > KDDS_DATA_MAX) return E_PAR;

    W tidx = kdds_handles[handle].topic_idx;
    KDDS_TOPIC *t = &kdds_topics[tidx];

    /* トピックデータを更新 (seq をインクリメントして複製判定に使う)
     * pk_nosw.h: the slot is shared; a task switch in the middle of the copy
     * would let another publisher or a reader see half of each */
    PK_NOSW_ENTER();
    KQ_SAVE(tidx);
    kd_memcpy(t->data, data, len);
    t->data_len = (UH)len;
    t->data_seq++;
    PK_NOSW_LEAVE();

    /* 同一トピックの全 subscriber セマフォを signal */
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (h == handle) continue;    /* 自分自身はスキップ */
        if (!kdds_handles[h].open) continue;
        if (kdds_handles[h].topic_idx != tidx) continue;
        if (kdds_handles[h].sub_sem >= 0)
            tk_sig_sem(kdds_handles[h].sub_sem, 1);
    }

    /* 分散モード: 全 ALIVE ノードへ UDP 送信 */
    if (drpc_my_node != 0xFF) {
        KDDS_PKT pkt = { 0 };
        pkt.magic    = KDDS_MAGIC;
        pkt.version  = KDDS_VERSION;
        pkt.type     = KDDS_DATA_PKT;
        pkt.src_node = pk_node_v1(drpc_my_node);
        pkt.data_len = (UH)len;

        INT nlen = kd_strlen(t->name) + 1;
        if (nlen > KDDS_NAME_MAX) nlen = KDDS_NAME_MAX;
        pkt.name_len = (UH)nlen;
        kd_memcpy(pkt.name, t->name, nlen);
        kd_memcpy(pkt.data, data, len);

        /* REGION スコープなら自 region メンバにだけ送る。region_recompute()
         * を一度回し、ループ内は region_is_member() で安く判定する。
         * locality 計測のため region 判定は GLOBAL スコープでも要るので
         * (各配送先が近傍か遠方かを分類する)、常に一度 recompute する。 */
        BOOL region_scoped = (t->scope == KDDS_SCOPE_REGION);
        region_recompute();

        /* G9 (honesty): count DELIVERIES, not attempts. pmesh_send() returns
         * 0 only when the frame was actually handed to the link layer; on a
         * missing route it bumps pmesh_stats.no_route and returns -1. Counting
         * the attempt made fanout report packets that fell into a no_route
         * hole as if they had been sent — a quiet lie about scope reach. */
        UW fanout = 0;
#if defined(_TK_HOSTED_LIBC_) && defined(N5_KDDS_TEST)
        if (dst < 0 && !region_scoped) { PK_NOSW_ENTER(); n5_kd_pubs++; PK_NOSW_LEAVE(); }
#endif
#if defined(_TK_HOSTED_LIBC_)
        BOOL n4_done = FALSE;   /* N5-KDDS-WIDE ②: the N4 stages reached the wide peers */
#endif
#if defined(_TK_HOSTED_LIBC_) && !defined(N4_NC_FLAT)
        /* fanout = this publish's own two-stage sends (N4 §7), counted by the
         * sends themselves: kdds_tx_msgs also moves with other tasks' sends */
        if (dst < 0 && !region_scoped && n4_pub_global(&pkt, &fanout)) {
            n4_done = TRUE;     /* sent */
        } else
#endif
        for (UB n = 0; n < DNODE_MAX; n++) {
            if (n == drpc_my_node) continue;
            if (dst >= 0 && (INT)n != dst) continue;
            if (dst < 0 && region_scoped && !region_is_member(n)) continue;
            if (pmesh_send(n, KDDS_PORT, (const UB *)&pkt, (UH)sizeof(pkt)) == 0) {
                fanout++;
                /* locality 累積: 配送先 n が自 region 外なら「遠方 (cross)」 */
                BOOL cross = !region_is_member(n);
                kdds_tx_msgs++;
                kdds_tx_bytes += (UW)sizeof(pkt);
                if (cross) {
                    kdds_tx_cross++;
                    kdds_tx_bytes_cross += (UW)sizeof(pkt);
                }
            }
        }
#if defined(_TK_HOSTED_LIBC_) && !defined(N2_NC_KDDS_NARROW_ONLY)
        /* N2 (ii)(c): the wide peers SWIM holds ALIVE get the broadcast too,
         * over the one-node PMESH v2 (pmesh_send picks v2 for a wide id and
         * sends only to a reader). kdds_rx does not read the src byte, so the
         * KDDS frame itself stays v1. kdds_pub_to keeps to narrow ids.
         * N5-KDDS-WIDE ② (n5-kdds-fix.md §2 (b)): not after the N4 stages,
         * which reached the wide peers already (-DN5KF_NC_WIDE_FLAT: still) */
#if !defined(N5KF_NC_WIDE_FLAT)
        BOOL wide_direct = !n4_done;
#else
        BOOL wide_direct = TRUE;
#endif
        if (dst < 0 && wide_direct) {
            pk_node_t wide_ids[DREGION_MAX];         /* on my stack: many tasks publish */
            INT nw = swim_wide_alive(wide_ids, DREGION_MAX);
            nw = kdds_wide_pick(wide_ids, nw, drpc_my_node, region_scoped, region_is_member, wide_ids);
            for (INT k = 0; k < nw; k++) {
                pk_node_t w = wide_ids[k];
                if (pmesh_send(w, KDDS_PORT, (const UB *)&pkt, (UH)sizeof(pkt)) == 0) {
                    fanout++;
#if defined(N5_KDDS_TEST)
                    if (!region_scoped) { PK_NOSW_ENTER(); n5_kd_wide++; PK_NOSW_LEAVE(); }
#endif
                    kdds_tx_msgs++;
                    kdds_tx_bytes += (UW)sizeof(pkt);
                    if (!region_is_member(w)) {
                        kdds_tx_cross++;
                        kdds_tx_bytes_cross += (UW)sizeof(pkt);
                    }
                }
            }
        }
#endif
#if defined(_TK_HOSTED_LIBC_)
        (void)n4_done;
#endif
        kdds_last_fanout = fanout;
    } else {
        kdds_last_fanout = 0;
    }

    return 0;
}

W kdds_pub(W handle, const void *data, W len)
{
    return kdds_pub_core(handle, data, len, -1);
}

W kdds_pub_to(W handle, const void *data, W len, pk_node_t dst)
{
    /* 自分・範囲外は網へ送らない (ローカルの更新だけ) */
    INT d = (dst < DNODE_MAX && dst != drpc_my_node) ? (INT)dst : DNODE_MAX;
    return kdds_pub_core(handle, data, len, d);
}

/* ------------------------------------------------------------------ */
/* kdds_sub                                                            */
/* ------------------------------------------------------------------ */

W kdds_sub(W handle, void *buf, W buflen, W timeout_ms)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX || !kdds_handles[handle].open)
        return E_PAR;
    if (!buf || buflen <= 0) return E_PAR;

    W tidx = kdds_handles[handle].topic_idx;
    KDDS_TOPIC *t = &kdds_topics[tidx];
    ID sem = kdds_handles[handle].sub_sem;

    /*
     * RELIABLE / LATEST_ONLY: データが既にあれば即時返却する。
     * BEST_EFFORT: 次の pub まで待つ。
     */
    if (t->qos != KDDS_QOS_BEST_EFFORT && t->data_len > 0) {
        PK_NOSW_ENTER();                       /* pk_nosw.h: see kdds_pub */
        W copy = t->data_len < buflen ? t->data_len : buflen;
        kd_memcpy(buf, t->data, copy);
        PK_NOSW_LEAVE();
        return copy;
    }

    /* セマフォで次の pub を待つ */
    TMO tmo = (timeout_ms < 0) ? TMO_FEVR : (TMO)timeout_ms;
    ER  er  = tk_wai_sem(sem, 1, tmo);
    if (er != E_OK) return (W)er;

    /* データをコピーして返す */
    PK_NOSW_ENTER();
    W copy = t->data_len < buflen ? t->data_len : (W)buflen;
    kd_memcpy(buf, t->data, copy);
    PK_NOSW_LEAVE();
    return copy;
}

#ifdef _TK_HOSTED_LIBC_
/* R-KDDSQ stage 1: the oldest message this handle has not read (from the
 * ring or the slot), or 0 when there is none. Never waits. The first call
 * starts the handle's reading at the slot's current message. */
W kdds_sub_next(W handle, void *buf, W buflen)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX || !kdds_handles[handle].open) return E_PAR;
    if (!buf || buflen <= 0) return E_PAR;
    W tidx = kdds_handles[handle].topic_idx;
    KDDS_TOPIC *t = &kdds_topics[tidx];
    W got = 0;
    PK_NOSW_ENTER();
    if (!kq_on[handle]) {
        kq_on[handle] = 1;
        kq_seq[handle] = (UH)(kq_tseq[tidx] - (t->data_len > 0 ? 1 : 0));
    }
    UH last = kq_seq[handle], best = 0;
    const UB *src = 0; UH slen = 0;
    for (INT i = 0; i < KDDS_Q_N; i++) {
        const KDDS_QSLOT *q = &kq_ring[i];
        if (!q->used || q->tidx != tidx || !kq_after(q->seq, last)) continue;
        UH d = (UH)(q->seq - last);
        if (!src || d < best) { best = d; src = q->data; slen = q->len; }
    }
    if (t->data_len > 0 && kq_after(kq_tseq[tidx], last)) {
        UH d = (UH)(kq_tseq[tidx] - last);
        if (!src || d < best) { best = d; src = t->data; slen = t->data_len; }
    }
    if (src) {
        got = slen < buflen ? slen : buflen;
        kd_memcpy(buf, src, got);
        kq_seq[handle] = (UH)(last + best);
    }
    PK_NOSW_LEAVE();
    return got;
}
#endif

/* ------------------------------------------------------------------ */
/* kdds_close                                                          */
/* ------------------------------------------------------------------ */

void kdds_close(W handle)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX) return;

    PK_NOSW_ENTER();                           /* 確保 (kdds_open_core) と対 */
    if (!kdds_handles[handle].open) { PK_NOSW_LEAVE(); return; }

    /* セマフォを削除 */
    if (kdds_handles[handle].sub_sem >= 0) {
        tk_del_sem(kdds_handles[handle].sub_sem);
        kdds_handles[handle].sub_sem = -1;
    }

    W tidx = kdds_handles[handle].topic_idx;
    kdds_handles[handle].owner = 0;
    kdds_handles[handle].open = 0;

    /* このトピックを参照するハンドルが他になければトピックスロットも解放 */
    BOOL still_used = FALSE;
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (kdds_handles[h].open && kdds_handles[h].topic_idx == tidx) {
            still_used = TRUE;
            break;
        }
    }
    if (!still_used && !(kdds_slot_hook && kdds_slot_hook(tidx, KDDS_SLOT_CLOSED))) kdds_topics[tidx].open = 0;
    PK_NOSW_LEAVE();
}

/* ------------------------------------------------------------------ */
/* kdds_set_owner / kdds_close_by_owner / kdds_handle_count           */
/*                                                                     */
/* KDDS-HANDLE-LEAK fix (wave-56, found during the kill-churn x86      */
/* work): a ring3 daemon (e.g. /infer_d.elf) opens "ai/req"+"ai/rsp"  */
/* each life via SYS_TOPIC_OPEN, but its kill/teardown                 */
/* (dproc_kill_by_name -> user_proc_teardown) never closed those       */
/* kdds handles.  The dying task vanished while its handle slots       */
/* stayed open; >~200 kill/respawn cycles exhausted KDDS_HANDLE_MAX    */
/* ("cannot open ai/rsp") and a downstream #DE.                        */
/*                                                                     */
/* The mechanism: tag each handle with the owning task id at           */
/* SYS_TOPIC_OPEN, then sweep-close all of a dying task's handles at   */
/* user_proc_teardown.  owner==0 (MIN_TSKID==1, so 0 is never a valid  */
/* task) marks kernel-internal handles (dproc/dkva/world/pfs/...) —    */
/* those are NEVER swept, because a real teardown always passes a      */
/* tid>=1 and the per-handle match requires owner==tid.                */
/* ------------------------------------------------------------------ */

void kdds_set_owner(W handle, ID tid)
{
    if (handle < 0 || handle >= KDDS_HANDLE_MAX) return;
    if (!kdds_handles[handle].open) return;
    if (tid <= 0) return;   /* 0/負は所有者なしのまま (掃き出し対象外) */
    kdds_handles[handle].owner = tid;
}

INT kdds_close_by_owner(ID tid)
{
    if (tid <= 0) return 0;   /* カーネル所有 (owner==0) は決して掃かない */
    INT closed = 0;
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (!kdds_handles[h].open) continue;
        if (kdds_handles[h].owner != tid) continue;
        kdds_close(h);   /* sem 削除 + owner クリア + 必要ならトピック解放 */
        closed++;
    }
    if (closed > 0) {
        kd_puts("[kdds] teardown closed "); kd_putdec((UW)closed);
        kd_puts(" handle(s) of tid="); kd_putdec((UW)tid);
        kd_puts("\r\n");
    }
    return closed;
}

INT kdds_handle_count(void)
{
    INT n = 0;
    for (W h = 0; h < KDDS_HANDLE_MAX; h++)
        if (kdds_handles[h].open) n++;
    return n;
}

/* ------------------------------------------------------------------ */
/* kdds_rx — リモートノードからのデータ受信                           */
/* ------------------------------------------------------------------ */

#if defined(_TK_HOSTED_LIBC_)
/* ------------------------------------------------------------------ */
/* N4 gateways learn of each other (research/n4-gw.md). A gateway (its  */
/* region's coordinator) sends a small 0x03 frame every N4_GW_PERIOD_MS */
/* to k random far peers that speak N4 (SWIM bit 3, or an alive wide id: */
/* n4_ann_wide, -DN5GW_NC_ANN_NARROW leaves them out); an ordinary node  */
/* passes a 0x03 it receives to its own gateway (a near send); a        */
/* gateway keeps the sender in its table and answers a new one directly.*/
/* A row not heard for N4_GW_STALE_MS is "far, unknown", never DEAD.     */
/* Old nodes drop the frame (shorter than KDDS_PKT). Hosted only.       */
/* -DN4_NC_GW_NOFWD: an ordinary node does not pass it on (G3 red).     */
/* ------------------------------------------------------------------ */
#define KDDS_GW_PKT      0x03
#define N4_GW_MAX        16
#define N4_GW_KNOWN      8
#define N4_GW_PERIOD_MS  10000
#define N4_GW_STALE_MS   30000
#define N4_GW_K          3
typedef struct {
    UW   magic;                    /* KDDS_MAGIC                         */
    UB   version;                  /* KDDS_VERSION                       */
    UB   type;                     /* KDDS_GW_PKT                        */
    pk_node8_t src_node;
    UB   _pad;
    UH   gw;                       /* the announcing gateway             */
    UH   nknown;                   /* rows of known[] in use             */
    UH   known[N4_GW_KNOWN];       /* gateways it heard of (not used yet)*/
} __attribute__((packed)) N4_GW_PKT;
static struct { pk_node_t id; UW heard; UB used; } n4_gw[N4_GW_MAX];
static UW n4_ann_tx, n4_ann_far, n4_ann_fwd, n4_ann_rx, n4_last, n4_rng;

static UW n4_now(void) { SYSTIM t; tk_get_otm(&t); return t.lo; }

/* The [locality] counters count topic deliveries (the fanout of kdds_pub)
 * and the live gates bound them (run_4node_regions (a): far <= 10; with
 * these frames in them it read 9 against master's 6). An announcement is a
 * control frame, counted on its own line ([n4] ann_far) instead: not hidden,
 * not mixed into the topic traffic. */
static void n4_send(pk_node_t to, const N4_GW_PKT *p)
{
    if (pmesh_send(to, KDDS_PORT, (const UB *)p, (UH)sizeof(*p)) != 0) return;
    if (!region_is_member(to)) n4_ann_far++;
}

static void n4_fill(N4_GW_PKT *p)
{
    for (UW i = 0; i < sizeof(*p); i++) ((UB *)p)[i] = 0;
    p->magic = KDDS_MAGIC; p->version = KDDS_VERSION; p->type = KDDS_GW_PKT;
    p->src_node = pk_node_v1(drpc_my_node);
    p->gw = (UH)drpc_my_node;
    UH n = 0;
    UW now = n4_now();
    for (INT i = 0; i < N4_GW_MAX && n < N4_GW_KNOWN; i++)
        if (n4_gw[i].used && now - n4_gw[i].heard < N4_GW_STALE_MS) p->known[n++] = (UH)n4_gw[i].id;
    p->nknown = n;
}

static BOOL n4_i_am_gateway(void)
{
    region_recompute();
    return (drpc_my_node != 0xFF && region_coordinator() == drpc_my_node) ? TRUE : FALSE;
}

/* returns TRUE if gw was not in the table */
static BOOL n4_gw_heard(pk_node_t gw)
{
    UW now = n4_now();
    INT freei = -1, oldest = 0;
    for (INT i = 0; i < N4_GW_MAX; i++) {
        if (n4_gw[i].used && n4_gw[i].id == gw) { n4_gw[i].heard = now; return FALSE; }
        if (!n4_gw[i].used && freei < 0) freei = i;
        if (n4_gw[i].used && now - n4_gw[i].heard > now - n4_gw[oldest].heard) oldest = i;
    }
    INT s = freei >= 0 ? freei : oldest;
    n4_gw[s].id = gw; n4_gw[s].heard = now; n4_gw[s].used = 1;
    return TRUE;
}

/* called from mind_net_task every tick (hosted) */
void kdds_n4_tick(void)
{
    if (drpc_my_node == 0xFF) return;
    UW now = n4_now();
    if (n4_last != 0 && now - n4_last < N4_GW_PERIOD_MS) return;
    n4_last = now ? now : 1;
    if (!n4_i_am_gateway()) return;
    static pk_node_t far[DNODE_MAX + DREGION_MAX], wide[DREGION_MAX];
    INT nf = 0;
    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node || region_is_member(n)) continue;
        if (swim_peer_speaks_n4(n)) far[nf++] = n;
    }
    nf = n4_ann_wide(far, nf, wide, swim_wide_alive(wide, DREGION_MAX), drpc_my_node, region_is_member);
    if (n4_rng == 0) n4_rng = 0x9E3779B9u ^ (UW)drpc_my_node;
    N4_GW_PKT p; n4_fill(&p);
    for (INT k = 0; k < N4_GW_K && nf > 0; k++) {
        n4_rng = n4_rng * 1103515245u + 12345u;
        INT j = (INT)((n4_rng >> 8) % (UW)nf);
        n4_send(far[j], &p); n4_ann_tx++;
        far[j] = far[--nf];                    /* k distinct peers */
    }
}

static void n4_rx(pk_node_t src, const N4_GW_PKT *p)
{
    n4_ann_rx++;
    if (p->gw == (UH)drpc_my_node) return;
    if (n4_i_am_gateway()) {
        if (n4_gw_heard((pk_node_t)p->gw)) {       /* a new gateway: answer it */
            N4_GW_PKT a; n4_fill(&a);
            n4_send((pk_node_t)p->gw, &a); n4_ann_tx++;
        }
        return;
    }
#if !defined(N4_NC_GW_NOFWD)
    pk_node_t c = region_coordinator();
    if (c != drpc_my_node && c != (pk_node_t)p->gw && c != src) {
        n4_send(c, p); n4_ann_fwd++;
    }
#else
    (void)src;
#endif
}

/* ------------------------------------------------------------------ */
/* N4 0x02: the two-stage GLOBAL (research/n4-hier.md §7).              */
/* An ordinary node whose gateway speaks N4 sends the 0x01 frame to its */
/* own region and a 0x02 (hop 0) to the gateway. Any receiver of a 0x02 */
/* takes it once per (origin, seq): it delivers it here, hands hop >= 1 */
/* to its own region as 0x01, and while hop < N4_HOP_MAX passes it on   */
/* to the gateways it knows (not the sender, not the origin): a flood   */
/* between gateways with a window, so a gateway another one does not    */
/* know of is still reached. A gateway with an empty table, or whose    */
/* own gateway does not speak N4, sends flat (the safe side). The 0x02  */
/* between gateways lists those it was sent to (N4_RELAY_VIA), so only  */
/* one the list lacks gets it again (-DN5GW_NC_NO_VIA: all do). Far nodes */
/* without bit 3 (old) get the 0x01 straight from the origin's gateway. */
/* -DN4_NC_FLAT: the publisher sends flat (H1 red); -DN4_NC_NO_DEDUP:   */
/* the window is not read, a repeat is passed on again (H2n red).       */
/* ------------------------------------------------------------------ */
#define KDDS_RELAY_PKT  0x02
#define N4_HOP_MAX      3
#define N4_WIN          32
typedef struct {
    UW   magic;                    /* KDDS_MAGIC                         */
    UB   version;                  /* KDDS_VERSION                       */
    UB   type;                     /* KDDS_RELAY_PKT (old nodes drop it) */
    pk_node8_t src_node;
    UB   hop;                      /* 0 = to the origin's gateway        */
    UH   orig;                     /* the publishing node                */
    UH   seq;                      /* its publish number                 */
    KDDS_PKT inner;                /* the 0x01 frame, unchanged          */
} __attribute__((packed)) N4_RELAY_PKT;
/* N5-KDDS-GW-WIDE (n5-entry.md §20): between gateways the 0x02 carries the
 * gateways it was already sent to, so they do not flood each other. Sent cut
 * to nvia entries; a node from before reads only the N4_RELAY_PKT part. */
#define N4_VIA_MAX      32
typedef struct {
    N4_RELAY_PKT r;
    UH   nvia;
    UH   via[N4_VIA_MAX];
} __attribute__((packed)) N4_RELAY_VIA;
static struct { UH orig, seq; UB fwd, used; } n4_win[N4_WIN];
static UW n4_win_next, n4_rel_tx, n4_rel_own, n4_rel_rx, n4_rel_dup, n4_fwd_max;  /* own: not carried */

/* pk_nosw.h: the window, n4_seq and the counts below are shared by every
 * task that publishes a GLOBAL (dkva, dtr, pfs_repl, moe, cradle_net, ...)
 * and the rx task (n4_relay_rx); audit-269 found them outside any region.
 * The frames themselves live on each caller's stack. */

/* the window slot of (orig, seq), or a new one (oldest replaced); the look
 * and the take are one region, so two tasks cannot both see it fresh */
static INT n4_win_find(UH orig, UH seq, BOOL *fresh)
{
    INT s = -1;
    PK_NOSW_ENTER();
    for (INT i = 0; i < N4_WIN; i++)
        if (n4_win[i].used && n4_win[i].orig == orig && n4_win[i].seq == seq) { s = i; break; }
    if (s >= 0) {
        *fresh = FALSE;
    } else {
        s = (INT)(n4_win_next++ % N4_WIN);
        n4_win[s].orig = orig; n4_win[s].seq = seq; n4_win[s].fwd = 0; n4_win[s].used = 1;
        *fresh = TRUE;
    }
    PK_NOSW_LEAVE();
    return s;
}

/* one more pass-on of (orig, seq); not counted if its slot was taken by a
 * newer frame in the meantime */
static void n4_note_fwd(INT s, UH orig, UH seq)
{
    PK_NOSW_ENTER();
    if (n4_win[s].used && n4_win[s].orig == orig && n4_win[s].seq == seq) {
        if (n4_win[s].fwd < 255) n4_win[s].fwd++;
        if (n4_win[s].fwd > n4_fwd_max) n4_fwd_max = n4_win[s].fwd;
    }
    PK_NOSW_LEAVE();
}

static void n4_count(UW *c)
{
    PK_NOSW_ENTER();
    (*c)++;
    PK_NOSW_LEAVE();
}

/* the 0x01 to my region (not me, not skip1/skip2); count sent */
static UW n4_to_region(const KDDS_PKT *pkt, pk_node_t skip1, pk_node_t skip2, UB carry)
{
    UW sent = 0;
    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node || n == skip1 || n == skip2 || !region_is_member(n)) continue;
        sent += kd_tx(n, pkt, (UH)sizeof(*pkt), carry);
    }
    return sent + n4_to_wide(pkt, skip1, skip2, TRUE, FALSE, carry);   /* N5-KDDS-WIDE ① */
}

/* the 0x01 to far nodes: every far one (flat), or only those without bit 3 */
static UW n4_to_far(const KDDS_PKT *pkt, BOOL old_only, UB carry)
{
    UW sent = 0;
    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node || region_is_member(n)) continue;
        if (old_only && swim_peer_speaks_n4(n)) continue;
        sent += kd_tx(n, pkt, (UH)sizeof(*pkt), carry);
    }
    /* N5-KDDS-WIDE: a far wide peer only when flat (else its own gateway) */
    return sent + n4_to_wide(pkt, PK_NODE_NONE, PK_NODE_NONE, FALSE, old_only, carry);
}

/* the list of a received 0x02 of len bytes into v; none (a node from before),
 * too long, or not all there = an empty list: it is flooded as before */
static void n4_via_read(N4_RELAY_VIA *v, const N4_RELAY_PKT *p, UH len)
{
    const N4_RELAY_VIA *q = (const N4_RELAY_VIA *)p;
    const UW head = sizeof(v->r) + sizeof(v->nvia);
    v->nvia = 0;
    if (len < head || q->nvia > N4_VIA_MAX || len < head + (UW)q->nvia * sizeof(UH)) return;
    for (UH i = 0; i < q->nvia; i++) v->via[i] = q->via[i];
    v->nvia = q->nvia;
}

/* to: the gateways out of my fresh ones that this 0x02 still has to go to (not
 * me, skip1, skip2, nor on the list it came with: via, *nv); then I and they
 * join the list (what fits: a gateway left off it may get a second copy, which
 * its window drops). Pure, for `kdds wide` [n5via]. */
static INT n4_via_next(const pk_node_t *fresh, INT nf, pk_node_t self, pk_node_t skip1, pk_node_t skip2,
                       UH *via, INT *nv, pk_node_t *to)
{
    INT m = 0, n = *nv;
#if defined(N5GW_NC_NO_VIA)
    n = 0;                                  /* falsifier: no list, gateways flood */
#endif
    for (INT i = 0; i < nf; i++) {
        pk_node_t g = fresh[i];
        BOOL had = (g == self || g == skip1 || g == skip2) ? TRUE : FALSE;
        for (INT k = 0; k < n && !had; k++) if (via[k] == (UH)g) had = TRUE;
        if (!had) to[m++] = g;
    }
#if !defined(N5GW_NC_NO_VIA)
    BOOL me = FALSE;
    for (INT k = 0; k < n; k++) if (via[k] == (UH)self) me = TRUE;
    if (!me && n < N4_VIA_MAX) via[n++] = (UH)self;
    for (INT i = 0; i < m && n < N4_VIA_MAX; i++) via[n++] = (UH)to[i];
#endif
    *nv = n;
    return m;
}

/* the 0x02 at hop to every fresh gateway I know but skip1/skip2; count sent */
static UW n4_to_gateways(N4_RELAY_VIA *v, UB hop, pk_node_t skip1, pk_node_t skip2, UB carry)
{
    UW now = n4_now(), sent = 0;
    pk_node_t fresh[N4_GW_MAX], to[N4_GW_MAX];
    INT nf = 0, nv = v->nvia;
    UH via[N4_VIA_MAX];                      /* v is packed: no pointer into it */
    v->r.hop = hop; v->r.src_node = pk_node_v1(drpc_my_node);
    for (INT i = 0; i < N4_GW_MAX; i++) {
        pk_node_t g = n4_gw[i].id;
        if (!n4_gw[i].used || now - n4_gw[i].heard >= N4_GW_STALE_MS || region_is_member(g)) continue;
        fresh[nf++] = g;
    }
    for (INT i = 0; i < nv; i++) via[i] = v->via[i];
    INT m = n4_via_next(fresh, nf, drpc_my_node, skip1, skip2, via, &nv, to);
    for (INT i = 0; i < nv; i++) v->via[i] = via[i];
    v->nvia = (UH)nv;
    for (INT i = 0; i < m; i++) {
        if (kd_tx(to[i], v, (UH)(sizeof(v->r) + sizeof(v->nvia) + (UW)nv * sizeof(UH)), carry)) {
            sent++; n4_count(&n4_rel_tx); if (!carry) n4_count(&n4_rel_own);
        }
    }
    return sent;
}

static UW n4_gw_fresh(void)
{
    UW now = n4_now(), n = 0;
    for (INT i = 0; i < N4_GW_MAX; i++)
        if (n4_gw[i].used && now - n4_gw[i].heard < N4_GW_STALE_MS && !region_is_member(n4_gw[i].id)) n++;
    return n;
}

#if !defined(N4_NC_FLAT)
static UH n4_seq;                              /* my publish number */
static UB n4_seq_set;
IMPORT int sign_entropy(unsigned char *out, int n);
/* The first number is random: receivers remember (orig, seq) without an age, so
 * a node back after a short run that starts at 1 again has its first frames
 * dropped as copies of the old ones. */
static UH n4_seq_first(void)
{
    UH s;
    if (!sign_entropy((unsigned char *)&s, (int)sizeof s)) s = (UH)n4_now();
    return s;
}
static void n4_wrap(N4_RELAY_VIA *v, const KDDS_PKT *pkt)
{
    N4_RELAY_PKT *r = &v->r;
    for (UW i = 0; i < sizeof(*v); i++) ((UB *)v)[i] = 0;
    r->magic = KDDS_MAGIC; r->version = KDDS_VERSION; r->type = KDDS_RELAY_PKT;
    r->orig = (UH)drpc_my_node;
    UH first = n4_seq_set ? 0 : n4_seq_first();
    PK_NOSW_ENTER();                 /* two publishers must not share a seq */
    if (!n4_seq_set) { n4_seq = first; n4_seq_set = 1; }
    r->seq = ++n4_seq;
    PK_NOSW_LEAVE();
    kd_memcpy(&r->inner, pkt, (W)sizeof(*pkt));
}

/* *fanout: this publish's own sends (left alone when FALSE = nothing sent) */
static BOOL n4_pub_global(const KDDS_PKT *pkt, UW *fanout)
{
    /* N5-KDDS-WIDE ③: a wide publisher too (it was "N4 starts on narrow ids") */
    pk_node_t c = region_coordinator();
    N4_RELAY_VIA v;                  /* on my stack: publishers run in many tasks */
    UW sent = 0;
    if (c == drpc_my_node) {                         /* I am the gateway  */
        if (n4_gw_fresh() == 0) return FALSE;        /* nobody known: flat */
        n4_wrap(&v, pkt);
        BOOL fresh; INT s = n4_win_find(v.r.orig, v.r.seq, &fresh);
        sent += n4_to_region(pkt, PK_NODE_NONE, PK_NODE_NONE, 0);
        UW g = n4_to_gateways(&v, 1, PK_NODE_NONE, PK_NODE_NONE, 0);
        if (g) n4_note_fwd(s, v.r.orig, v.r.seq);
        sent += g;
        sent += n4_to_far(pkt, TRUE, 0);             /* old far nodes     */
        *fanout = sent;
        return TRUE;
    }
    if (c == PK_NODE_NONE || !n4_speaks(c)) return FALSE;   /* ③: a wide gateway too */
    n4_wrap(&v, pkt);
    sent += n4_to_region(pkt, c, PK_NODE_NONE, 0);
    v.r.hop = 0; v.r.src_node = pk_node_v1(drpc_my_node);
    if (kd_tx(c, &v.r, (UH)sizeof(v.r), 0)) { sent++; n4_count(&n4_rel_tx); n4_count(&n4_rel_own); }
    *fanout = sent;
    return TRUE;
}
#endif

static void n4_relay_rx(pk_node_t src, const N4_RELAY_PKT *p, UH len)
{
    n4_count(&n4_rel_rx);
    if (p->inner.magic != KDDS_MAGIC || p->inner.type != KDDS_DATA_PKT) return;
    if (p->orig == (UH)drpc_my_node) { n4_count(&n4_rel_dup); return; }   /* my own, back */
    BOOL fresh; INT s = n4_win_find(p->orig, p->seq, &fresh);
#if !defined(N4_NC_NO_DEDUP)
    if (!fresh) { n4_count(&n4_rel_dup); return; }
#else
    if (!fresh) n4_count(&n4_rel_dup);               /* counted, not dropped */
#endif
    if (fresh) kdds_rx(src, KDDS_PORT, (const UB *)&p->inner, (UH)sizeof(p->inner));
    /* every send below is carried for someone else (carry = 1) */
    pk_node_t orig = (pk_node_t)p->orig;
    if (p->hop >= 1) (void)n4_to_region(&p->inner, orig, src, 1);
    if (p->hop < N4_HOP_MAX) {
        N4_RELAY_VIA v;                              /* on my stack */
        kd_memcpy(&v.r, p, (W)sizeof(v.r));
        n4_via_read(&v, p, len);
        UW sent = n4_to_gateways(&v, (UB)(p->hop + 1), src, orig, 1);
        if (p->hop == 0) {
            if (n4_gw_fresh() == 0) (void)n4_to_far(&p->inner, FALSE, 1);   /* flat */
            else (void)n4_to_far(&p->inner, TRUE, 1);                       /* old  */
            sent++;
        }
        if (sent) n4_note_fwd(s, p->orig, p->seq);
    }
}

static void n4_list(void)
{
    UW now = n4_now();
    kd_puts("[n4] gateway="); kd_puts(n4_i_am_gateway() ? "yes" : "no");
    kd_puts(" gw=");
    INT any = 0;
    for (INT i = 0; i < N4_GW_MAX; i++) {
        if (!n4_gw[i].used) continue;
        if (any) kd_puts(",");
        kd_putdec((UW)n4_gw[i].id);
        if (now - n4_gw[i].heard >= N4_GW_STALE_MS) kd_puts("?");   /* far, unknown */
        any = 1;
    }
    if (!any) kd_puts("-");
    kd_puts(" ann_tx="); kd_putdec(n4_ann_tx);
    kd_puts(" ann_far="); kd_putdec(n4_ann_far);
    kd_puts(" ann_fwd="); kd_putdec(n4_ann_fwd);
    kd_puts(" ann_rx="); kd_putdec(n4_ann_rx);
    kd_puts(" relay_tx="); kd_putdec(n4_rel_tx);
    kd_puts(" relay_own="); kd_putdec(n4_rel_own);
    kd_puts(" relay_rx="); kd_putdec(n4_rel_rx);
    kd_puts(" dup="); kd_putdec(n4_rel_dup);
    kd_puts(" fwd_max="); kd_putdec(n4_fwd_max);
    kd_puts(" carry_near="); kd_putdec(n4_carry_near);
    kd_puts(" carry_far="); kd_putdec(n4_carry_far);
    kd_puts("\r\n");
}
#endif

void kdds_rx(pk_node_t src_node, UH dst_port, const UB *data, UH len)
{
    (void)src_node; (void)dst_port;
#if defined(_TK_HOSTED_LIBC_)
    if (len >= (UH)sizeof(N4_GW_PKT) && len < (UH)sizeof(KDDS_PKT)) {
        const N4_GW_PKT *g = (const N4_GW_PKT *)data;
        if (g->magic == KDDS_MAGIC && g->version == KDDS_VERSION && g->type == KDDS_GW_PKT)
            n4_rx(src_node, g);
        return;
    }
    if (len >= (UH)sizeof(N4_RELAY_PKT)) {
        const N4_RELAY_PKT *r = (const N4_RELAY_PKT *)data;
        if (r->magic == KDDS_MAGIC && r->version == KDDS_VERSION && r->type == KDDS_RELAY_PKT)
            n4_relay_rx(src_node, r, len);
        if (r->type == KDDS_RELAY_PKT) return;
    }
#endif
    if (len < (UH)sizeof(KDDS_PKT)) return;

    const KDDS_PKT *pkt = (const KDDS_PKT *)data;
    if (pkt->magic != KDDS_MAGIC || pkt->version != KDDS_VERSION) return;
    if (pkt->type  != KDDS_DATA_PKT) return;
    if (pkt->data_len == 0 || pkt->data_len > KDDS_DATA_MAX) return;
    /* a name without its NUL would be cut when stored and never be found
     * again: every such frame would take one more topic */
    INT nul = 0;
    while (nul < KDDS_NAME_MAX && pkt->name[nul]) nul++;
    if (nul == KDDS_NAME_MAX) return;
#if defined(_TK_HOSTED_LIBC_) && defined(N5_KDDS_TEST)
    if (pkt->data_len >= 2 && kd_streq(pkt->name, "n5kf/t")) {
        UW s = (UW)pkt->data[0] | ((UW)pkt->data[1] << 8);
        PK_NOSW_ENTER();
        if (s >= 1 && s <= 64) {
            if (n5_kf_seen[s]) n5_kf_dup++;
            else { n5_kf_seen[s] = 1; if (s <= 20) n5_kf_lo++; else if (s <= 40) n5_kf_hi++; }
        }
        PK_NOSW_LEAVE();
    }
#endif

    /* トピックを検索 (なければ作成)。スコープは送信側でのみ強制されるので
     * 受信側は GLOBAL で「作る」— だが既存トピックのスコープは触らない。
     * (以前は find_or_create が既存スロットのスコープも GLOBAL に上書きして
     *  いた: REGION スコープで開いた pfs/ann 等が、最初の受信パケットで
     *  こっそり GLOBAL 配送へ昇格してしまい、region 局所性が壊れていた。) */
    PK_NOSW_ENTER();                           /* pk_nosw.h: see kdds_pub */
    W tidx = topic_find(pkt->name);
    if (tidx < 0)
        tidx = topic_find_or_create(pkt->name, KDDS_QOS_LATEST_ONLY,
                                    KDDS_SCOPE_GLOBAL, FALSE);
    if (tidx < 0) { PK_NOSW_LEAVE(); return; }

    KDDS_TOPIC *t = &kdds_topics[tidx];
    KQ_SAVE(tidx);
    kd_memcpy(t->data, pkt->data, pkt->data_len);
    t->data_len = pkt->data_len;
    PK_NOSW_LEAVE();

    /* ローカルの subscriber を起こす */
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (!kdds_handles[h].open) continue;
        if (kdds_handles[h].topic_idx != tidx) continue;
        if (kdds_handles[h].sub_sem >= 0)
            tk_sig_sem(kdds_handles[h].sub_sem, 1);
    }
}

/* ------------------------------------------------------------------ */
/* kdds_init                                                           */
/* ------------------------------------------------------------------ */

void kdds_init(void)
{
    for (W i = 0; i < KDDS_TOPIC_MAX; i++)  kdds_topics[i].open  = 0;
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        kdds_handles[h].open      = 0;
        kdds_handles[h].sub_sem   = -1;
        kdds_handles[h].topic_idx = -1;
        kdds_handles[h].owner     = 0;
    }
    pmesh_bind(KDDS_PORT, kdds_rx);
    kd_puts("[kdds] K-DDS ready  port=7376\r\n");
}

/* ------------------------------------------------------------------ */
/* kdds_topic_drop — トピックスロットと、それを指す全ハンドルを閉じる  */
/* (ローカル削除と replica.c の tombstone 受信で共通)                  */
/* ------------------------------------------------------------------ */

void (*kdds_drop_hook)(const char *name);   /* x86 persist.c: its file goes too */

void kdds_topic_drop(W tidx)
{
    if (tidx < 0 || tidx >= KDDS_TOPIC_MAX) return;
    if (kdds_drop_hook) kdds_drop_hook(kdds_topics[tidx].name);
    /* 対応するハンドルを全て閉じる (KDDS-DELCLUSTER, external audit
     * 2026-06-13: 以前はループ本体が空でハンドルが開きっぱなしで漏れていた)。
     * kdds_close と同じ後始末: subscriber セマフォを削除し、スロットを解放。
     * 1 つの区間: 途中で空いたスロットを取った新しいハンドルを壊さない。 */
    PK_NOSW_ENTER();
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (!kdds_handles[h].open) continue;
        if (kdds_handles[h].topic_idx != tidx) continue;
        /* topic_idx は残す: 他ノードの tombstone は net タスクから来るので、open を
         * 見た直後に切り替わった publisher が kdds_topics[-1] に書いてしまう */
        kdds_handles[h].open  = 0;
        kdds_handles[h].owner = 0;
        if (kdds_handles[h].sub_sem >= 0) {
            tk_del_sem(kdds_handles[h].sub_sem);
            kdds_handles[h].sub_sem = -1;
        }
    }
    /* 全ハンドルを閉じたのでトピックスロットを解放する */
    if (kdds_slot_hook && kdds_topics[tidx].open) kdds_slot_hook(tidx, KDDS_SLOT_DROP);
    kdds_topics[tidx].open = 0;
    PK_NOSW_LEAVE();
}

/* ------------------------------------------------------------------ */
/* kdds_delete_cluster — トピックをローカル削除 + 全ノードへ tombstone */
/* ------------------------------------------------------------------ */

void kdds_delete_cluster(const char *name)
{
    /* 削除対象トピックのインデックスを先に確定する。slot を閉じる前に
     * 捕まえておくことで、ハンドルを topic_idx で正確に判定できる
     * (名前再検索は slot を閉じた後だと一致しなくなる)。 */
    W dead_tidx = -1;
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        if (!kdds_topics[i].open) continue;
        if (!kd_streq(kdds_topics[i].name, name)) continue;
        dead_tidx = i;
        break;
    }

    if (dead_tidx >= 0) kdds_topic_drop(dead_tidx);

    kd_puts("[kdds] delete cluster: \""); kd_puts(name); kd_puts("\"\r\n");

    /* 分散モードなら tombstone をゴシップする */
    if (drpc_my_node != 0xFF)
        replica_tombstone(name);
}

/* ------------------------------------------------------------------ */
/* kdds_list — シェル `topic list` コマンド用                         */
/* ------------------------------------------------------------------ */

static const char *qos_str(UB qos)
{
    switch (qos) {
    case KDDS_QOS_RELIABLE:    return "RELIABLE  ";
    case KDDS_QOS_LATEST_ONLY: return "LATEST    ";
    default:                   return "BEST_EFF  ";
    }
}

void kdds_list(void)
{
    kd_puts("[topics]  IDX  Name                             QoS        Data(B)\r\n");
    BOOL any = FALSE;
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        if (!kdds_topics[i].open) continue;
        any = TRUE;
        kd_puts("          "); kd_putdec((UW)i);
        kd_puts("    "); kd_puts(kdds_topics[i].name);
        /* パディング */
        INT pad = 33 - kd_strlen(kdds_topics[i].name);
        for (INT p = 0; p < pad; p++) kd_puts(" ");
        kd_puts(qos_str(kdds_topics[i].qos));
        kd_puts("  "); kd_putdec(kdds_topics[i].data_len);
        kd_puts("\r\n");
    }
    if (!any) kd_puts("  (トピックなし)\r\n");

    /* locality 計測カウンタ (wave-12 F隊 / G25) — harness が grep して
     * 推論前後の差分を取る。near = 同 region 宛, far = 異 region 宛。 */
    kd_puts("[locality] tx_msgs=");  kd_putdec(kdds_tx_msgs);
    kd_puts(" far_msgs=");           kd_putdec(kdds_tx_cross);
    kd_puts(" near_msgs=");          kd_putdec(kdds_tx_msgs - kdds_tx_cross);
    kd_puts(" tx_bytes=");           kd_putdec(kdds_tx_bytes);
    kd_puts(" far_bytes=");          kd_putdec(kdds_tx_bytes_cross);
    kd_puts(" near_bytes=");         kd_putdec(kdds_tx_bytes - kdds_tx_bytes_cross);
    kd_puts("\r\n");
#if defined(_TK_HOSTED_LIBC_) && defined(N5_KDDS_TEST)
    kd_puts("[n5-kdds] pubs="); kd_putdec(n5_kd_pubs);
    kd_puts(" wide=");          kd_putdec(n5_kd_wide);
    kd_puts(" kf_lo=");         kd_putdec(n5_kf_lo);
    kd_puts(" kf_hi=");         kd_putdec(n5_kf_hi);
    kd_puts(" kf_dup=");        kd_putdec(n5_kf_dup);
    kd_puts("\r\n");
#endif
#if defined(_TK_HOSTED_LIBC_)
    n4_list();
#endif
}

#if defined(_TK_HOSTED_LIBC_)
/* `kdds n5pub <first> <count>` (n5-entry.md §19, test builds only): GLOBAL
 * publishes of n5kf/t numbered first..first+count-1 (at most 64), 200 ms
 * apart; the receivers count them (kf_lo kf_hi kf_dup in `kdds`) */
void kdds_n5pub(const UB *a, UW al, void (*emit)(const char *))
{
#if defined(N5_KDDS_TEST)
    UW v[2] = { 0, 0 };
    INT k = 0;
    while (k < 2) {
        while (al && (*a == ' ' || *a == '\t')) { a++; al--; }
        UW x = 0; INT any = 0;
        while (al && *a >= '0' && *a <= '9') { x = x * 10 + (UW)(*a - '0'); a++; al--; any = 1; }
        if (!any) break;
        v[k++] = x;
    }
    if (k < 2 || v[0] < 1 || v[1] < 1 || v[1] > 64 || v[0] + v[1] - 1 > 64) {
        emit("usage: kdds n5pub <first 1..64> <count>\r\n");
        return;
    }
    static W h = -1;
    if (h < 0) h = kdds_open("n5kf/t", KDDS_QOS_LATEST_ONLY);
    if (h < 0) { emit("[n5-kdds] n5pub: open failed\r\n"); return; }
    for (UW i = 0; i < v[1]; i++) {
        UW s = v[0] + i;
        UB d[2] = { (UB)s, (UB)(s >> 8) };
        (void)kdds_pub(h, d, 2);
        tk_dly_tsk(200);
    }
    emit("[n5-kdds] n5pub done\r\n");
#else
    (void)a; (void)al;
    emit("[n5-kdds] n5pub needs -DN5_KDDS_TEST\r\n");
#endif
}
#endif

/* ------------------------------------------------------------------ */
/* KDDS-DELCLUSTER self-test (external audit 2026-06-13, gap-ledger)   */
/*                                                                     */
/* Opens handles on a cluster topic via the REAL kdds_open path,       */
/* deletes the cluster via the REAL kdds_delete_cluster, and confirms  */
/* NO handle to the deleted topic remains open (the old empty loop     */
/* body leaked them) while an UNRELATED topic's handle is untouched.   */
/* Emits "[kdds-delcluster] PASS" (returns 0) or "FAIL ...".           */
/* ------------------------------------------------------------------ */
INT kdds_delcluster_self_test(void (*emit)(const char *))
{
    INT fails = 0;
    void (*say)(const char *) = emit ? emit : kd_puts;

    /* run in non-distributed mode so the tail replica_tombstone() is skipped */
    pk_node_t saved_my  = drpc_my_node;
    drpc_my_node = 0xFF;

    const char *DEL   = "test/delcluster";
    const char *KEEP  = "test/keepalive";

    /* open two handles on the SAME doomed topic + one on an unrelated topic */
    W h1 = kdds_open(DEL,  KDDS_QOS_LATEST_ONLY);
    W h2 = kdds_open(DEL,  KDDS_QOS_LATEST_ONLY);
    W hk = kdds_open(KEEP, KDDS_QOS_LATEST_ONLY);

    if (h1 < 0 || h2 < 0 || hk < 0) {
        say("[kdds-delcluster] FAIL open (table full?)\r\n");
        /* best-effort cleanup */
        if (h1 >= 0) kdds_close(h1);
        if (h2 >= 0) kdds_close(h2);
        if (hk >= 0) kdds_close(hk);
        drpc_my_node = saved_my;
        return 1;
    }

    W del_tidx = kdds_handles[h1].topic_idx;

    /* the bug: delete the cluster, then check the doomed handles */
    kdds_delete_cluster(DEL);

    /* (1) no handle to the deleted topic may remain open */
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (kdds_handles[h].open && kdds_handles[h].topic_idx == del_tidx) {
            say("[kdds-delcluster] FAIL leaked-handle (deleted topic still open)\r\n");
            fails++;
            break;
        }
    }
    /* (2) the topic slot itself must be freed */
    if (kdds_topics[del_tidx].open) {
        say("[kdds-delcluster] FAIL topic-slot-not-freed\r\n");
        fails++;
    }
    /* (3) the unrelated topic's handle must be untouched */
    if (!kdds_handles[hk].open) {
        say("[kdds-delcluster] FAIL collateral (unrelated handle closed)\r\n");
        fails++;
    }

    /* cleanup the survivor */
    kdds_close(hk);
    drpc_my_node = saved_my;

    if (fails == 0) say("[kdds-delcluster] PASS\r\n");
    return fails;
}

#ifdef _TK_HOSTED_LIBC_
/* ------------------------------------------------------------------ */
/* N2 (c)(1) `kdds wide`: which wide peers a broadcast goes to          */
/*   alive {260, 300, 5, 270}, region members 260 (and 5); self 270:    */
/*   [region] a REGION topic goes to 260 only (300 is out of region)    */
/*   [global] a GLOBAL topic goes to 260 and 300                        */
/*   [self]   self 260 is skipped; [narrow] 5 is never picked here      */
/* Falsifier: -DN2_NC_KDW_NO_REGION ([region] red).                     */
/* ------------------------------------------------------------------ */
#ifndef N2_NC_KDDS_NARROW_ONLY
static BOOL kw_member(pk_node_t n) { return (n == 260 || n == 5) ? TRUE : FALSE; }
#endif

/* N5-KDDS-WIDE fix `kdds wide` [n5kf] (n5-entry.md §19): alive wide
 * {260, 300, 270, 280} and narrow 5; my region holds 260, 270 (and 5).
 *   [region] self 270: the region stage reaches 260 only
 *   [skip]   the relay's skips (orig, src) are kept out, a narrow self too
 *   [flat]   far and flat: 300 and 280; [far] far with gateways: none
 *   [speaks] an alive wide coordinator takes a 0x02, a dead wide id does not,
 *            a narrow id is what SWIM says
 * Falsifier: -DN5KF_NC_REGION_NARROW ([region] [skip] red). */
static BOOL kf_member(pk_node_t n) { return (n == 260 || n == 270 || n == 5) ? TRUE : FALSE; }
static INT kdds_n5kf_self_test(void (*say)(const char *))
{
    INT fails = 0, m;
    static const pk_node_t alive[5] = { 260, 300, 5, 270, 280 };
    pk_node_t out[5];
#define KF_FAIL(s) do { say("[n5kf] FAIL " s "\r\n"); fails++; } while (0)
    m = n4_wide_pick(alive, 5, 270, PK_NODE_NONE, PK_NODE_NONE, TRUE, FALSE, kf_member, out);
    if (m != 1 || out[0] != 260) KF_FAIL("region (self 270: the region stage is not 260 only)");
    m = n4_wide_pick(alive, 5, 5, 260, PK_NODE_NONE, TRUE, TRUE, kf_member, out);
    if (m != 1 || out[0] != 270) KF_FAIL("skip (narrow self 5, skip1 260: not 270 only)");
    m = n4_wide_pick(alive, 5, 5, 300, 270, TRUE, TRUE, kf_member, out);
    if (m != 1 || out[0] != 260) KF_FAIL("skip (skip2 270 was picked, or 260 lost)");
    m = n4_wide_pick(alive, 5, 270, PK_NODE_NONE, PK_NODE_NONE, FALSE, FALSE, kf_member, out);
    if (m != 2 || out[0] != 300 || out[1] != 280) KF_FAIL("flat (far and flat: not 300 and 280)");
    m = n4_wide_pick(alive, 5, 270, PK_NODE_NONE, PK_NODE_NONE, FALSE, TRUE, kf_member, out);
    if (m != 0) KF_FAIL("far (with gateways known a far wide peer was sent to directly)");
    {   /* in place, as n4_to_region calls it */
        pk_node_t io[5] = { 300, 5, 260, 270, 280 };
        m = n4_wide_pick(io, 5, 260, PK_NODE_NONE, PK_NODE_NONE, TRUE, FALSE, kf_member, io);
        if (m != 1 || io[0] != 270) KF_FAIL("inplace (self 260: the in-place pick is not 270)");
    }
    if (!n4_speaks_core(270, FALSE, alive, 5)) KF_FAIL("speaks (an alive wide coordinator takes no 0x02)");
    if (n4_speaks_core(290, TRUE, alive, 5))   KF_FAIL("speaks (a wide id not alive takes a 0x02)");
    if (n4_speaks_core(3, FALSE, alive, 5) || !n4_speaks_core(3, TRUE, alive, 5))
        KF_FAIL("speaks (a narrow id is not what SWIM says)");
#undef KF_FAIL
    if (fails == 0) say("[n5kf] PASS (N4 stages: region wide members, far wide only when flat, wide ids speak N4)\r\n");
    else            say("[n5kf] RED\r\n");
    return fails;
}
/* N5-KDDS-GW-WIDE `kdds wide` [n5gw] (n5-entry.md §20), same peers: who a
 * gateway's 0x03 may go to.
 *   [far]    self 270, far narrow 3: 3, 300, 280 (not self, not my region)
 *   [narrow] a narrow gateway 5 with no far narrow peer: 300 and 280
 *   [none]   no wide peer alive: the narrow ones, unchanged
 * Falsifier: -DN5GW_NC_ANN_NARROW ([far] [narrow] red). */
static INT kdds_n5gw_self_test(void (*say)(const char *))
{
    INT fails = 0, m;
    static const pk_node_t alive[5] = { 260, 300, 5, 270, 280 };
    pk_node_t far[8];
#define GW_FAIL(s) do { say("[n5gw] FAIL " s "\r\n"); fails++; } while (0)
    far[0] = 3;
    m = n4_ann_wide(far, 1, alive, 5, 270, kf_member);
    if (m != 3 || far[0] != 3 || far[1] != 300 || far[2] != 280) GW_FAIL("far (self 270: not 3, 300 and 280)");
    m = n4_ann_wide(far, 0, alive, 5, 5, kf_member);
    if (m != 2 || far[0] != 300 || far[1] != 280) GW_FAIL("narrow (a narrow gateway: not 300 and 280)");
    far[0] = 3; far[1] = 4;
    m = n4_ann_wide(far, 2, alive, 0, 5, kf_member);
    if (m != 2 || far[0] != 3 || far[1] != 4) GW_FAIL("none (no wide peer: the narrow list moved)");
#undef GW_FAIL
    if (fails == 0) say("[n5gw] PASS (a gateway announces itself to far wide peers too)\r\n");
    else            say("[n5gw] RED\r\n");
    return fails;
}
/* `kdds wide` [n5via] (n5-entry.md §20): which gateways a 0x02 goes on to.
 *   [first]  the origin's gateway 0, no list: 256, 272, 288; list 0 256 272 288
 *   [mid]    256 got that list and knows 0, 272, 288, 304: 304 only (0 did not
 *            know it); list + 304, 256 not twice
 *   [skip]   src and origin are never sent to, list or not
 *   [full]   a full list stays inside its bounds and the frame still goes on
 *   [read]   a received list: whole, cut short, longer than the most, none
 * Falsifier: -DN5GW_NC_NO_VIA ([first] [mid] [full] red). */
static INT kdds_n5via_self_test(void (*say)(const char *))
{
    INT fails = 0, m, nv = 0;
    static const pk_node_t f0[3] = { 256, 272, 288 }, f256[4] = { 0, 272, 288, 304 };
    pk_node_t to[4];
    UH via[N4_VIA_MAX + 1];
#define VIA_FAIL(s) do { say("[n5via] FAIL " s "\r\n"); fails++; } while (0)
    m = n4_via_next(f0, 3, 0, PK_NODE_NONE, 2, via, &nv, to);
    if (m != 3 || nv != 4 || via[0] != 0 || via[1] != 256 || via[3] != 288) VIA_FAIL("first (not 3 gateways and a list of 4)");
    via[0] = 0; via[1] = 256; via[2] = 272; via[3] = 288; nv = 4;
    m = n4_via_next(f256, 4, 256, 0, 2, via, &nv, to);
    if (m != 1 || to[0] != 304 || nv != 5 || via[4] != 304) VIA_FAIL("mid (256 sends to a gateway on the list, or misses 304)");
    nv = 0;
    m = n4_via_next(f256, 4, 256, 272, 288, via, &nv, to);
    if (m != 2 || to[0] != 0 || to[1] != 304) VIA_FAIL("skip (src or origin was sent to)");
    for (INT i = 0; i <= N4_VIA_MAX; i++) via[i] = (UH)(1000 + i);
    nv = N4_VIA_MAX;
    m = n4_via_next(f256, 4, 256, 0, 2, via, &nv, to);
    if (m != 3 || nv != N4_VIA_MAX || via[N4_VIA_MAX] != 1000 + N4_VIA_MAX) VIA_FAIL("full (the list ran over, or the frame stopped)");
    {
        static N4_RELAY_VIA in, got;
        const UH head = (UH)(sizeof(in.r) + sizeof(in.nvia));
        in.nvia = 2; in.via[0] = 256; in.via[1] = 272;
        n4_via_read(&got, &in.r, (UH)(head + 4));
        if (got.nvia != 2 || got.via[1] != 272) VIA_FAIL("read (a whole list was not taken)");
        n4_via_read(&got, &in.r, (UH)(head + 3));
        if (got.nvia != 0) VIA_FAIL("read (a list cut short was taken)");
        in.nvia = N4_VIA_MAX + 1;
        n4_via_read(&got, &in.r, 0xFFFF);
        if (got.nvia != 0) VIA_FAIL("read (a list longer than the most was taken)");
        in.nvia = 0;
        n4_via_read(&got, &in.r, (UH)sizeof(in.r));
        if (got.nvia != 0) VIA_FAIL("read (no list, but one was read)");
    }
#undef VIA_FAIL
    if (fails == 0) say("[n5via] PASS (a 0x02 goes on only to gateways it has not been sent to)\r\n");
    else            say("[n5via] RED\r\n");
    return fails;
}
INT kdds_wide_self_test(void (*emit)(const char *))
{
    void (*say)(const char *) = emit ? emit : kd_puts;
#ifdef N2_NC_KDDS_NARROW_ONLY
    say("[kdds-wide] FAIL narrow only (no wide peers at all)\r\n");
    return 1;
#else
    INT fails = 0;
    static const pk_node_t alive[4] = { 260, 300, 5, 270 };
    pk_node_t out[4];
    INT m;
    m = kdds_wide_pick(alive, 4, 270, TRUE, kw_member, out);
    if (m != 1 || out[0] != 260) { say("[kdds-wide] FAIL region (a REGION topic is not 260 only)\r\n"); fails++; }
    m = kdds_wide_pick(alive, 4, 270, FALSE, kw_member, out);
    if (m != 2 || out[0] != 260 || out[1] != 300) { say("[kdds-wide] FAIL global (a GLOBAL topic is not 260 and 300)\r\n"); fails++; }
    m = kdds_wide_pick(alive, 4, 260, FALSE, kw_member, out);
    if (m != 2 || out[0] != 300 || out[1] != 270) { say("[kdds-wide] FAIL self (self 260 was picked or a peer lost)\r\n"); fails++; }
    for (INT k = 0; k < m; k++) if (out[k] < DNODE_MAX) { say("[kdds-wide] FAIL narrow (a narrow id picked)\r\n"); fails++; break; }
    {   /* in place, as kdds_pub_core calls it */
        pk_node_t io[4] = { 300, 5, 260, 270 };
        m = kdds_wide_pick(io, 4, 270, TRUE, kw_member, io);
        if (m != 1 || io[0] != 260) { say("[kdds-wide] FAIL inplace (the in-place pick is not 260)\r\n"); fails++; }
    }
    if (fails == 0) say("[kdds-wide] PASS (wide peers: not self, not narrow, region members only for a REGION topic)\r\n");
    kdds_n5kf_self_test(say);
    kdds_n5gw_self_test(say);
    kdds_n5via_self_test(say);
    return fails;
#endif
}

/* ------------------------------------------------------------------ */
/* R-KDDSQ `kdds queue` (kdds-queue.md §3): non-distributed, one topic, */
/*   [pub]   three kdds_pub in a row -> kdds_sub_next gives 1 2 3, then 0 */
/*   [sub]   kdds_sub still gives the last one, every time               */
/*   [two]   a second next-reader also gets 1 2 3                        */
/*   [rx]    three kdds_rx in a row (as net_task hands them) -> 4 5 6    */
/*   [over]  KDDS_Q_N + 8 in a row: increasing, ends at the last, drops  */
/*           counted (40 while KDDS_Q_N was 32)                          */
/*   [starve] (2026-11-22, audit-216) a reader that misses 4 ticks: per   */
/*           tick 8 received on one topic (a paced peer's announces) and */
/*           8 published on another (its own WANTs), 64 kept unread ->    */
/*           all 64 read, 0 dropped. Under host starvation node 2 of      */
/*           run_pfs_origin_send.sh lost 6-14 announces in the ring (32)  */
/*           = the blocks it never fetched (probe, 9 of 9 runs)           */
/* Falsifier: -DKDDS_NC_NO_QUEUE ([pub] [two] [rx] red).                */
/* ------------------------------------------------------------------ */
static void kq_rx_one(const char *name, UB v)
{
    static KDDS_PKT p;
    for (INT i = 0; i < (INT)sizeof p; i++) ((UB *)&p)[i] = 0;
    p.magic = KDDS_MAGIC; p.version = KDDS_VERSION; p.type = KDDS_DATA_PKT;
    p.src_node = 1; p.data_len = 1;
    INT n = kd_strlen(name) + 1;
    kd_memcpy(p.name, name, n); p.name_len = (UH)n;
    p.data[0] = v;
    kdds_rx(1, KDDS_PORT, (const UB *)&p, (UH)sizeof p);
}
INT kdds_queue_self_test(void (*emit)(const char *))
{
    void (*say)(const char *) = emit ? emit : kd_puts;
    INT fails = 0;
    pk_node_t saved_my = drpc_my_node;
    drpc_my_node = 0xFF;                       /* no wire: kdds_pub stays local */
    const char *NM = "test/kqueue";
    W hp = kdds_open_poll(NM, KDDS_QOS_LATEST_ONLY);
    W h1 = kdds_open_poll(NM, KDDS_QOS_LATEST_ONLY);
    W h2 = kdds_open_poll(NM, KDDS_QOS_LATEST_ONLY);
    if (hp < 0 || h1 < 0 || h2 < 0) {
        say("[kdds-queue] FAIL open\r\n");
        if (hp >= 0) kdds_close(hp);
        if (h1 >= 0) kdds_close(h1);
        if (h2 >= 0) kdds_close(h2);
        drpc_my_node = saved_my;
        return 1;
    }
    UB b[4];
    W r1 = kdds_sub_next(h1, b, 4), r2 = kdds_sub_next(h2, b, 4);   /* both start reading: nothing yet */
    if (r1 != 0 || r2 != 0) { say("[kdds-queue] FAIL empty (a message before any was sent)\r\n"); fails++; }
    for (UB v = 1; v <= 3; v++) kdds_pub(hp, &v, 1);
    INT ok = 1;
    for (UB v = 1; v <= 3; v++) { b[0] = 0; if (kdds_sub_next(h1, b, 4) != 1 || b[0] != v) ok = 0; }
    if (kdds_sub_next(h1, b, 4) != 0) ok = 0;
    if (!ok) { say("[kdds-queue] FAIL pub (three in a row did not come back 1 2 3 then none)\r\n"); fails++; }
    ok = 1;
    for (INT k = 0; k < 2; k++) { b[0] = 0; if (kdds_sub(h1, b, 4, 0) != 1 || b[0] != 3) ok = 0; }
    if (!ok) { say("[kdds-queue] FAIL sub (kdds_sub no longer gives the last one)\r\n"); fails++; }
    ok = 1;
    for (UB v = 1; v <= 3; v++) { b[0] = 0; if (kdds_sub_next(h2, b, 4) != 1 || b[0] != v) ok = 0; }
    if (!ok) { say("[kdds-queue] FAIL two (the second reader did not get 1 2 3)\r\n"); fails++; }
    for (UB v = 4; v <= 6; v++) kq_rx_one(NM, v);
    ok = 1;
    for (UB v = 4; v <= 6; v++) { b[0] = 0; if (kdds_sub_next(h1, b, 4) != 1 || b[0] != v) ok = 0; }
    if (kdds_sub_next(h1, b, 4) != 0) ok = 0;
    if (!ok) { say("[kdds-queue] FAIL rx (three received in a row did not come back 4 5 6)\r\n"); fails++; }
    (void)kdds_sub_next(h2, b, 4); (void)kdds_sub_next(h2, b, 4); (void)kdds_sub_next(h2, b, 4);
    UW d0 = kdds_queue_dropped(h1);
    const W OVER_N = KDDS_Q_N + 8;              /* UB values 11 .. 10 + OVER_N (<= 255) */
    for (W v = 11; v <= 10 + OVER_N; v++) { UB x = (UB)v; kdds_pub(hp, &x, 1); }
    ok = 1; INT got = 0; UB prev = 0, lastv = 0;
    for (;;) { b[0] = 0; W r = kdds_sub_next(h1, b, 4); if (r == 0) break; if (r != 1 || b[0] <= prev) ok = 0; prev = lastv = b[0]; got++; if (got > OVER_N + 20) break; }
    UW dr = kdds_queue_dropped(h1) - d0;
    if (!ok || lastv != (UB)(10 + OVER_N) || got < KDDS_Q_N || got > KDDS_Q_N + 1 || dr == 0) {
        say("[kdds-queue] FAIL over (KDDS_Q_N + 8 in a row: not increasing to the last, or no drop counted)\r\n"); fails++;
    }
    kd_puts("[kdds-queue] over: read "); kd_putdec((UW)got); kd_puts(" of "); kd_putdec((UW)OVER_N);
    kd_puts(", dropped "); kd_putdec(dr); kd_puts("\r\n");
    /* [starve]: h2 and h1 read to the end first (their old messages would count as drops) */
    for (INT k = 0; k < 2 * KDDS_Q_N + 16 && kdds_sub_next(h2, b, 4) != 0; k++) { }
    for (INT k = 0; k < 2 * KDDS_Q_N + 16 && kdds_sub_next(h1, b, 4) != 0; k++) { }
    {
        const char *NB = "test/kqueue2";
        W hbp = kdds_open_poll(NB, KDDS_QOS_LATEST_ONLY), hb = kdds_open_poll(NB, KDDS_QOS_LATEST_ONLY);
        if (hbp < 0 || hb < 0) {
            say("[kdds-queue] FAIL starve (open)\r\n"); fails++;
        } else {
            (void)kdds_sub_next(hb, b, 4);       /* starts reading: nothing yet */
            UW da0 = kdds_queue_dropped(h1), db0 = kdds_queue_dropped(hb);
            UB va = 100, vb = 100;
            for (INT t = 0; t < 4; t++)          /* 4 ticks the reader did not run */
                for (INT j = 0; j < 8; j++) { kq_rx_one(NM, ++va); vb++; kdds_pub(hbp, &vb, 1); }
            INT ga = 0, gb = 0; UB pa = 0, pb = 0; ok = 1;
            for (INT k = 0; k < 80; k++) { b[0] = 0; W r = kdds_sub_next(h1, b, 4); if (r == 0) break; if (r != 1 || b[0] <= pa) ok = 0; pa = b[0]; ga++; }
            for (INT k = 0; k < 80; k++) { b[0] = 0; W r = kdds_sub_next(hb, b, 4); if (r == 0) break; if (r != 1 || b[0] <= pb) ok = 0; pb = b[0]; gb++; }
            UW sd = (kdds_queue_dropped(h1) - da0) + (kdds_queue_dropped(hb) - db0);
            kd_puts("[kdds-queue] starve: read "); kd_putdec((UW)ga); kd_puts(" + "); kd_putdec((UW)gb);
            kd_puts(" of 32 + 32, dropped "); kd_putdec(sd); kd_puts("\r\n");
            if (!ok || ga != 32 || gb != 32 || sd != 0) {
                say("[kdds-queue] FAIL starve (a reader 4 ticks behind a paced peer and its own pubs lost some)\r\n"); fails++;
            }
        }
        if (hbp >= 0) kdds_close(hbp);
        if (hb >= 0) kdds_close(hb);
    }
    kdds_close(hp); kdds_close(h1); kdds_close(h2);
    drpc_my_node = saved_my;
    if (fails == 0) say("[kdds-queue] PASS (unread messages kept and read oldest first; kdds_sub unchanged)\r\n");
    return fails;
}
#endif
