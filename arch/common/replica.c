/*
 *  replica.c (x86)
 *  分散状態複製 — フェーズ 5
 *
 *  gossip ベースのトピックテーブル全複製。
 *  3 秒ごとに全 ALIVE ノードへスナップショットをブロードキャストし、
 *  新規参加/復帰ノードへは即座にプッシュする。
 *
 *  マージ戦略: data_seq を符号なし半開空間で比較し、
 *  リモートが新しい場合のみ kdds_topics[] を直接更新する
 *  (kdds_pub() は呼ばず、再ブロードキャストループを防ぐ)。
 *
 *  配りの 1 回分は、見た番号の一覧 (REPLICA_SEEN) と、{round_seq, part_idx, part_cnt} 付きの
 *  REPLICA_DATA パケット列 (1 part ≤ REPLICA_ENTRY_MAX 件)。足すのと新しいデータは part ごとに
 *  受け取れる。「相手が見たのに、配りに無い」物を消すのは、全部の part がそろった回だけ。
 *  決まりと限界は docs/architecture/30-module/replica-marks.md。
 */

#include "replica.h"
#include "degrade.h"
#include "netstack.h"
#include "pmesh.h"
#include "kernel.h"
#include "pk_nosw.h"   /* the topic slot is shared with every publisher (kdds.c) */

IMPORT void sio_send_frame(const UB *buf, INT size);
IMPORT int sign_entropy(unsigned char *out, int n);

/* ------------------------------------------------------------------ */
/* シリアル出力ヘルパ                                                 */
/* ------------------------------------------------------------------ */

static void rp_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void rp_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { rp_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    rp_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* 統計                                                                */
/* ------------------------------------------------------------------ */

REPLICA_STATS replica_stats;

/* ------------------------------------------------------------------ */
/* 番号と、見た番号の一覧                                              */
/* ------------------------------------------------------------------ */

#define RP_ROUNDS     4         /* 同時に組み立てる、相手の配り */
#define RP_GONE       8         /* 消したばかりの名前 */
#define RP_TICK_OWN   3         /* 番号を付けるまでの配りの回数: ハンドルのある題目 */
#define RP_TICK_HEARD 6         /* 配信で来ただけの題目。先に持ち主の番号が届く */
#define RP_TICK_GONE  20        /* 消したばかりの名前を覚える */

typedef struct {
    pk_node_t src; UH seq;
    UB   used, idle, spoiled;   /* spoiled: 受け取れなかった物がある */
    UB   last;                  /* part の総数 (0 = まだ知らない) */
    UB   got[32], met[(KDDS_TOPIC_MAX + 7) / 8];
    REPLICA_RANGE seen[REPLICA_RANGES];
} RP_ROUND;

/* 触るのは PK_NOSW の中だけ (net_task・replica_task・題目を開く/閉じるタスク) */
static struct {
    REPLICA_RANGE seen[REPLICA_RANGES];
    UW   my_tab[2], my_c[2];                          /* [1]: 今の起動の中だけの題目 */
    REPLICA_NUM num[KDDS_TOPIC_MAX][REPLICA_NUM_MAX]; /* 全部 0 = まだ番号が無い。配らない */
    UB   wait[KDDS_TOPIC_MAX];
    UH   seq0[KDDS_TOPIC_MAX];                        /* スロットができた時の data_seq: 進んでいれば、ここで発行された */
    UB   heard[KDDS_TOPIC_MAX];                       /* 配信が来てできたスロット */
    UW   lost;                                        /* 満杯で捨てた回数 */
    struct { char name[KDDS_NAME_MAX]; UB left; } gone[RP_GONE];
    struct { char name[KDDS_NAME_MAX]; REPLICA_NUM num[REPLICA_NUM_MAX]; } cut;   /* この台で最後に消した物 (replica_tombstone まで) */
    UB   want[DNODE_MAX];                             /* すぐ配れと頼まれた */
    RP_ROUND round[RP_ROUNDS];
} rp;

/* ------------------------------------------------------------------ */
/* 文字列 / メモリユーティリティ                                      */
/* ------------------------------------------------------------------ */

static INT rp_streq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

static void rp_strcpy(char *dst, const char *src, INT max)
{
    INT i;
    for (i = 0; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void rp_memcpy(void *dst, const void *src, INT n)
{
    const UB *s = (const UB *)src;
    UB       *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = s[i];
}

BOOL replica_transient(const char *name)
{
    static const char *const pre[] = { "proc/", "dtr/", "vital/", "world/", "moe/", "reflex/",
                                       "L/", "swarm/", "pfs/", "mind/", "cradle/", "sys/", "ai/" };
    for (UW p = 0; p < sizeof pre / sizeof pre[0]; p++) {
        INT i = 0;
        while (pre[p][i] && name[i] == pre[p][i]) i++;
        if (!pre[p][i]) return TRUE;
    }
    return FALSE;
}

static BOOL seen_has(const REPLICA_RANGE *s, UW tab, UW c)
{
    for (INT i = 0; i < REPLICA_RANGES; i++)
        if (s[i].tab == tab && c >= s[i].lo && c <= s[i].hi) return TRUE;
    return FALSE;
}

static BOOL num_in(const REPLICA_NUM *s, INT n, UW tab, UW c)
{
    for (INT i = 0; i < n; i++) if (s[i].tab == tab && s[i].c == c) return TRUE;
    return FALSE;
}

/* 一覧があふれたときに、忘れてよい順: 持っている題目の番号を含まない、起動の中だけの、短い範囲 */
static UW range_worth(const REPLICA_RANGE *s)
{
    UW w = s->hi - s->lo + 1;
    if (w > 0xFFFF) w = 0xFFFF;
    if (!(s->tab & 1)) w += 0x10000;
    for (W i = 0; i < KDDS_TOPIC_MAX; i++)
        for (INT k = 0; k < REPLICA_NUM_MAX; k++)
            if (rp.num[i][k].c && rp.num[i][k].tab == s->tab && rp.num[i][k].c >= s->lo && rp.num[i][k].c <= s->hi) return w + 0x20000;
    return w;
}

static void see(UW tab, UW lo, UW hi)
{
    REPLICA_RANGE *s = rp.seen, *to = NULL;
    for (INT i = 0; i < REPLICA_RANGES; i++) {
        if (s[i].hi && s[i].tab == tab && lo <= s[i].hi + 1 && s[i].lo <= hi + 1) {
            if (s[i].lo < lo) lo = s[i].lo;           /* つながる範囲は 1 つにする */
            if (s[i].hi > hi) hi = s[i].hi;
            s[i].hi = 0;
        }
        if (!s[i].hi && !to) to = &s[i];
    }
    if (!to) {
        UW least = 0xFFFFFFFFUL;
        for (INT i = 0; i < REPLICA_RANGES; i++) {
            UW w = range_worth(&s[i]);
            if (w < least) { least = w; to = &s[i]; }
        }
        replica_stats.forgot++;
    }
    to->tab = tab; to->lo = lo; to->hi = hi;
}

/* 見なかったことにする: 消したのではなく、手元に置けなかった */
static void unsee(UW tab, UW c)
{
    for (INT i = 0; i < REPLICA_RANGES; i++) {
        REPLICA_RANGE *s = &rp.seen[i];
        if (!s->hi || s->tab != tab || c < s->lo || c > s->hi) continue;
        UW hi = s->hi, lo = s->lo;
        s->hi = 0;
        if (c > lo) see(tab, lo, c - 1);
        if (c < hi) see(tab, c + 1, hi);
        return;
    }
}

static void num_clear(W i) { for (INT k = 0; k < REPLICA_NUM_MAX; k++) rp.num[i][k].tab = rp.num[i][k].c = 0; }
static BOOL num_any(W i) { return rp.num[i][0].c != 0; }     /* 前から詰めてある */

static BOOL just_gone(const char *name)
{
    for (INT i = 0; i < RP_GONE; i++) if (rp.gone[i].left && rp_streq(rp.gone[i].name, name)) return TRUE;
    return FALSE;
}

/* 消したばかりの名前として覚える。PK_NOSW の中 */
static void note_gone(const char *name)
{
    INT o = 0;
    for (INT k = 1; k < RP_GONE; k++) if (rp.gone[k].left < rp.gone[o].left) o = k;
    for (INT k = 0; k < RP_GONE; k++) if (rp_streq(rp.gone[k].name, name)) o = k;
    rp_strcpy(rp.gone[o].name, name, KDDS_NAME_MAX);
    rp.gone[o].left = RP_TICK_GONE;
}

static void number(W i);

/* kdds.c から、スロットの行方。PK_NOSW の中 */
static INT slot_hook(W i, INT what)
{
    switch (what) {
    case KDDS_SLOT_CLOSED:
#if !defined(RP_NC_CLOSE_IS_DELETE)  /* falsifier: 閉じると、手元から消える */
#if !defined(RP_NC_BRIEF_LOST)       /* falsifier: 出してすぐ閉じるプログラムの題目には、番号が付かない */
        /* ここで発行した物は、ここで番号を付けて残す。相手の手元の写しは番号が無く、消したばかりの
         * 名前なら捨てられる (replica_tick): ここに残っていないと、作り直した題目が全台から消える */
#if !defined(RP_NC_READER_OWNS)
        if (!num_any(i) && rp.heard[i]) return 1;     /* 持ち主の番号を待つ。自分の番号を付けると、ここで消しても持ち主の番号が残る */
#endif
        if (!num_any(i) && kdds_topics[i].data_len && drpc_my_node != 0xFF
#if !defined(RP_NC_READER_OWNS)      /* falsifier: よそから聞いた物にも、自分の番号を付ける */
            && kdds_topics[i].data_seq != rp.seq0[i]
#endif
            ) number(i);
#endif
        return num_any(i);
#else
        break;
#endif
    case KDDS_SLOT_RECLAIM:
#if !defined(RP_NC_LOST_IS_DELETE)   /* falsifier: 捨てた物も、見たと言い続ける */
        for (INT k = 0; k < REPLICA_NUM_MAX; k++) if (rp.num[i][k].c) unsee(rp.num[i][k].tab, rp.num[i][k].c);
        if (num_any(i)) {
            rp.lost++;
            for (INT k = 0; k < RP_ROUNDS; k++) rp.round[k].spoiled = 1;     /* 受け取った後で捨てた物があるかもしれない */
        }
#endif
        break;
    case KDDS_SLOT_DROP:
        rp_strcpy(rp.cut.name, kdds_topics[i].name, KDDS_NAME_MAX);
        rp_memcpy(rp.cut.num, rp.num[i], (INT)sizeof(rp.cut.num));
        note_gone(rp.cut.name);
        break;
    default: break;
    }
    num_clear(i); rp.wait[i] = 0; rp.seq0[i] = kdds_topics[i].data_seq; rp.heard[i] = what == KDDS_SLOT_HEARD;
    return 0;
}

/* この台で作られた題目として番号を付ける。PK_NOSW の中 */
static void number(W i)
{
    INT k = replica_transient(kdds_topics[i].name) ? 1 : 0;
    if (!rp.my_tab[k]) {
        SYSTIM t; UW id = 0;
        tk_get_otm(&t);
        (void)sign_entropy((unsigned char *)&id, (int)sizeof id);
        id ^= (UW)t.lo * 2654435761UL + drpc_my_node + 1;
        id = (id & ~(UW)1) | (UW)k;
        rp.my_tab[k] = id ? id : 2;
        rp.my_c[k] = 0;
    }
    rp.num[i][0].tab = rp.my_tab[k];
    rp.num[i][0].c   = ++rp.my_c[k];
    see(rp.my_tab[k], rp.my_c[k], rp.my_c[k]);
}

/* よそで消された物を、ここでも消す。PK_NOSW の中 */
static void drop_told(W i)
{
    kdds_topic_drop(i);
    rp.cut.name[0] = '\0';      /* この台の人が消した番号ではない */
}

/* 配りの前に 1 度: 番号の無い題目に付け、消したばかりの名前と途中の配りを古くする。
 * すぐ付けないのは、持ち主の番号が届く題目のため (この台で出して閉じた物には slot_hook が付ける) */
static void replica_tick(void)
{
    BOOL peer = FALSE;
    for (UB n = 0; n < DNODE_MAX; n++) if (n != drpc_my_node && dnode_state(n) == DNODE_ALIVE) peer = TRUE;
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        BOOL used = FALSE, dead = FALSE;
        if (!kdds_topics[i].open || kdds_topics[i].data_len == 0 || num_any(i)) continue;
        PK_NOSW_ENTER();
        if (kdds_topics[i].open && kdds_topics[i].data_len && !num_any(i)) {
            for (W h = 0; h < KDDS_HANDLE_MAX; h++)
                if (kdds_handles[h].open && kdds_handles[h].topic_idx == i) used = TRUE;
#if !defined(RP_NC_LATE_LIVES)       /* falsifier: 消した後に遅れて来た配信で、生き返る */
            dead = !used && just_gone(kdds_topics[i].name);
#endif
            if (!dead && peer && ++rp.wait[i] >= (used ? RP_TICK_OWN : RP_TICK_HEARD)) number(i);
            if (dead) drop_told(i);        /* 保存されていたら、そのファイルも */
        }
        PK_NOSW_LEAVE();
    }
    PK_NOSW_ENTER();
    for (INT k = 0; k < RP_GONE; k++) if (rp.gone[k].left) rp.gone[k].left--;
    for (INT k = 0; k < RP_ROUNDS; k++) if (rp.round[k].used && ++rp.round[k].idle > 2) rp.round[k].used = 0;
    PK_NOSW_LEAVE();
}

/* ------------------------------------------------------------------ */
/* 配りを送る。replica_task だけが呼ぶ: 2 つの送り手がパケットを共有して */
/* 1 件でも抜けると、受けた台は消した物と読む                          */
/* ------------------------------------------------------------------ */

/* *tcur から最大 REPLICA_ENTRY_MAX 件を詰める。番号の無い物は飛ばす */
static UB fill_part(REPLICA_PKT *pkt, W *tcur)
{
    UB n = 0;
    while (*tcur < KDDS_TOPIC_MAX && n < REPLICA_ENTRY_MAX) {
        W i = (*tcur)++;
        if (!kdds_topics[i].open) continue;
        REPLICA_ENTRY *e = &pkt->entries[n];
        PK_NOSW_ENTER();   /* data と data_seq と番号が同じ時のものであるように */
        if (kdds_topics[i].open && num_any(i)) {
            rp_strcpy(e->name, kdds_topics[i].name, KDDS_NAME_MAX);
            e->data_len = kdds_topics[i].data_len;
            e->data_seq = kdds_topics[i].data_seq;
            e->qos      = kdds_topics[i].qos;
            e->scope    = kdds_topics[i].scope;
            rp_memcpy(e->num, rp.num[i], (INT)sizeof(e->num));
            rp_memcpy(e->data, kdds_topics[i].data, e->data_len);
            n++;
        }
        PK_NOSW_LEAVE();
    }
    return n;
}

static void head(REPLICA_PKT *pkt, UB type, UH round)
{
    for (INT z = 0; z < (INT)sizeof(*pkt); z++) ((UB *)pkt)[z] = 0;
    pkt->magic     = REPLICA_MAGIC;
    pkt->version   = REPLICA_VERSION;
    pkt->type      = type;
    pkt->src_node  = pk_node_v1(drpc_my_node);
    pkt->round_seq = round;
}

static UH round_seq_gen;

static void replica_send_round(pk_node_t node_id)
{
    static REPLICA_PKT  pkt;    /* スタックに置かない */
    static REPLICA_LIST list;
    if (node_id >= DNODE_MAX) return;

    UH round = ++round_seq_gen;
    for (INT z = 0; z < (INT)sizeof(list); z++) ((UB *)&list)[z] = 0;
    list.magic = REPLICA_MAGIC; list.version = REPLICA_VERSION; list.type = REPLICA_SEEN;
    list.src_node = pk_node_v1(drpc_my_node); list.round_seq = round;
    PK_NOSW_ENTER();            /* 題目を読む前の写し: 途中で来た物は「見たのに無い」にならない */
    rp_memcpy(list.seen, rp.seen, (INT)sizeof(list.seen));
    UW lost = rp.lost;
    PK_NOSW_LEAVE();
    pmesh_send(node_id, REPLICA_PORT, (const UB *)&list, (UH)sizeof(list));
    replica_stats.sent_pkts++;

    W tcur = 0;
    for (UB p = 0; p < 254; p++) {
        tk_dly_tsk(REPLICA_PART_GAP_MS);
        head(&pkt, REPLICA_DATA, round);
        pkt.part_idx  = p;
        pkt.entry_cnt = fill_part(&pkt, &tcur);
        BOOL last = tcur >= KDDS_TOPIC_MAX;
#if !defined(RP_NC_LOST_IS_DELETE)
        if (rp.lost == lost)    /* 途中で捨てた物があれば、終わったと言わない: 送る前に消えたかもしれない */
#endif
            pkt.part_cnt = last ? (UB)(p + 1) : 0;
        pmesh_send(node_id, REPLICA_PORT, (const UB *)&pkt,
                   (UH)(REPLICA_HDR_LEN + pkt.entry_cnt * REPLICA_ENTRY_LEN));
        replica_stats.sent_pkts++;
        if (last) break;
    }
}

/* ------------------------------------------------------------------ */
/* マージ                                                              */
/* ------------------------------------------------------------------ */

/*
 * 符号なし半開空間比較:
 *   diff = (UH)(remote_seq - local_seq)
 *   diff == 0            → 等しい (スキップ)
 *   diff >= 0x8000       → local が新しい (スキップ)
 *   0 < diff < 0x8000    → remote が新しい (マージ)
 *
 * この比較はエントリ単位で完結するため、part の到着順序・欠落・重複の
 * いずれにも依存しない (= 各 REPLICA_DATA パケットは単独でマージ可能)。
 */
static BOOL num_ok(const REPLICA_NUM *m) { return m->tab && m->c && m->c <= 0x7FFFFFFFUL; }
static BOOL num_after(const REPLICA_NUM *a, const REPLICA_NUM *b) { return a->tab != b->tab ? a->tab > b->tab : a->c > b->c; }

static W topic_named(const char *name)
{
    for (W i = 0; i < KDDS_TOPIC_MAX; i++)
        if (kdds_topics[i].open && rp_streq(kdds_topics[i].name, name)) return i;
    return -1;
}

static void say_gone(const char *name)
{
    replica_stats.merged++;
    rp_puts("[replica] deleted elsewhere: \"");
    rp_puts(name);
    rp_puts("\"\r\n");
}

/* 相手の番号 e->num と合わせた後の番号を rp.num[i] に置く (i < 0 = 手元に無い)。PK_NOSW の中。
 *   持っていて、相手も見たのに (list) 相手が持たない = 相手が消した → 外す
 *   持っていなくて、自分も見ていない = 新しい → 足す
 * 戻り値: 残った番号の数。*fresh: 前の番号は全部消され、新しく作られた物 */
static INT join(W i, const REPLICA_ENTRY *e, const REPLICA_RANGE *list, REPLICA_NUM *out, BOOL *fresh)
{
    INT n = 0, had = 0;
    if (i >= 0) for (INT k = 0; k < REPLICA_NUM_MAX; k++) {
        REPLICA_NUM m = rp.num[i][k];
        if (!m.c) continue;
        had++;
        if (list && seen_has(list, m.tab, m.c) && !num_in(e->num, REPLICA_NUM_MAX, m.tab, m.c)) continue;
        out[n++] = m;
    }
    *fresh = had && !n;
    for (INT k = 0; k < REPLICA_NUM_MAX; k++) {
        REPLICA_NUM m = e->num[k];
        if (!num_ok(&m) || num_in(out, n, m.tab, m.c)) continue;
#if !defined(RP_NC_NO_SEEN)          /* falsifier: 見たことのある番号も、また受け取る */
        if (seen_has(rp.seen, m.tab, m.c)) continue;
#endif
        out[n++] = m;
    }
    /* 大きい方から並べる: 一番大きい番号はどの台も捨てないので、捨て合って空になることはない */
    for (INT a = 1; a < n; a++)
        for (INT b = a; b > 0 && num_after(&out[b], &out[b - 1]); b--) { REPLICA_NUM t = out[b]; out[b] = out[b - 1]; out[b - 1] = t; }
    return n;
}

static void merge_entry(const REPLICA_ENTRY *e, RP_ROUND *r)
{
    REPLICA_NUM num[2 * REPLICA_NUM_MAX];
    BOOL fresh, made = FALSE;
    W    i;
    if (e->name[KDDS_NAME_MAX - 1] || e->data_len == 0 || e->data_len > KDDS_DATA_MAX) { if (r) r->spoiled = 1; return; }

    PK_NOSW_ENTER();
    i = topic_named(e->name);
    INT n = join(i, e, r ? r->seen : NULL, num, &fresh);
    if (n == 0) {
        if (fresh) drop_told(i);
        PK_NOSW_LEAVE();
        if (fresh) say_gone(e->name);
        return;                 /* 消した物が、知らない台から来た */
    }
    if (i < 0) {                /* 未知トピック: 新規スロット確保 */
        for (i = 0; i < KDDS_TOPIC_MAX && kdds_topics[i].open; i++) { }
        if (i == KDDS_TOPIC_MAX) {      /* 置けない: 見たとも言わない */
#if !defined(RP_NC_FULL_IS_SEEN)     /* falsifier: 置けなかった番号も、見たと言う */
            if (r) r->spoiled = 1;
#else
            for (INT k = 0; k < n; k++) see(num[k].tab, num[k].c, num[k].c);
#endif
            PK_NOSW_LEAVE();
            return;
        }
        rp_strcpy(kdds_topics[i].name, e->name, KDDS_NAME_MAX);
        kdds_topics[i].data_len = 0;
        kdds_topics[i].data_seq = 0;
        kdds_topics[i].qos      = e->qos;
        /* v2: scope を継承 (不正値は GLOBAL に落とす) */
        kdds_topics[i].scope    = (e->scope == KDDS_SCOPE_REGION)
                                      ? KDDS_SCOPE_REGION : KDDS_SCOPE_GLOBAL;
        kdds_topics[i].open     = 1;
        made = TRUE;
    }
    /* 前から持っていた番号は見直さない: 一覧があふれていると、毎回どれかを追い出すことになる */
    REPLICA_NUM was[REPLICA_NUM_MAX];
    rp_memcpy(was, rp.num[i], (INT)sizeof(was));
    num_clear(i); rp.wait[i] = 0;
    for (INT k = 0; k < n && k < REPLICA_NUM_MAX; k++) rp.num[i][k] = num[k];
    for (INT k = 0; k < n; k++)
        if (!num_in(was, REPLICA_NUM_MAX, num[k].tab, num[k].c)) see(num[k].tab, num[k].c, num[k].c);
    if (r) r->met[i / 8] |= (UB)(1 << (i % 8));

    UH diff = (UH)(e->data_seq - kdds_topics[i].data_seq);
    /* 開いただけでまだデータの無いトピックと、作り直された物は seq で比べない: 何でも新しい */
    if (!fresh && kdds_topics[i].data_len > 0 && (diff == 0 || diff >= 0x8000U)) {
        PK_NOSW_LEAVE();        /* ローカルが最新 */
        replica_stats.skipped++;
        return;
    }
    /* リモートが新しい (scope は触らない — REGION 格下げ防止)。kdds_rx は data_seq を
     * 進めないので、受信済みの値も「新しい」に見える: 中身が同じなら起こさない
     * (起こすと BEST_EFFORT の subscriber が同じメッセージを 2 度読む) */
    BOOL same = kdds_topics[i].data_len == e->data_len
                && __builtin_memcmp(kdds_topics[i].data, e->data, e->data_len) == 0;
    rp_memcpy(kdds_topics[i].data, e->data, e->data_len);
    kdds_topics[i].data_len = e->data_len;
    kdds_topics[i].data_seq = e->data_seq;
    PK_NOSW_LEAVE();
    if (made) {
        replica_stats.recovered++;
        rp_puts("[replica] recovered topic \"");
        rp_puts(e->name);
        rp_puts("\"\r\n");
        return;
    }
    replica_stats.merged++;
    if (same) return;
    /* 待っている subscriber を起こす (kdds_rx と同じ) */
    for (W h = 0; h < KDDS_HANDLE_MAX; h++) {
        if (!kdds_handles[h].open || kdds_handles[h].topic_idx != i) continue;
        if (kdds_handles[h].sub_sem >= 0)
            tk_sig_sem(kdds_handles[h].sub_sem, 1);
    }
}

/* ------------------------------------------------------------------ */
/* 相手の配りの 1 回分                                                 */
/* ------------------------------------------------------------------ */

static RP_ROUND *round_of(pk_node_t src, UH seq)
{
    for (INT k = 0; k < RP_ROUNDS; k++)
        if (rp.round[k].used && rp.round[k].src == src && rp.round[k].seq == seq) return &rp.round[k];
    return NULL;
}

/* 始まり。空きが無ければ、この回は消す物を見ない (次の回がある) */
static void round_begin(pk_node_t src, const REPLICA_LIST *l)
{
    RP_ROUND *r = NULL;
    for (INT k = 0; k < RP_ROUNDS; k++) if (!rp.round[k].used) r = &rp.round[k];
    for (INT k = 0; k < RP_ROUNDS; k++) if (rp.round[k].used && rp.round[k].src == src) r = &rp.round[k];
    if (!r) return;
    for (INT z = 0; z < (INT)sizeof(*r); z++) ((UB *)r)[z] = 0;
    r->used = 1; r->src = src; r->seq = l->round_seq;
    rp_memcpy(r->seen, l->seen, (INT)sizeof(r->seen));
}

/* 全部の part がそろった: 相手が見たのに配りに無かった番号は、消された */
static void round_end(RP_ROUND *r)
{
    static const REPLICA_ENTRY none;
    REPLICA_NUM num[2 * REPLICA_NUM_MAX];
    char name[KDDS_NAME_MAX];
    BOOL fresh;
    if (!r->spoiled) for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        if (!kdds_topics[i].open || !num_any(i) || (r->met[i / 8] >> (i % 8) & 1)) continue;
        PK_NOSW_ENTER();
        fresh = FALSE;
        if (kdds_topics[i].open && num_any(i)) {
            INT n = join(i, &none, r->seen, num, &fresh);
            if (fresh) { rp_strcpy(name, kdds_topics[i].name, KDDS_NAME_MAX); drop_told(i); }
            else { num_clear(i); for (INT k = 0; k < n; k++) rp.num[i][k] = num[k]; }
        }
        PK_NOSW_LEAVE();
        if (fresh) say_gone(name);
    }
#if !defined(RP_NC_NO_JOIN)          /* falsifier: 消すだけで、相手の見た番号は覚えない */
    /* 相手が見た物は、もう全部持っているか、消した物。覚えて、次の台へ伝える */
    for (INT k = 0; k < REPLICA_RANGES; k++) {
        REPLICA_RANGE *n = &r->seen[k];
        if (!n->tab || !n->lo || n->lo > n->hi || n->hi > 0x7FFFFFFFUL) continue;
        PK_NOSW_ENTER();
        if (!r->spoiled) see(n->tab, n->lo, n->hi);
        PK_NOSW_LEAVE();
    }
#endif
    r->used = 0;
}

/* いま消したという知らせ: その番号だけを外す。番号の無い知らせ (消した人は番号を知らなかった) は、名前で */
static void gone_rx(const REPLICA_ENTRY *e)
{
    if (e->name[KDDS_NAME_MAX - 1]) return;
    BOOL drop = FALSE, any = FALSE;
    PK_NOSW_ENTER();
    for (INT k = 0; k < REPLICA_NUM_MAX; k++) if (num_ok(&e->num[k])) { any = TRUE; see(e->num[k].tab, e->num[k].c, e->num[k].c); }
#if defined(RP_NC_NAMELESS)          /* falsifier: 番号の無い知らせは、番号のある題目を消さない */
    any = TRUE;
#endif
    W i = topic_named(e->name);
    if (i >= 0) {
        INT n = 0;
        for (INT k = 0; k < REPLICA_NUM_MAX; k++)
            if (any && rp.num[i][k].c && !num_in(e->num, REPLICA_NUM_MAX, rp.num[i][k].tab, rp.num[i][k].c)) rp.num[i][n++] = rp.num[i][k];
        for (INT k = n; k < REPLICA_NUM_MAX; k++) rp.num[i][k].tab = rp.num[i][k].c = 0;
        drop = n == 0;
        if (drop) drop_told(i);
    } else {
        note_gone(e->name);     /* 知らせの方が、題目の配信より先に来た */
    }
    PK_NOSW_LEAVE();
    if (drop) say_gone(e->name);
}

/* ------------------------------------------------------------------ */
/* UDP 受信コールバック                                                */
/* ------------------------------------------------------------------ */

void replica_rx(pk_node_t src_node, UH dst_port, const UB *data, UH len)
{
    (void)dst_port;
    /* ヘッダ 12 バイト以上 (ANNOUNCE はヘッダのみ送信) */
    if (len < REPLICA_HDR_LEN) return;

    const REPLICA_PKT *pkt = (const REPLICA_PKT *)data;
    if (pkt->magic   != REPLICA_MAGIC)   return;
    if (pkt->version != REPLICA_VERSION) return;   /* 古い版は黙って捨てる */

    replica_stats.recv_pkts++;

    if (pkt->type == REPLICA_ANNOUNCE) {
        /* 復帰ノードからの状態要求 */
        if (pkt->src_node < DNODE_MAX)
            replica_push_to(pkt->src_node);
        return;
    }

    if (pkt->type == REPLICA_SEEN) {
        if (len < (UH)sizeof(REPLICA_LIST)) return;
        PK_NOSW_ENTER();
        round_begin(src_node, (const REPLICA_LIST *)data);
        PK_NOSW_LEAVE();
        return;
    }
    if (pkt->type == REPLICA_GONE) {
        if (len >= REPLICA_HDR_LEN + REPLICA_ENTRY_LEN) gone_rx(&pkt->entries[0]);
        return;
    }
    if (pkt->type != REPLICA_DATA) return;

    /* エントリ数の検証: 宣言数とパケット実長の両方でクランプ */
    UB cnt = pkt->entry_cnt;
    if (cnt > REPLICA_ENTRY_MAX) cnt = REPLICA_ENTRY_MAX;
    if ((UW)len < (UW)REPLICA_HDR_LEN + (UW)cnt * REPLICA_ENTRY_LEN) return;

    /* 観測帳簿: (src, round_seq) が変わったらラウンド集計をリセット。
     * `replica stat` で「1 ラウンドで全トピックが渡っているか」を見るための記録 */
    if (replica_stats.rnd_src != pkt->src_node ||
        replica_stats.rnd_seq != pkt->round_seq) {
        replica_stats.rnd_src     = pkt->src_node;
        replica_stats.rnd_seq     = pkt->round_seq;
        replica_stats.rnd_entries = 0;
        replica_stats.rnd_parts   = 0;
    }
    if (pkt->part_cnt) replica_stats.rnd_total = pkt->part_cnt;
    replica_stats.rnd_parts++;
    replica_stats.rnd_entries += cnt;

    RP_ROUND *r = round_of(src_node, pkt->round_seq);
    for (UB i = 0; i < cnt; i++)
        merge_entry(&pkt->entries[i], r);
    if (!r) return;             /* 一覧が届かなかった: 足すだけ */

    r->idle = 0;
    r->got[pkt->part_idx / 8] |= (UB)(1 << (pkt->part_idx % 8));
    if (pkt->part_cnt) r->last = pkt->part_cnt;
    if (!r->last) return;
#if !defined(RP_NC_PART_IS_ALL)      /* falsifier: 抜けた part があっても、終わりと読む */
    for (UB p = 0; p < r->last; p++) if (!(r->got[p / 8] >> (p % 8) & 1)) return;
#endif
    round_end(r);
}

/* ------------------------------------------------------------------ */
/* 定期複製タスク                                                      */
/* ------------------------------------------------------------------ */

void replica_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;

    tk_dly_tsk(2000);   /* ネットワーク・ARP 完了を待つ */
    replica_boot_cry(); /* 起動の叫び: 全ピアへ記憶要求 */
    tk_dly_tsk(1000);   /* 応答を受け取る猶予 */

    for (;;) {
        for (TMO t = degrade_replica_interval(); t > 0; t -= 250) {
            tk_dly_tsk(250);
            for (UB n = 0; n < DNODE_MAX; n++)
                if (rp.want[n]) { rp.want[n] = 0; replica_send_round(n); }
        }
        if (drpc_my_node == 0xFF) continue;
        replica_tick();

        for (UB n = 0; n < DNODE_MAX; n++) {
            if (n == drpc_my_node) continue;
            if (dnode_state(n) != DNODE_ALIVE) continue;
            replica_send_round(n);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 即時プッシュ (swim.c から ALIVE 遷移時に呼ぶ)                      */
/* ------------------------------------------------------------------ */

void replica_push_to(pk_node_t node_id)
{
    if (node_id >= DNODE_MAX) return;
    if (dnode_state(node_id) != DNODE_ALIVE) return;
    rp.want[node_id] = 1;
}

/* ------------------------------------------------------------------ */
/* 起動の叫び — 全ノード IP へ ANNOUNCE を送り記憶プッシュを要求       */
/* ------------------------------------------------------------------ */

void replica_boot_cry(void)
{
    if (drpc_my_node == 0xFF) return;
    rp_puts("[replica] *** BOOT CRY *** requesting memories from all peers\r\n");

    /* ANNOUNCE は v2 ヘッダ (12B) のみ送る (entries[] は不要) */
    static REPLICA_PKT ann;
    for (INT z = 0; z < REPLICA_HDR_LEN; z++) ((UB *)&ann)[z] = 0;
    ann.magic     = REPLICA_MAGIC;
    ann.version   = REPLICA_VERSION;
    ann.type      = REPLICA_ANNOUNCE;
    ann.src_node  = pk_node_v1(drpc_my_node);
    ann.entry_cnt = 0;
    ann.round_seq = 0;
    ann.part_idx  = 0;
    ann.part_cnt  = 1;

    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node) continue;
        pmesh_send(n, REPLICA_PORT, (const UB *)&ann, (UH)REPLICA_HDR_LEN);
    }
}

/* ------------------------------------------------------------------ */
/* 断末魔 — SUSPECT 噂を検知したら全ノードへ散布 (replica_task が送る)  */
/* ------------------------------------------------------------------ */

void replica_scatter_all(void)
{
    if (drpc_my_node == 0xFF) return;
    rp_puts("[replica] *** DEATH THROES *** scattering all memories NOW\r\n");
    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node) continue;
        rp.want[n] = 1;
    }
}

/* ------------------------------------------------------------------ */
/* 統計表示                                                            */
/* ------------------------------------------------------------------ */

void replica_stat(void)
{
    rp_puts("[replica] sent=");      rp_putdec(replica_stats.sent_pkts);
    rp_puts("  recv=");              rp_putdec(replica_stats.recv_pkts);
    rp_puts("  merged=");            rp_putdec(replica_stats.merged);
    rp_puts("  skipped=");           rp_putdec(replica_stats.skipped);
    rp_puts("  recovered=");         rp_putdec(replica_stats.recovered);
    rp_puts("\r\n[replica] last round: src=");
    rp_putdec(replica_stats.rnd_src);
    rp_puts("  seq=");               rp_putdec(replica_stats.rnd_seq);
    rp_puts("  parts=");             rp_putdec(replica_stats.rnd_parts);
    rp_puts("/");                    rp_putdec(replica_stats.rnd_total);
    rp_puts("  entries=");           rp_putdec(replica_stats.rnd_entries);
    rp_puts("  ranges forgotten=");  rp_putdec(replica_stats.forgot);
    rp_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* 消したことを、すぐ伝える                                            */
/* ------------------------------------------------------------------ */

void replica_tombstone(const char *name)
{
    if (drpc_my_node == 0xFF) return;

    static REPLICA_PKT pkt;     /* シェルだけが呼ぶ */
    head(&pkt, REPLICA_GONE, 0);
    pkt.entry_cnt = 1;
    rp_strcpy(pkt.entries[0].name, name, KDDS_NAME_MAX);
    PK_NOSW_ENTER();
    if (rp_streq(rp.cut.name, name)) rp_memcpy(pkt.entries[0].num, rp.cut.num, (INT)sizeof(rp.cut.num));
    rp.cut.name[0] = '\0';      /* 1 度だけ: 次に同じ名前を消す時、もう古い番号 */
    note_gone(name);            /* 持っていなくても */
    PK_NOSW_LEAVE();

    for (UB n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node) continue;
        pmesh_send(n, REPLICA_PORT, (const UB *)&pkt,
                   (UH)(REPLICA_HDR_LEN + REPLICA_ENTRY_LEN));
    }

    rp_puts("[replica] delete sent: \"");
    rp_puts(name);
    rp_puts("\"\r\n");
    replica_stats.sent_pkts++;
}

#if defined(_X86_PC_) || defined(REPLICA_DISK)
/* ------------------------------------------------------------------ */
/* ディスクに残す分 (persist.c)                                        */
/* ------------------------------------------------------------------ */

void replica_num_get(W i, REPLICA_NUM out[REPLICA_NUM_MAX]) { rp_memcpy(out, rp.num[i], (INT)sizeof(rp.num[i])); }

void replica_num_put(W i, const REPLICA_NUM in[REPLICA_NUM_MAX])
{
    INT n = 0;
    num_clear(i);
    for (INT k = 0; k < REPLICA_NUM_MAX; k++)
        if (num_ok(&in[k])) { rp.num[i][n++] = in[k]; see(in[k].tab, in[k].c, in[k].c); }
    rp.seq0[i] = (UH)(kdds_topics[i].data_seq - 1);   /* 番号の無い古い記録は、ここの物: 読んだ者が閉じても残す */
}

static UW tab_check(const REPLICA_DISK_TAB *t)
{
    const UB *b = (const UB *)t;
    UW h = 2166136261UL;
    for (UW n = 0; n < (UW)((const UB *)&t->check - b); n++) { h ^= b[n]; h *= 16777619UL; }
    return h;
}

/* 起動の中だけの題目 (奇数の表) は記録が無いので、番号も残さない */
INT replica_tab_get(REPLICA_DISK_TAB *t)
{
    INT r = 0;
    for (INT z = 0; z < (INT)sizeof(*t); z++) ((UB *)t)[z] = 0;
    t->magic = REPLICA_DISK_MAGIC;
    PK_NOSW_ENTER();
    for (INT k = 0; k < REPLICA_RANGES; k++) if (rp.seen[k].hi && !(rp.seen[k].tab & 1)) { t->seen[k] = rp.seen[k]; r = 1; }
    for (W i = 0; i < KDDS_TOPIC_MAX; i++)
        for (INT k = 0; k < REPLICA_NUM_MAX; k++) {
            if (!kdds_topics[i].open || !rp.num[i][k].c || (rp.num[i][k].tab & 1)) continue;
            if (t->nheld < REPLICA_HELD_MAX) t->held[t->nheld++] = rp.num[i][k];
            else r = -1;
        }
    PK_NOSW_LEAVE();
    t->check = tab_check(t);
    return r;
}

void replica_tab_put(const REPLICA_DISK_TAB *t)
{
    if (t->magic != REPLICA_DISK_MAGIC || t->nheld > REPLICA_HELD_MAX || t->check != tab_check(t)) return;
#if !defined(RP_NC_RECORD_TRUST)     /* falsifier: 残っていた記録は、消されていない */
    /* 一覧を書いた時に、見たのに持っていなかった番号: 消した物の記録が残っていた (記録を消す前に電源が
     * 落ちた、一度に消しすぎた)。題目を全部戻した後に呼ばれるので、ここで消す */
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        INT n = 0;
        if (!kdds_topics[i].open || !num_any(i)) continue;
        for (INT k = 0; k < REPLICA_NUM_MAX; k++) {
            REPLICA_NUM m = rp.num[i][k];
            if (m.c && (!seen_has(t->seen, m.tab, m.c) || num_in(t->held, (INT)t->nheld, m.tab, m.c))) rp.num[i][n++] = m;
        }
        for (INT k = n; k < REPLICA_NUM_MAX; k++) rp.num[i][k].tab = rp.num[i][k].c = 0;
        if (n) continue;
        rp_puts("[replica] deleted before the start: \"");
        rp_puts(kdds_topics[i].name);
        rp_puts("\"\r\n");
        PK_NOSW_ENTER();
        drop_told(i);               /* 記録も (persist.c) */
        PK_NOSW_LEAVE();
    }
#endif
    for (INT k = 0; k < REPLICA_RANGES; k++)
        if (t->seen[k].tab && t->seen[k].lo && t->seen[k].lo <= t->seen[k].hi) see(t->seen[k].tab, t->seen[k].lo, t->seen[k].hi);
#if !defined(RP_NC_HELD_TRUST)       /* falsifier: 記録の読めなかった番号も、見たと言う */
    for (UW h = 0; h < t->nheld; h++) {
        BOOL back = FALSE;
        for (W i = 0; i < KDDS_TOPIC_MAX && !back; i++)
            back = kdds_topics[i].open && num_in(rp.num[i], REPLICA_NUM_MAX, t->held[h].tab, t->held[h].c);
        if (!back) unsee(t->held[h].tab, t->held[h].c);
    }
#endif
}
#endif

/* ------------------------------------------------------------------ */
/* 初期化                                                              */
/* ------------------------------------------------------------------ */

void replica_init(void)
{
    replica_stats.sent_pkts   = 0;
    replica_stats.recv_pkts   = 0;
    replica_stats.merged      = 0;
    replica_stats.skipped     = 0;
    replica_stats.recovered   = 0;
    replica_stats.rnd_entries = 0;
    replica_stats.rnd_parts   = 0;
    replica_stats.rnd_total   = 0;
    replica_stats.rnd_src     = 0xFF;
    replica_stats.rnd_seq     = 0;
    kdds_slot_hook = slot_hook;
    pmesh_bind(REPLICA_PORT, replica_rx);
    rp_puts("[replica] state replication v3 ready  port=7379 chunked\r\n");
}
