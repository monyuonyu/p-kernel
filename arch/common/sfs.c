/*
 *  sfs.c (x86)
 *  Shared Folder Sync — /shared/ 以下のファイルをクラスタ全ノードで複製
 *
 *  独自 UDP プロトコル (port 7381) を使用。
 *  K-DDS の 128B 制限を回避し、最大 32KB のファイルを 512B チャンクで転送。
 */

#include "sfs.h"
#include "drpc.h"
#include "netstack.h"
#include "pmesh.h"
#include "vfs.h"
#include "sign.h"        /* sign_entropy */
#include "kernel.h"
#include <tmonitor.h>

/* ------------------------------------------------------------------ */
/* 出力ヘルパー                                                        */
/* ------------------------------------------------------------------ */

IMPORT void sio_send_frame(const UB *buf, INT size);

static void sf_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void sf_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { sf_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    sf_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* 文字列ユーティリティ                                                */
/* ------------------------------------------------------------------ */

static INT sf_strlen(const char *s) { INT n = 0; while (s[n]) n++; return n; }

static INT sf_streq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

static void sf_strncpy(char *dst, const char *src, INT max)
{
    INT i;
    for (i = 0; i < max - 1 && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void sf_memcpy(void *dst, const void *src, INT n)
{
    const UB *s = (const UB *)src;
    UB       *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = s[i];
}

static void sf_memset(void *dst, UB val, INT n)
{
    UB *d = (UB *)dst; for (INT i = 0; i < n; i++) d[i] = val;
}

/* ------------------------------------------------------------------ */
/* モジュール状態                                                      */
/* ------------------------------------------------------------------ */

SFS_STATS sfs_stats;

/* 受信中の書き込み先。'.' で始まる名前は readdir に出ないので同期もされない */
#define SFS_TMP  SFS_ROOT "/.sfs_rx"

/* 版の表 (sfs-versions.md): 行 1 つが、まだ誰にも置き換えられていない版 1 つ。同じ名前の
 * 行が 2 つ以上 = 離れて書かれた版で、どれを見せるかは shown。見せていない版の中身は
 * /shared/old にある。ディスクの SFS_VERS に置く。触るのはシェル (push・delete)、net_task (sfs_rx)、sfs_boot_task なので
 * sfs_mtx の中だけで。送信は錠の外で行う (pmesh_send は net_task を待ちうる)。 */
#define SFS_VERS      SFS_ROOT "/.sfs_ver"
#define SFS_VERS_TMP  SFS_ROOT "/.sfs_ver.tmp"
#define SFS_TAB_MAGIC 0x35564653UL     /* "SFV5" LE */

typedef struct {
    char path[SFS_PATH_MAX];
    UW   ver, sum, base;     /* 版の数、中身の和 (印は 0)、前の中身の和 */
    UW   tab, c;             /* この版の番号: 書いた台の表の id と、その台の何回目か */
    UW   otab, oc;           /* この版が置き換えた (消した) 版の番号 (oc 0 = 無い) */
    UW   seq;                /* この表で変わった順 (古い印から捨てる) */
    UW   day;                /* 印を付けた日 (hours / 24)               */
    UB   writer, used, dead;
    UB   found;              /* 書いた・消した所を見ていない (フォルダで見つけた) 物 */
    UB   met;                /* 今の同期で相手が送ってきた */
    UB   lost;               /* 手元に中身が見当たらない                */
    UB   cut;                /* change の中だけ: この行は消える         */
    UB   look;               /* 起動してから、まだ手元の中身と比べていない */
    UB   tell;               /* sfs_boot_task が送る: 相手 + 1、TELL_ALL = 全員 */
} SFS_ENT;
#define TELL_ALL 0xFF

typedef struct {
    UW       magic, seq;
    UW       hours;          /* この台が動いていた時間の合計            */
    UW       given;          /* 自分の番号のうち、誰かに渡してよい所まで (heard) */
    SFS_SEEN seen[SFS_SEEN_MAX];   /* 見た番号。[0] は自分: {表の id, 1, 書いた回数} */
    SFS_ENT  e[SFS_ENT_MAX + 1];   /* 最後の 1 つは、来た版を置いて比べる場所 (change) */
    UW       check;          /* ここまでの和 */
} SFS_TAB;
static SFS_TAB sfs_tab;
static BOOL sfs_tab_ok;      /* 読んだか、新しく作った */
static ID   sfs_mtx, flush_mtx;   /* flush_mtx は外側: 表を書く人は 1 人 */

#define SFS_GONE_MAX 64      /* 1 パケットに入る数。あふれた分は次の同期で伝わる */
/* 自分が頼んだ同期: 誰に、いくつ片付いたか */
/* reply・rest・want・say: sfs_boot_task への頼み (相手ごと)。dirty: 表がディスクと違う */
static struct {
    pk_node_t from; UW done; /* done: 応答の何件目まで、抜けなく片付いたか */
    UW   past, acked;        /* 応答の何件目まで見終わったか (抜け・断った物も)、相手に伝えたのは */
    pk_node_t to;            /* 私が応答を送っている相手 (NONE = 送っていない) と、その回の番号 */
    UB   out;
    UW   sent, got;          /* 送った件数、相手が見終わったと言う件数 */
    UB   cost[SFS_ENT_MAX];  /* 送った物それぞれのパケットの数 */
    UB   round;              /* その同期の回の番号 (0 以外) */
    UB   told;               /* seen をもらった回の番号 */
    SFS_SEEN seen[SFS_SEEN_MAX];   /* 相手の見た番号 */
    UW   saved;              /* ディスクの表にある given: 渡してよい番号 */
    UW   had;                /* 起動したときの given: ここまでは、前の起動で渡した番号 */
    UW   held;               /* 誰の一覧も聞けず、番号を渡せずにいる時間 (TICK) */
    UW   quiet;              /* from から何も届かない時間 (TICK) */
    UB   dirty, say;         /* say: tell の付いた行がある */
    UB   turn;               /* 最後に同期を頼んだ相手。次はその後の番号から */
    UB   heard;              /* 起動してから、誰かの見た番号を聞いた */
    struct { UW tab, c; pk_node_t to; } gone[SFS_GONE_MAX];   /* to がまだ持つ、もう無い版 (c 0 = 空き) */
    UB   reply[DNODE_MAX];   /* 頼まれた応答の回の番号 */
    UB   hello[DNODE_MAX];   /* 見た番号の一覧だけを聞かれた */
    UB   rest[DNODE_MAX], fails[DNODE_MAX];
    UH   want[DNODE_MAX];    /* あと何 TICK で同期を頼むか (0 = 頼まない) */
} sfs_sync;
#define TICK       250                    /* sfs_boot_task の一回り (ms) */
#define SFS_SOON   (10 * 1000 / TICK)     /* 配りが抜けたと気づいてから */
#define SFS_RETRY  (60 * 1000 / TICK)     /* 途中で切れた後。切れるたびに倍、32 分まで */
#define SFS_QUIET  (30 * 1000 / TICK)     /* これだけ黙っていたら切れた */
/* これより大きい物は sfs_boot_task が書く。30 KB を書くのは 1〜5 秒で、その間 net_task が止まると、
 * 続きのパケットがあふれ、SWIM は相手に落ちたと言われる */
#if defined(SFS_NC_BIG_IN_RX)        /* falsifier: 大きさによらず net_task が書く */
#define SFS_DIRECT SFS_MAX_FILE_SIZE
#else
#define SFS_DIRECT 2048
#endif
#define SFS_WINDOW 16                     /* 同期の応答で、片付いたと聞く前に送ってよいパケット (受けの枠は 16 KB) */
#define SFS_ACK_MS (15 * 1000)            /* 片付いたと聞けないとき、待つのをやめるまで */
#define SFS_DEAD_MS (5 * 1000)            /* 同じく、相手が DEAD なら応答をやめるまで */

static void sfs_lock(void)   { if (sfs_mtx > 0) tk_loc_mtx(sfs_mtx, TMO_FEVR); }
static void sfs_unlock(void) { if (sfs_mtx > 0) tk_unl_mtx(sfs_mtx); }

/* 受信バッファ (1 ファイルのみ同時受信) */
static struct {
    char  path[SFS_PATH_MAX];
    UW    total_size;
    UW    received;          /* 受信済みバイト数 */
    UW    next_chunk;        /* 期待する次のチャンク番号 */
    UB    active;
    UB    full;              /* 全部届いた。sfs_boot_task が書くまで、次の物は受け取らない */
    SFS_PKT head;            /* START (版と、送り手の見た番号) */
    pk_node_t src;
    UB    buf[SFS_MAX_FILE_SIZE];
} sfs_rx_state;

/* ------------------------------------------------------------------ */
/* 初期化                                                              */
/* ------------------------------------------------------------------ */

void sfs_init(void)
{
    sf_memset(&sfs_stats,    0, (INT)sizeof(sfs_stats));
    sf_memset(&sfs_rx_state, 0, (INT)sizeof(sfs_rx_state));
    sf_memset(&sfs_sync,     0, (INT)sizeof(sfs_sync));
    sfs_sync.from = sfs_sync.to = PK_NODE_NONE;
    (void)sign_entropy(&sfs_sync.round, 1);        /* 再起動の前に頼んだ応答と混ざらない */
    sfs_tab_ok = FALSE;
    if (sfs_mtx <= 0) {
        T_CMTX cm = { .exinf = NULL, .mtxatr = TA_INHERIT, .ceilpri = 0 };
        sfs_mtx   = tk_cre_mtx(&cm);
        flush_mtx = tk_cre_mtx(&cm);
    }

    pmesh_bind(SFS_PORT, sfs_rx);

    sf_puts("[sfs] shared folder sync ready  root=");
    sf_puts(SFS_ROOT);
    sf_puts("  port=");
    sf_putdec(SFS_PORT);
    sf_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* パスチェック                                                        */
/* ------------------------------------------------------------------ */

BOOL sfs_is_shared(const char *path)
{
    /* "/shared" または "/shared/" で始まるか確認 */
    const char *prefix = SFS_ROOT;
    INT plen = sf_strlen(prefix);
    for (INT i = 0; i < plen; i++)
        if (path[i] != prefix[i]) return FALSE;
    /* 末尾が "/" か '\0' であればOK */
    return (path[plen] == '/' || path[plen] == '\0');
}

/* 同期する名前か: SFS_PATH_MAX 以内に null 終端があり、"/shared/" の下の名前で、
 * ".." の要素を含まず、SFS_OLD の中でも '.' で始まる名前 (版の表など) でもない。
 * 相手が送ってきたパスにも使う: これが無いと、隣のノードが /shared/ の外の
 * ファイル (/KL.BIN など) を書き換え・削除できる。 */
static BOOL sfs_path_ok(const char *path)
{
    INT plen = 0;
    while (plen < SFS_PATH_MAX && path[plen]) plen++;
    if (plen == SFS_PATH_MAX) return FALSE;

    const char *root = SFS_ROOT;
    INT r = 0;
    while (root[r]) { if (path[r] != root[r]) return FALSE; r++; }
    if (path[r] != '/' || path[r + 1] == 0) return FALSE;

    const char *old = SFS_OLD;
    INT o = 0;
    while (old[o] && path[o] == old[o]) o++;
    if (!old[o] && (path[o] == '/' || path[o] == 0)) return FALSE;

    for (INT i = r; i < plen; i++)
        if (path[i] == '/' && path[i + 1] == '.') return FALSE;
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* 版の表 (以下、断りが無ければ sfs_lock の中で呼ぶ)                   */
/* ------------------------------------------------------------------ */

static UW sf_fnv(UW h, const void *p, UW n)
{
    const UB *b = (const UB *)p;
    while (n--) { h ^= *b++; h *= 16777619UL; }
    return h;
}
#define FNV0 2166136261UL
static UW sf_sum(const void *p, UW n) { UW h = sf_fnv(FNV0, p, n); return h ? h : 1; }

/* 表が変わった。net_task は書かない: 表の保存 (9 KB) は遅いディスクで数百 ms かかり、
 * 続けて受け取る間 SWIM の返事が止まって、相手に落ちたと言われる。書くのは tab_flush
 * (sfs_boot_task と、手元で書いた・消したシェル)。書く前に止まると、受け取った物は「見つけた
 * 物」になり、同じ中身の版を相手からもらうと 1 つになる。自分の番号は、表に書くまで誰にも
 * 渡さない (saved): 止まった後に同じ番号をもう一度使うと、相手は新しい物を「前に見た物」と
 * 読む。 */
static void tab_save(void) { sfs_sync.dirty = 1; }

static void tab_flush(void)
{
#if !defined(SFS_NC_MARK_RAM)        /* falsifier: 表をディスクに置かない */
    static SFS_TAB copy;                           /* flush_mtx の中だけ */
    if (flush_mtx > 0) tk_loc_mtx(flush_mtx, TMO_FEVR);
    sfs_lock();
    BOOL go = sfs_sync.dirty && sfs_tab_ok;
    sfs_sync.dirty = 0;
    if (go) {
        if (sfs_sync.heard) sfs_tab.given = sfs_tab.seen[0].hi;
        sfs_tab.check = sf_sum(&sfs_tab, (UW)((UB *)&sfs_tab.check - (UB *)&sfs_tab));
        sf_memcpy(&copy, &sfs_tab, (INT)sizeof(copy));
    }
    sfs_unlock();
    if (go) {
        vfs_mkdir(SFS_ROOT);
        INT fd = vfs_create(SFS_VERS_TMP);
        BOOL ok = FALSE;
        if (fd >= 0) {
            ok = vfs_write(fd, &copy, sizeof(copy)) == (INT)sizeof(copy);
            vfs_close(fd);
            ok = ok && vfs_rename(SFS_VERS_TMP, SFS_VERS) == 0;
        }
        if (ok) {                /* 書けるまで待たせた物を送る。書く間に id が変わったら、番号は次に書けてから */
            sfs_lock();
            if (copy.seen[0].tab == sfs_tab.seen[0].tab) sfs_sync.saved = copy.given;
            sfs_unlock();
            sfs_sync.say = 1;
        }
        else { sfs_stats.errors++; sf_puts("[sfs] version table not saved\r\n"); }
    }
    if (flush_mtx > 0) tk_unl_mtx(flush_mtx);
#else
    if (sfs_sync.heard) sfs_sync.saved = sfs_tab.given = sfs_tab.seen[0].hi;
#endif
}

/* 前の表と同じ id になると、新しい物が「前に見た物」に見える。起動からの時刻だけでは
 * 数百通りしかない */
static void new_id(void)
{
    SYSTIM t; UW id = 0;
    tk_get_otm(&t);
#if !defined(SFS_NC_SAME_ID)         /* falsifier: 表の id を時刻だけで作る */
    (void)sign_entropy((unsigned char *)&id, (int)sizeof id);
#endif
    id ^= (UW)t.lo * 2654435761UL + drpc_my_node + 1;
    sfs_tab.seen[0].tab = id ? id : 1;
    sfs_tab.seen[0].lo  = 1;
    sfs_tab.seen[0].hi  = 0;
    sfs_tab.given = sfs_sync.had = 0;
    sfs_sync.heard = 1;      /* 新しい id の番号は、誰も知らない */
}

static void tab_load(void)
{
    if (sfs_tab_ok) return;
    INT fd = vfs_open(SFS_VERS), n = 0;
    if (fd >= 0) { n = vfs_read(fd, &sfs_tab, sizeof(sfs_tab)); vfs_close(fd); }
    if (n != (INT)sizeof(sfs_tab) || sfs_tab.magic != SFS_TAB_MAGIC ||
        sfs_tab.check != sf_sum(&sfs_tab, (UW)((UB *)&sfs_tab.check - (UB *)&sfs_tab))) {
        if (fd >= 0) sf_puts("[sfs] version table unreadable: starting a new one\r\n");
        sf_memset(&sfs_tab, 0, (INT)sizeof(sfs_tab));
        sfs_tab.magic = SFS_TAB_MAGIC;
        new_id();
    }
    for (INT i = 0; i <= SFS_ENT_MAX; i++) sfs_tab.e[i].tell = sfs_tab.e[i].met = sfs_tab.e[i].cut = 0, sfs_tab.e[i].look = 1;
    sfs_sync.saved = sfs_sync.had = sfs_tab.given;
#if defined(SFS_NC_NO_WAIT)          /* falsifier: 誰かの一覧を聞く前に、新しい番号を渡す */
    sfs_sync.heard = 1;
#endif
    sfs_tab_ok = TRUE;
}

/* 見た番号: その版か、それを置き換えた版が、この表に一度は載った。見た番号なのに行が無い版は、
 * 誰かが置き換えたか消した物 */
static BOOL seen_has(const SFS_SEEN *s, UW tab, UW c)
{
    for (INT i = 0; i < SFS_SEEN_MAX; i++)
        if (s[i].tab == tab && c >= s[i].lo && c <= s[i].hi) return TRUE;
    return FALSE;
}

/* tab の lo 〜 hi を見た。TRUE = その前に見ていない番号がある (配りが抜けた) */
static void rolled_back(void);
static BOOL see(UW tab, UW lo, UW hi)
{
    SFS_SEEN *s = sfs_tab.seen, *to = NULL, *least = &s[1];
    if (lo == 0 || hi < lo || hi > 0x7FFFFFFFUL) return FALSE;
#if defined(SFS_NC_REUSE)
    if (tab == s[0].tab && hi > s[0].hi) { s[0].hi = hi; tab_save(); }
#else
    if (tab == s[0].tab && hi > sfs_tab.given) rolled_back();
#endif
    if (tab == s[0].tab) return FALSE;
    BOOL gap = lo > 1;
    for (INT i = 1; i < SFS_SEEN_MAX; i++) {
        if (s[i].hi && s[i].tab == tab && lo <= s[i].hi + 1 && s[i].lo <= hi + 1) {
            if (s[i].lo <= lo && s[i].hi >= hi) return FALSE;
            if (s[i].lo < lo) lo = s[i].lo;           /* つながる範囲は 1 つにする */
            if (s[i].hi > hi) hi = s[i].hi;
            s[i].hi = 0;
            gap = FALSE;
        }
        if (!s[i].hi) { if (!to) to = &s[i]; }
        else if (s[i].hi - s[i].lo < least->hi - least->lo || !least->hi) least = &s[i];
    }
    if (!to) {                          /* 満杯: 一番短い範囲を忘れる。忘れた物は生き返りうる */
        sfs_stats.seen_dropped++;
        if (least->hi - least->lo > hi - lo) return gap;
        to = least;
    }
    to->tab = tab; to->lo = lo; to->hi = hi;
    tab_save();
    return gap;
}

/* 送る一覧 (錠の中)。自分の番号は渡してよい所まで: その先を見たと言うと、ディスクが戻って
 * いたとき、戻る前にその番号だった版を、相手が置き換えられた物と読む */
static UH my_list(void *to)
{
    SFS_SEEN me = sfs_tab.seen[0];
    sf_memcpy(to, sfs_tab.seen, (INT)sizeof(sfs_tab.seen));
#if !defined(SFS_NC_LIST_AHEAD) && !defined(SFS_NC_BEFORE_SAVE)    /* falsifier: 渡していない番号も見たと言う */
    if (me.hi > sfs_sync.saved) me.hi = sfs_sync.saved;
#endif
    sf_memcpy(to, &me, (INT)sizeof(me));
    return (UH)sizeof(sfs_tab.seen);
}

/* 配りが抜けたと気づいた: src とすぐ同期する */
static void soon(pk_node_t src)
{
    if (src < DNODE_MAX && (!sfs_sync.want[src] || sfs_sync.want[src] > SFS_SOON)) sfs_sync.want[src] = SFS_SOON;
}

/* 番号を振り直した版 (renew): 前の中身と同じ */
static BOOL renewed(const SFS_PKT *pkt) { return pkt->oc && pkt->sum && pkt->base == pkt->sum; }

/* 届いた版と、それが置き換えた版の番号を覚える。振り直した版の前の番号は、別の版の物でもある */
static void saw(pk_node_t src, const SFS_PKT *pkt)
{
    BOOL gap = see(pkt->tab, pkt->c, pkt->c);
#if !defined(SFS_NC_NO_COVER)        /* falsifier: 置き換えた版の番号は覚えない */
    if (!renewed(pkt) && see(pkt->otab, pkt->oc, pkt->oc)) gap = TRUE;
#endif
#if !defined(SFS_NC_NO_SOON)         /* falsifier: 抜けに気づいても、次の同期を待つ */
    if (gap && !pkt->in_sync) soon(src);
#endif
}

/* 応答の一部か: 頼んだ相手の、いまの回の。前の回の応答が遅れて届くことがある */
static BOOL of_sync(pk_node_t src, const SFS_PKT *pkt)
{
#if defined(SFS_NC_ANY_ANSWER)       /* falsifier: 前の回の応答も数える */
    return src == sfs_sync.from && pkt->in_sync;
#endif
    return src == sfs_sync.from && pkt->in_sync && pkt->in_sync == sfs_sync.round;
}
/* 応答の一部で、相手の見た番号ももらってある */
static BOOL told(pk_node_t src, const SFS_PKT *pkt) { return of_sync(src, pkt) && sfs_sync.told == sfs_sync.round; }

/* ---- 行 ---- */
static BOOL is_of(const SFS_ENT *e, const char *path) { return e->used && sf_streq(e->path, path); }
static SFS_ENT *row_of(UW tab, UW c)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++)
        if (sfs_tab.e[i].used && sfs_tab.e[i].tab == tab && sfs_tab.e[i].c == c) return &sfs_tab.e[i];
    return NULL;
}

/* ---- 同じ番号が 2 度使われた ----
 * ディスクが昔の写しに戻ると、その後に書いた物の番号は、戻る前に別の物に付けた番号でもある。
 * 起動してから誰かの一覧を聞くまで、新しい番号は渡さない。渡した所 (given) は、渡す前に表へ書く。
 * だから、渡していない番号を見た台がいたら、戻っている (heard)。その台が後から来て、もう渡して
 * いたら、自分の番号で中身か名前の違う版が来たときに気づく (judge)。 */

/* その番号の版を見なかったことにする。範囲は 2 つに分かれる */
static void unsee(UW tab, UW c)
{
    for (INT i = 1; i < SFS_SEEN_MAX; i++) {
        SFS_SEEN *s = &sfs_tab.seen[i];
        if (!s->hi || s->tab != tab || c < s->lo || c > s->hi) continue;
        UW hi = s->hi, lo = s->lo;
        s->hi = 0;
        if (c > lo) { s->hi = c - 1; if (c < hi) see(tab, c + 1, hi); }
        else if (c < hi) { s->lo = c + 1; s->hi = hi; }
        tab_save();
        return;
    }
}

/* 私が書いた版か (前の id で書いた物も) */
static BOOL mine(const SFS_ENT *e) { return e->tab == sfs_tab.seen[0].tab || (e->ver && e->writer == drpc_my_node); }

/* 自分の版に新しい番号を振り、全員に配り直す。前の番号で受け取った台は、中身も同じなら置き換える。
 * 印は、消した版の番号を持ち続ける */
static void renew(SFS_ENT *e)
{
    UW tab = e->tab, c = e->c;
    if (!e->dead) { e->otab = tab; e->oc = c; e->base = e->sum; }
    e->tab = sfs_tab.seen[0].tab; e->c = ++sfs_tab.seen[0].hi;
    e->seq = ++sfs_tab.seq;
    e->tell = TELL_ALL; e->met = 0;
    unsee(tab, c);
    tab_save();
}

/* ディスクが昔の写しに戻っていた。この後の番号は新しい id で数える。渡していない番号は、
 * 見たと言わない (戻る前の版を、相手が消された物と読む)。その番号の版には、振り直す */
static void rolled_back(void)
{
    UW tab = sfs_tab.seen[0].tab, given = sfs_tab.given;
    sf_puts("[sfs] this disk went back to an older copy: new numbers from here\r\n");
    new_id();
    sfs_sync.saved = 0;
    if (given) see(tab, 1, given);
    for (INT i = 0; i < SFS_ENT_MAX; i++)
        if (sfs_tab.e[i].used && sfs_tab.e[i].tab == tab && sfs_tab.e[i].c > given) renew(&sfs_tab.e[i]);
    tab_save();
}

/* 相手の見た番号の一覧が届いた。中身を使う前に見る */
static void heard(const SFS_SEEN *s)
{
#if !defined(SFS_NC_REUSE)           /* falsifier: 番号が 2 度使われても気づかない */
    for (INT k = 0; k < SFS_SEEN_MAX; k++)
        if (s[k].tab == sfs_tab.seen[0].tab && s[k].hi > sfs_tab.given && s[k].hi <= 0x7FFFFFFFUL) { rolled_back(); break; }
#endif
    if (!sfs_sync.heard) { sfs_sync.heard = 1; tab_save(); }       /* 待たせた番号は、表に書けたら渡す */
}

/* 版 (otab, oc) を置き換えたと言う版があるとき、番号 tab, c・中身の和 sum の版がそれか。
 * base (前の中身の和) が分かっていれば、中身も同じはず */
static BOOL is_that(UW otab, UW oc, UW base, UW tab, UW c, UW sum)
{
    return oc && otab == tab && oc == c && (!base || !sum || base == sum);
}

/* 並べる順。離れて書かれた版のうち、見せるのは一番先の物: 版の数、書いた台、中身の和。
 * どの台でも同じ答えになる。版が消えるかどうかには使わない */
static BOOL ahead(const SFS_ENT *a, const SFS_ENT *b)
{
    if (a->ver    != b->ver)    return a->ver    > b->ver;
    if (a->writer != b->writer) return a->writer > b->writer;
    if (a->sum    != b->sum)    return a->sum    > b->sum;
    return a->tab != b->tab ? a->tab > b->tab : a->c > b->c;
}

/* path に見せている版。NULL = 無い */
static SFS_ENT *shown(const char *path)
{
    SFS_ENT *s = NULL;
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (is_of(e, path) && !e->dead && !e->lost && (!s || ahead(e, s))) s = e;
    }
    return s;
}

/* 期限の過ぎた印を捨てる。消した版の番号は見てあるので、捨てても生き返らない */
static void marks_expire(void)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (e->used && e->dead && sfs_tab.hours / 24 - e->day > SFS_MARK_DAYS) { e->used = 0; tab_save(); }
    }
}

/* 空いた行。無ければ一番古い印をどける (黙っては捨てない) */
static SFS_ENT *row_free(void)
{
    SFS_ENT *mark = NULL;
    marks_expire();
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (!e->used) return e;
        if (e->dead && !e->cut && (!mark || e->seq < mark->seq)) mark = e;
    }
    if (mark) {
        sfs_stats.marks_dropped++;
        sf_puts("[sfs] version table full: the oldest delete mark goes: ");
        sf_puts(mark->path); sf_puts("\r\n");
        mark->used = 0;
        return mark;
    }
    sfs_stats.errors++; sf_puts("[sfs] version table full of files\r\n");
    return NULL;
}

/* この台で書いた (sum 0 = 消した) 版の行。この名前の、手元にある版を全部置き換える (beside: 置き
 * 換えず、横に並べる)。
 * found: 書いた所を見ていない (前の物から直したとは限らないので、相手は写しを残す) */
static SFS_ENT *row_mine(const char *path, UW sum, BOOL found, BOOL beside)
{
    SFS_ENT *e, *top = NULL, *s = shown(path);
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        e = &sfs_tab.e[i];
        if (is_of(e, path) && (!top || ahead(e, top))) top = e;
    }
    if (!s) s = top;
    UW ver  = top ? top->ver + 1 : !found;
    UW base = s && !found ? s->sum : 0, otab = s ? s->tab : 0, oc = s ? s->c : 0;
    if (beside) oc = 0;
    if (!top || beside) { if (!(e = row_free())) return NULL; }
    else {
        for (INT i = 0; i < SFS_ENT_MAX; i++) if (is_of(&sfs_tab.e[i], path)) sfs_tab.e[i].used = 0;
        e = top;
    }
    sf_memset(e, 0, (INT)sizeof(*e));
    sf_strncpy(e->path, path, SFS_PATH_MAX);
    e->ver = ver; e->writer = ver ? (UB)drpc_my_node : 0; e->sum = sum; e->base = base;
    e->tab = sfs_tab.seen[0].tab; e->c = ++sfs_tab.seen[0].hi;
    e->otab = otab; e->oc = oc;
    e->seq = ++sfs_tab.seq; e->day = sfs_tab.hours / 24;
    e->dead = sum == 0; e->found = found; e->used = 1;
    tab_save();
    return e;
}

/* 手元の中身の和。0 = 無い、1 = 同期しない大きさ、2 = *sum に入れた */
static INT file_sum(const char *path, UW *sum)
{
    INT fd = vfs_open(path);
    if (fd < 0) return 0;
    UW size = vfs_fsize(fd), got = 0, h = FNV0;
    if (size == 0 || size > SFS_MAX_FILE_SIZE) { vfs_close(fd); return 1; }
    UB buf[256];
    INT n;
    while ((n = vfs_read(fd, buf, sizeof buf)) > 0) { h = sf_fnv(h, buf, (UW)n); got += (UW)n; }
    vfs_close(fd);
    *sum = h ? h : 1;
    return got == size ? 2 : 1;
}

static void old_name(char *out, const char *path, UW sum)      /* out: SFS_PATH_MAX + 24 */
{
    static const char hex[] = "0123456789abcdef";
    const char *s = SFS_OLD "/", *nm = path + sizeof(SFS_ROOT);
    INT n = 0;
    while (*s) out[n++] = *s++;
    for (; *nm; nm++) out[n++] = *nm == '/' ? '_' : *nm;
    out[n++] = '.';
    for (INT i = 28; i >= 0; i -= 4) out[n++] = hex[(sum >> i) & 15];
    out[n] = 0;
}
/* from を path へ移す。path のフォルダが無ければ作る: 相手が作ったフォルダは、ここには無い */
static BOOL put_at(const char *from, const char *path)
{
    if (vfs_rename(from, path) == 0) return TRUE;
#if !defined(SFS_NC_NO_PARENT)       /* falsifier: 作らない */
    char d[SFS_PATH_MAX];
    sf_strncpy(d, path, SFS_PATH_MAX);
    for (INT i = (INT)sizeof(SFS_ROOT); d[i]; i++)
        if (d[i] == '/') { d[i] = 0; vfs_mkdir(d); d[i] = '/'; }
    return vfs_rename(from, path) == 0;
#else
    return FALSE;
#endif
}
static BOOL from_old(const char *path, UW sum)
{
    char o[SFS_PATH_MAX + 24];
    old_name(o, path, sum);
    return put_at(o, path);
}
static BOOL in_old(const char *path, UW sum)
{
    char o[SFS_PATH_MAX + 24];
    old_name(o, path, sum);
    INT fd = vfs_open(o);
    if (fd >= 0) vfs_close(fd);
    return fd >= 0;
}
static BOOL to_old(const char *from, const char *path, UW sum)
{
    char o[SFS_PATH_MAX + 24];
    old_name(o, path, sum);
    vfs_mkdir(SFS_OLD);
    if (vfs_rename(from, o) != 0) {
        sfs_stats.errors++;
        sf_puts("[sfs] cannot keep the old copy, so the new one is not taken: ");
        sf_puts(path); sf_puts("\r\n");
        return FALSE;
    }
    sfs_stats.kept_old++;
    sf_puts("[sfs] the losing copy is kept: "); sf_puts(o); sf_puts("\r\n");
    return TRUE;
}

/* 手元のファイルを表に合わせる。中身が表と違えば、この台が書いた新しい版。
 * wrote: 書いたと分かっている (FALSE で表に無い物は、表より前からある版 0)。
 * 返り値は file_sum と同じ: 0 = 無い、1 = 同期しない大きさ (表はそのまま)、2 = 表に載った */
static INT note_local(const char *path, BOOL wrote)
{
    UW sum;
    INT r = file_sum(path, &sum);
    SFS_ENT *s = shown(path);
    if (r == 1) return 1;
    BOOL first = FALSE;              /* 起動してから初めて、この名前を見る */
    for (INT i = 0; i < SFS_ENT_MAX; i++)
        if (is_of(&sfs_tab.e[i], path) && sfs_tab.e[i].look) { first = TRUE; sfs_tab.e[i].look = 0; }
#if defined(SFS_NC_SIBLING_ALWAYS)   /* falsifier: いつ見つけても、停電のせいと読む */
    first = TRUE;
#endif
    if (r == 0) {
        /* 見当たらない: 消したとは限らない (rm の途中かもしれない)。版は覚えたまま、相手から
         * 受け直す。写しが old にあれば、それを見せる */
        for (; s; s = shown(path)) {
            if (from_old(path, s->sum)) return 2;
            s->lost = 1;
            tab_save();
        }
        return 0;
    }
    for (INT i = 0; i < SFS_ENT_MAX; i++) {            /* 見当たらなかった物が、また見つかった */
        SFS_ENT *e = &sfs_tab.e[i];
        if (is_of(e, path) && e->lost && e->sum == sum && (!s || ahead(e, s))) { e->lost = 0; tab_save(); s = e; }
    }
    if (s && s->sum == sum) return 2;
#if !defined(SFS_NC_SIBLING_FOUND)   /* falsifier: 持っている別の版も、見つけた物と読む */
    /* 書いた所を見ていない物が、離れて書かれた別の版と同じ中身: 見せる物を替えた後、表に書く前に
     * 停電した。新しい版ではない。ファイルを表に合わせ直す。停電の跡は、起動して最初に見たときにある。
     * その後なら、人が選び直した (mv は sfs に知らせない。cp は、書いてから知らせるまでに隙間がある) */
    for (INT i = 0; i < SFS_ENT_MAX && s && !wrote && first; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (!is_of(e, path) || e->dead || e->lost || e->sum != sum) continue;
        for (; s->sum != sum; s = shown(path)) {
            if (in_old(path, s->sum)) { if (to_old(path, path, sum)) from_old(path, s->sum); break; }
            s->lost = 1;
        }
        tab_save();
        return 2;
    }
#endif
    /* 書いた所を見ていないのに、前の物の写しが old にある: 来た版を置いた後、表に書く前に停電した。
     * 前の物はまだ生きている */
    BOOL beside = !wrote && s && in_old(path, s->sum);
#if defined(SFS_NC_FOUND_REPLACES)   /* falsifier: 見つけた物は、いつも前の物を置き換える */
    beside = FALSE;
#endif
    return row_mine(path, sum, !wrote, beside) ? 2 : 1;
}

/* path の行を変える。消える行には呼び元が cut を付け、来た版は最後の行 (nw) に、または
 * 中身を待っていた行 (nw) として置いてある。ここで、要らなくなる行をさらに除き、見せる版を
 * 選び、/shared と old のファイルをそれに合わせてから、表を変える。tmp: nw の中身が SFS_TMP
 * にある。base: 前の中身の和がこれなら、置き換えられた物は old に残さない (ただの更新)。
 * FALSE = ファイルを動かせなかったか、表に空きが無い: 何も変えていない */
static BOOL change(const char *path, SFS_ENT *nw, BOOL tmp, UW base)
{
    SFS_ENT *last = &sfs_tab.e[SFS_ENT_MAX], *was = NULL, *now = NULL, *mark = NULL, *e, *y;
    BOOL written = FALSE, need = FALSE, room = !last->used, ok = TRUE;
    #define EACH(p) for (p = sfs_tab.e; p <= last; p++) if (is_of(p, path))
    EACH(e) {
        if (!e->dead && !e->lost && e != nw && (!was || ahead(e, was))) was = e;
        if (e->cut) continue;
        if (!e->dead) { if (!e->found) written = TRUE; }
        else if (!mark || ahead(e, mark)) { if (mark) mark->cut = 1; mark = e; }
        else e->cut = 1;
    }
    /* 印が効くのは、いつ書かれたか分からない物 (found) だけ。書かれた版が消えるのは、それを
     * 見た人が置き換えるか消したときだけ */
    EACH(e) if (!e->cut && e->found && !e->dead) {
        if (mark) { e->cut = 1; continue; }
        EACH(y) if (y != e && !y->cut && !y->dead && !y->lost && y->sum == e->sum && (!y->found || ahead(y, e))) { e->cut = 1; break; }
    }
    if (mark && written) mark->cut = 1;
    EACH(e) {
        if (e->cut) { if (e != last) room = TRUE; }
        else if (!e->dead && !e->lost && (!now || ahead(e, now))) now = e;
    }
    if (last->cut) room = TRUE;
    UW ws = was ? was->sum : 0, ns = now ? now->sum : 0;
    EACH(e) if (!e->cut && !e->dead && e != nw && ws && e->sum == ws) need = TRUE;     /* 見せないが、まだ生きている */
    if (!room && !row_free()) ok = FALSE;
    if (ok && ws != ns) {
#if defined(SFS_NC_NO_KEEP)          /* falsifier: 負けた物を残さない */
        if (was) vfs_unlink(path);
#else
        if (was && (need || ws != base)) ok = to_old(path, path, ws);
        else if (was && !now && vfs_unlink(path) != 0) { sfs_stats.errors++; ok = FALSE; }
#endif
        if (ok && now) {
            if (tmp && nw->sum == ns) { ok = put_at(SFS_TMP, path); tmp = FALSE; }
            else ok = from_old(path, ns);
            if (!ok && was) from_old(path, ws);
        }
    }
    if (ok && tmp && !nw->cut && nw->sum != ns) { ok = to_old(SFS_TMP, path, nw->sum); tmp = FALSE; }
    if (tmp) vfs_unlink(SFS_TMP);
    if (ok) EACH(e) if (e->cut) e->used = 0;
    if (ok && last->used) { e = row_free(); *e = *last; e->seq = ++sfs_tab.seq; e->day = sfs_tab.hours / 24; }
    last->used = 0;
    for (e = sfs_tab.e; e <= last; e++) e->cut = 0;
    if (ok) tab_save();
    return ok;
}

/* ---- 来た版をどうするか ---- */
enum {
    J_TAKE,      /* 受け取る */
    J_SAME,      /* 持っている */
    J_GONE,      /* 前に見て、置き換えたか消した版 */
    J_LEAVE      /* 触らない */
};
static INT judge(pk_node_t src, const SFS_PKT *pkt)
{
    /* 手元の物が同期しない大きさ: どの版か言えない。消さず、触らない */
    if (pkt->c == 0 || note_local(pkt->path, FALSE) == 1) return J_LEAVE;
    SFS_ENT *e = row_of(pkt->tab, pkt->c);
#if defined(SFS_NC_REUSE)
    if (e && !sf_streq(e->path, pkt->path)) return J_LEAVE;
#else
    if (e && (e->sum != pkt->sum || !sf_streq(e->path, pkt->path))) {      /* 同じ番号の、別の版 */
        if (!mine(e)) {              /* 書いた台が振り直すまで待つ。知らないなら、こちらの物を見せる */
            if (src < DNODE_MAX && src == pkt->writer) { e->tell = e->tell && e->tell != src + 1 ? TELL_ALL : (UB)(src + 1); sfs_sync.say = 1; }
            return J_LEAVE;
        }
        if (e->tab == sfs_tab.seen[0].tab) rolled_back();
        if (e->tab == pkt->tab && e->c == pkt->c) renew(e);
        e = NULL;
    }
#endif
#if defined(SFS_NC_LOST_IS_KNOWN)    /* falsifier: 中身の見当たらない版も、持っていると言う */
    if (e) return J_SAME;
#endif
    if (e) return e->lost ? J_TAKE : J_SAME;
#if !defined(SFS_NC_NO_GONE)         /* falsifier: 印が無ければ、消したことを忘れている */
    if (seen_has(sfs_tab.seen, pkt->tab, pkt->c)) {
#if !defined(SFS_NC_NO_STAND_IN)     /* falsifier: 新しい版が見当たらない間も、前の版を断る */
        if (pkt->sum && !shown(pkt->path))
            for (INT i = 0; i < SFS_ENT_MAX; i++)
                if (is_of(&sfs_tab.e[i], pkt->path) && sfs_tab.e[i].lost) return J_TAKE;
#endif
        return J_GONE;
    }
#endif
    return J_TAKE;
}

/* 来た版 (J_TAKE、tmp: 中身は SFS_TMP) を入れる、または持っている版 (J_SAME) が来た。送り手が
 * 見たのに持っていない、この名前の版は、置き換えられた物なので消える */
static BOOL accept(pk_node_t src, const SFS_PKT *pkt, INT j, BOOL tmp)
{
    const SFS_SEEN *his = (const SFS_SEEN *)pkt->data;
    SFS_ENT *nw = NULL, *e = row_of(pkt->tab, pkt->c);
    BOOL any = FALSE, lost = e && e->lost, old = FALSE;
    if (j == J_TAKE) {
        nw = e;
        if (lost) e->lost = 0;
        else {
            nw = &sfs_tab.e[SFS_ENT_MAX];
            sf_memset(nw, 0, (INT)sizeof(*nw));
            sf_strncpy(nw->path, pkt->path, SFS_PATH_MAX);
            nw->ver = pkt->ver; nw->writer = pkt->writer; nw->sum = pkt->sum; nw->base = pkt->base;
            nw->tab = pkt->tab; nw->c = pkt->c; nw->otab = pkt->otab; nw->oc = pkt->oc;
            nw->dead = pkt->sum == 0; nw->found = pkt->found; nw->used = 1;
        }
    }
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *x = &sfs_tab.e[i];
        if (!is_of(x, pkt->path) || x == nw || (x->tab == pkt->tab && x->c == pkt->c)) continue;
        BOOL gone = is_that(pkt->otab, pkt->oc, pkt->base, x->tab, x->c, x->sum);
        if (gone) old = TRUE;
#if !defined(SFS_NC_NO_HIS)          /* falsifier: 送り手の一覧を見ない */
        if (!pkt->more && !(x->dead && pkt->found) && seen_has(his, x->tab, x->c)) gone = TRUE;
#endif
#if defined(SFS_NC_PEER_WINS)        /* falsifier: 届いた方が勝つ (前の形) */
        gone = TRUE;
#endif
#if defined(SFS_NC_FORGET_LOSER)     /* falsifier: 数の順で負けた版は忘れる (監査-312 の前の形) */
        if (nw && !nw->dead && !x->dead && ahead(nw, x)) gone = TRUE;
#endif
        if (gone) x->cut = 1, any = TRUE;
    }
    if ((nw || any) && !change(pkt->path, nw, tmp, pkt->base)) { if (lost) e->lost = 1; return FALSE; }
    saw(src, pkt);
    if (old && renewed(pkt)) unsee(pkt->otab, pkt->oc);     /* 見たのは振り直す前の写し: 同じ番号の別の版はまだ知らない */
    if (pkt->in_sync || src >= DNODE_MAX) return TRUE;
    /* 送り手の知らない版を教える。入れられたときだけ: 両方の表がいっぱいだと、入れられない版を
     * 互いに送り続ける */
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *x = &sfs_tab.e[i];
        if (!is_of(x, pkt->path) || (x->tab == pkt->tab && x->c == pkt->c) || seen_has(his, x->tab, x->c)) continue;
        x->tell = x->tell && x->tell != src + 1 ? TELL_ALL : (UB)(src + 1);
        sfs_sync.say = 1;
    }
    return TRUE;
}

/* 相手がまだ持つ、もう無い版: 番号だけ伝える (sfs_boot_task が送る) */
static void tell_gone(pk_node_t to, UW tab, UW c)
{
    INT at = -1;
    for (INT i = 0; i < SFS_GONE_MAX; i++) {
        if (!sfs_sync.gone[i].c) { if (at < 0) at = i; }
        else if (sfs_sync.gone[i].to == to && sfs_sync.gone[i].tab == tab && sfs_sync.gone[i].c == c) return;
    }
    if (at >= 0) { sfs_sync.gone[at].tab = tab; sfs_sync.gone[at].c = c; sfs_sync.gone[at].to = to; }
}

/* もう無いと聞いた版を消す (写しは old へ)。FALSE = できなかった */
static BOOL drop_row(SFS_ENT *e)
{
    char path[SFS_PATH_MAX];
    UW tab = e->tab, c = e->c;
    sf_strncpy(path, e->path, SFS_PATH_MAX);
    if (note_local(path, FALSE) == 1) return FALSE;
    if (!(e = row_of(tab, c))) return TRUE;            /* 手元で書き換わっていた */
    BOOL had = !e->lost;
    e->cut = 1;
    if (!change(path, NULL, FALSE, 0)) return FALSE;
    if (had) { sf_puts("[sfs] deleted by the peer before: "); sf_puts(path); sf_puts("\r\n"); }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* 単一ノードへパケット送信                                            */
/* ------------------------------------------------------------------ */

/* 満杯の表の応答は 98 個・約 68 KB、受け側の網の枠は 16 KB (ベア x86)。用心に 8 個ごとに
 * 休む (QEMU では、休まなくても失われるのは見ていない)。送るのはシェルと sfs_boot_task
 * だけなので、眠ってよい */
static void pace(void)
{
    static UB n;
    if (++n % 8 == 0) tk_dly_tsk(20);
}

static void send_pkt_to(pk_node_t node_id, const SFS_PKT *pkt, UH len)
{
    pace();
    pmesh_send(node_id, SFS_PORT, (const UB *)pkt, len);
}

/* ------------------------------------------------------------------ */
/* 全ノードへパケット送信 (自ノードを除く、pmesh で中継)              */
/* ------------------------------------------------------------------ */

static void store_full(void);
static void ack(BOOL again);

/* 同期の応答で n パケットを送る前に、受け手が前の物を片付けるのを待つ。SFS_WINDOW を超える物は、前の
 * 物が全部片付いてから。待つ間も、表を保存し (応答は何分もかかりうる。その間に受け取った物が、停電で
 * 「見つけた物」になる)、自分の受け取った物を片付けて伝える: 互いに応答していると、両方が待ち続ける。
 * 何も聞けなければ、待たずに送る (抜ければ、受け手が頼み直す)。
 * FALSE = 応答をやめる: 相手が DEAD で SFS_DEAD_MS のあいだ何も片付かないか、頼み直してきた。
 * DEAD と見えただけではやめない: 戻ってきたばかりの台は、こちらがまだ DEAD と見ているうちに頼んでくる。
 * ALIVE と見えたことがあるかは問わない: 順番を待つ間に落ちた台は、応答の始めから DEAD */
static BOOL room(UW n)
{
#if !defined(SFS_NC_NO_WINDOW)       /* falsifier: 待たない */
    for (W ms = 0; ms < SFS_ACK_MS; ms += 50) {
        UW was = sfs_sync.got, fly = 0;
#if !defined(SFS_NC_DEAD_WAITS)      /* falsifier: 相手がいなくても、最後まで待つ */
        UB st = dnode_state((UB)sfs_sync.to);
        BOOL dead = st != DNODE_ALIVE && st != DNODE_SUSPECT;
#if defined(SFS_NC_SEEN_ONLY)        /* falsifier: 応答を始めてから ALIVE と見えた相手だけ、やめる */
        static BOOL seen;
        seen = st == DNODE_ALIVE || (seen && sfs_sync.sent);
        dead = dead && seen;
#endif
#if !defined(SFS_NC_LATE_VIEW)       /* falsifier: DEAD と見えたら、すぐやめる */
        dead = dead && ms >= SFS_DEAD_MS;
#endif
        if (dead || sfs_sync.reply[sfs_sync.to]) { sfs_sync.to = PK_NODE_NONE; return FALSE; }
#endif
        for (UW k = was; k < sfs_sync.sent && k < SFS_ENT_MAX; k++) fly += sfs_sync.cost[k];
        if (!fly || fly + n <= SFS_WINDOW) return TRUE;
#if !defined(SFS_NC_IDLE_WAIT)       /* falsifier: 待つ間、自分の仕事をしない */
        if (sfs_sync.dirty) tab_flush();
        store_full();
        ack(ms % 1000 == 0);
#endif
        tk_dly_tsk(50);
        if (sfs_sync.got != was) ms = 0;
    }
    sfs_sync.got = sfs_sync.sent;
#endif
    return TRUE;
}

static void broadcast_pkt(const SFS_PKT *pkt, UH len)
{
    if (drpc_my_node == 0xFF) return;   /* 非分散モード */
    pace();
    for (INT n = 0; n < DNODE_MAX; n++) {
        if ((UB)n == drpc_my_node) continue;
        pmesh_send((UB)n, SFS_PORT, (const UB *)pkt, len);
    }
}

/* 表の i 行目を送る: ファイルなら中身も、印なら DELETE。dst = PK_NODE_NONE は全員。met: 相手が
 * 持つ物も送る。中身は錠の外で読む: 途中で変わったら和が合わず、相手は書かない。
 * 0 = 送る物が無い、1 = 送った、-1 = 送れない (見当たらない、同期しない大きさ、番号がまだ表に
 * 書けていない) */
/* 表の行 e の中身がある所 (錠の中) */
static void where(const SFS_ENT *e, char *from)
{
    const SFS_ENT *s = e->dead ? NULL : shown(e->path);
    if (s && s->sum != e->sum) old_name(from, e->path, e->sum);
    else sf_strncpy(from, e->path, SFS_PATH_MAX);
}
/* 表の i 行目を送るのに要るパケットの数 */
static UW packets(INT i)
{
    char from[SFS_PATH_MAX + 24];
    INT  fd = -1;
    UW   n = 1;
    sfs_lock();
    if (sfs_tab.e[i].used && !sfs_tab.e[i].dead) { where(&sfs_tab.e[i], from); fd = vfs_open(from); }
    sfs_unlock();
    if (fd >= 0) { n += (vfs_fsize(fd) + SFS_CHUNK_SIZE - 1) / SFS_CHUNK_SIZE; vfs_close(fd); }
    return n > 255 ? 255 : n;
}
static INT send_row(INT i, pk_node_t dst, UB in_sync, UW nth, BOOL met)
{
    SFS_PKT pkt;
    char from[SFS_PATH_MAX + 24];
    sf_memset(&pkt, 0, (INT)sizeof(pkt));
    if (in_sync && sfs_tab.e[i].used) {
        UW n = packets(i);
        if (!room(n)) return -1;
        if (nth < SFS_ENT_MAX) sfs_sync.cost[nth] = (UB)n;
    }
    sfs_lock();
    const SFS_ENT *e = &sfs_tab.e[i];
    INT r = !e->used || (!met && e->met) ? 0 : e->lost ? -1 : 1;
#if !defined(SFS_NC_BEFORE_SAVE)     /* falsifier: 表に書く前に番号を渡す */
    if (r > 0 && e->tab == sfs_tab.seen[0].tab && e->c > sfs_sync.saved) r = -1;
#endif
    if (r > 0) {
        pkt.magic    = SFS_MAGIC;
        pkt.version  = SFS_VERSION;
        pkt.type     = e->dead ? SFS_FILE_DELETE : SFS_FILE_START;
        pkt.src_node = pk_node_v1(drpc_my_node);
        pkt.in_sync  = in_sync;
        pkt.chunk_idx = nth;
        sf_strncpy(pkt.path, e->path, SFS_PATH_MAX);
        pkt.writer = e->writer; pkt.found = e->found;
        pkt.ver = e->ver; pkt.sum = e->sum; pkt.base = e->base;
        pkt.tab = e->tab; pkt.c = e->c; pkt.otab = e->otab; pkt.oc = e->oc;
        for (INT k = 0; k < SFS_ENT_MAX; k++) if (k != i && is_of(&sfs_tab.e[k], e->path)) pkt.more = 1;
        pkt.chunk_len = my_list(pkt.data);
        where(e, from);
    }
    sfs_unlock();
    if (r <= 0) return r;

    INT fd = -1;
    if (pkt.type == SFS_FILE_START) {
        fd = vfs_open(from);
        if (fd < 0) {                /* old の写しが無い: 相手から受け直す (見せている物は note_local が見る) */
            sfs_lock();
            SFS_ENT *x = row_of(pkt.tab, pkt.c), *t = shown(pkt.path);
            if (x && t && t->sum != x->sum) { x->lost = 1; tab_save(); }
            sfs_unlock();
            return -1;
        }
        pkt.total_size = vfs_fsize(fd);
        if (pkt.total_size == 0 || pkt.total_size > SFS_MAX_FILE_SIZE) { vfs_close(fd); return -1; }
    }
    #define OUT() do { if (dst == PK_NODE_NONE) broadcast_pkt(&pkt, (UH)sizeof(pkt)); \
                       else send_pkt_to(dst, &pkt, (UH)sizeof(pkt)); } while (0)
    OUT();
    if (fd < 0) return 1;

    INT n;
    pkt.type = SFS_FILE_CHUNK;
    pkt.chunk_idx = 0;
    while ((n = vfs_read(fd, pkt.data, SFS_CHUNK_SIZE)) > 0) {
        pkt.chunk_len = (UH)n;
        OUT();
        sfs_stats.chunks_sent++;
        pkt.chunk_idx++;
    }
    #undef OUT
    vfs_close(fd);
    sfs_stats.files_sent++;
    return 1;
}
/* 手元で書いた・消した版を全員へ。番号を表に書けなかったら、書けた後に送る */
static BOOL send_mine(const SFS_ENT *e)
{
    INT r = send_row((INT)(e - sfs_tab.e), PK_NODE_NONE, 0, 0, TRUE);
    if (r < 0) { sfs_lock(); sfs_tab.e[e - sfs_tab.e].tell = TELL_ALL; sfs_unlock(); }
    return r > 0;
}

/* ------------------------------------------------------------------ */
/* sfs_push — ファイルを全 ALIVE ノードへ転送                         */
/* ------------------------------------------------------------------ */

void sfs_push(const char *path)
{
    if (!sfs_path_ok(path) || !vfs_ready) return;

    SFS_ENT *e = NULL;
    UW ver = 0;
    sfs_lock();
    tab_load();
    if (note_local(path, TRUE) == 2 && (e = shown(path)) != NULL) ver = e->ver;   /* 群れの外でも版は付ける: 戻ったときに効く */
    sfs_unlock();
    tab_flush();
    if (!e || drpc_my_node == 0xFF) return;

    if (!send_mine(e)) return;
    sf_puts("[sfs] pushed \"");
    sf_puts(path);
    sf_puts("\"  ver=");
    sf_putdec(ver);
    sf_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* sfs_delete — ファイル削除を全 ALIVE ノードへ伝播 (消した印を残す)  */
/* ------------------------------------------------------------------ */

void sfs_delete(const char *path)
{
    if (!sfs_path_ok(path) || !vfs_ready) return;

    sfs_lock();
    tab_load();
    /* 呼び元が消してからここまでに、相手から同じ物が届き直していることがある */
    UW sum;
    if (file_sum(path, &sum) == 2)
        for (INT i = 0; i < SFS_ENT_MAX; i++)
            if (is_of(&sfs_tab.e[i], path) && sfs_tab.e[i].sum == sum) { vfs_unlink(path); break; }
    SFS_ENT *e = row_mine(path, 0, FALSE, FALSE);
    sfs_unlock();
    tab_flush();
    if (!e || drpc_my_node == 0xFF) return;

    send_mine(e);
    sfs_stats.files_deleted++;
    sf_puts("[sfs] delete broadcast: \"");
    sf_puts(path);
    sf_puts("\"\r\n");
}

/* ------------------------------------------------------------------ */
/* sfs_boot_sync — 全 ALIVE ノードとの同期を頼む                      */
/* ------------------------------------------------------------------ */

/* 別の関数: send_end と同じ */
static __attribute__((noinline)) W sync_request(pk_node_t node)
{
    if (vfs_ready) {
        sfs_lock();
        tab_load();
        sfs_sync.from = node; sfs_sync.done = sfs_sync.past = sfs_sync.acked = 0; sfs_sync.quiet = 0; sfs_sync.told = 0;
        for (INT i = 0; i < SFS_ENT_MAX; i++) sfs_tab.e[i].met = 0;
        sfs_unlock();
    }
    if (++sfs_sync.round == 0) sfs_sync.round = 1;
    SFS_PKT pkt;
    sf_memset(&pkt, 0, (INT)sizeof(pkt));
    pkt.magic    = SFS_MAGIC;
    pkt.version  = SFS_VERSION;
    pkt.type     = SFS_SYNC_REQ;
    pkt.in_sync  = sfs_sync.round;
    pkt.src_node = pk_node_v1(drpc_my_node);
    sfs_lock();
    pkt.chunk_len = my_list(pkt.data);
    sfs_unlock();

    W r = pmesh_send(node, SFS_PORT, (const UB *)&pkt, (UH)sizeof(pkt));
    if (r >= 0) {
        sf_puts("[sfs] sync request sent to node ");
        sf_putdec(node);
        sf_puts("\r\n");
    }
    return r;
}

/* 見えているピア全員と。受信は同時に 1 ファイルなので、sfs_work が 1 台ずつ頼む */
static BOOL sync_each(void)
{
    BOOL any = FALSE;
    for (INT n = 0; n < DNODE_MAX; n++)
        if ((UB)n != drpc_my_node && dnode_state((UB)n) == DNODE_ALIVE) { sfs_sync.want[n] = 1; any = TRUE; }
    return any;
}

void sfs_boot_sync(void)
{
    if (drpc_my_node == 0xFF) return;
    if (!sync_each()) sf_puts("[sfs] sync request: no peer reachable\r\n");
}

/* sfs_boot_task の待ち。その間、net_task が残した仕事をする */
static void sfs_work(void);
static void rest(W ms)
{
    for (; ms > 0; ms -= TICK) { sfs_work(); tk_dly_tsk(TICK); }
}

/* 起動直後は誰も ALIVE でなく、送っても経路が無い。最初のピアが見えるまで待つ */
void sfs_first_sync(void)
{
    do rest(1000); while (!sync_each());
}

void sfs_boot_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;

    sfs_first_sync();
    for (;;) {
        rest(60 * 60 * 1000);
        sfs_lock();
        tab_load();
        UW h = ++sfs_tab.hours;
        tab_save();
        sfs_unlock();
        if (h % 24 == 0) sync_each();
    }
}

/* ------------------------------------------------------------------ */
/* sfs_rx — UDP 受信コールバック                                       */
/* ------------------------------------------------------------------ */

/* SYNC_REQ への応答: 表の全部と、最後に件数。全部のファイルを読むので sfs_boot_task が
 * 行う (エントリ表 8 KB は static)。錠は 1 件ずつ: 待つ net_task を長く止めない */
static void sync_scan(void)
{
    static VFS_DIRENT entries[32];
    sfs_lock();
    tab_load();
    sfs_unlock();
    INT n = vfs_readdir(SFS_ROOT, entries, 32);
    for (INT e = 0; e < n; e++) {
        if (entries[e].is_dir) continue;

        /* "/shared/" + name。長すぎる名前は切らずに飛ばす */
        char fpath[SFS_PATH_MAX];
        INT pi = 0;
        const char *root = SFS_ROOT "/", *nm = entries[e].name;
        while (*root) fpath[pi++] = *root++;
        while (*nm && pi < SFS_PATH_MAX - 1) fpath[pi++] = *nm++;
        fpath[pi] = '\0';
        if (*nm || !sfs_path_ok(fpath)) continue;
        sfs_lock();
        note_local(fpath, FALSE);
        sfs_unlock();
    }
    /* 表にあってディスクに無い物 */
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        sfs_lock();
        SFS_ENT *t = &sfs_tab.e[i];
        if (t->used && !t->dead && !t->lost) note_local(t->path, FALSE);
        sfs_unlock();
    }
    sfs_lock();
    marks_expire();
    sfs_unlock();
}

/* 表の全部を dst へ。in_sync = 0: 相手が送ってこなかった (met でない) 物だけ。
 * 送った件数を返す。*whole = FALSE: 送れない物があった */
static UW send_all(pk_node_t dst, UB in_sync, BOOL *whole)
{
    UW cnt = 0;
    *whole = TRUE;
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        if (in_sync && sfs_sync.to == PK_NODE_NONE) break;           /* room がやめた */
        INT r = send_row(i, dst, in_sync, cnt, in_sync != 0);
        if (r > 0) { cnt++; if (in_sync) sfs_sync.sent = cnt; } else if (r < 0) *whole = FALSE;
    }
    return cnt;
}

/* 応答の始まり (seen: 見た番号) と終わり (NULL: 件数と、全部は送れなかったか)。
 * 別の関数: パケット (624 B) を、表の走査の深いスタックの下に置かない */
static __attribute__((noinline)) void send_edge(pk_node_t dst, UB round, const SFS_SEEN *seen, UW cnt, UB more)
{
    SFS_PKT p;
    sf_memset(&p, 0, (INT)sizeof(p));
    p.magic    = SFS_MAGIC;
    p.version  = SFS_VERSION;
    p.type     = seen ? SFS_SYNC_SEEN : SFS_SYNC_END;
    p.src_node = pk_node_v1(drpc_my_node);
    p.in_sync  = round;
    p.total_size = cnt;
    p.more     = more;
    if (seen) {
        p.chunk_len = (UH)(SFS_SEEN_MAX * (INT)sizeof(SFS_SEEN));
        sf_memcpy(p.data, seen, p.chunk_len);
    }
    send_pkt_to(dst, &p, (UH)sizeof(p));
}

static void sync_reply(pk_node_t src_node, UB round)
{
    static SFS_SEEN seen[SFS_SEEN_MAX];
    BOOL whole;
    /* 読み通す前に: その間に同じ頼みがもう一度届くことがある */
    sfs_sync.out = round; sfs_sync.to = src_node; sfs_sync.sent = sfs_sync.got = 0;
    sync_scan();
#if !defined(SFS_NC_BEFORE_SAVE)
    if (sfs_tab.seen[0].hi > sfs_sync.saved) { sfs_sync.dirty = 1; tab_flush(); }
#endif
    sfs_lock();
    my_list(seen);                   /* 送る前の写し: 途中で変わった物は含めない。表に書けていない番号は入らない */
    sfs_unlock();
    send_edge(src_node, round, seen, 0, 0);
    UW cnt = send_all(src_node, round, &whole);
    BOOL cut = sfs_sync.to == PK_NODE_NONE || !room(SFS_WINDOW + 1);      /* 件数は、全部が片付いてから */
#if defined(SFS_NC_LOST_OFFERS)      /* falsifier: 送れない物があると言わない */
    whole = TRUE;
#endif
    /* 全部は送れなかったと伝える: 受け取った台が、見た番号を自分の物にすると「見た番号なのに
     * 持っていない物」を消した物と読む */
#if !defined(SFS_NC_CUT_IS_END)      /* falsifier: やめたのに、送った件数で終わったと言う */
    /* やめた: 相手が落ちていなかったら、合わない件数を見て頼み直す */
    if (cut) cnt = SFS_ENT_MAX + 1;
#endif
    send_edge(src_node, round, NULL, cnt, !whole);
    sfs_sync.to = PK_NODE_NONE;

    sf_puts(cut ? "[sfs] sync response given up: node " : "[sfs] sync response sent to node ");
    sf_putdec(src_node);
    sf_puts("\r\n");
}

/* もう無い版の番号を、相手ごとに 1 パケットで。同期の途中の相手には、済んで、その代わりの物を
 * 送った後で */
static __attribute__((noinline)) void send_gone(void)
{
    SFS_PKT p;
    for (INT i = 0; i < SFS_GONE_MAX; i++) {
        pk_node_t to = sfs_sync.gone[i].to;
        if (!sfs_sync.gone[i].c || to == sfs_sync.from) continue;
        UW n = 0, d[2], tab = sfs_sync.gone[i].tab;
        sf_memset(&p, 0, (INT)sizeof(p));
        p.magic    = SFS_MAGIC;
        p.version  = SFS_VERSION;
        p.type     = SFS_VER_GONE;
        p.src_node = pk_node_v1(drpc_my_node);
        sfs_lock();
        for (INT k = i; k < SFS_GONE_MAX; k++) {
            if (!sfs_sync.gone[k].c || sfs_sync.gone[k].to != to || sfs_sync.gone[k].tab != tab) continue;
            d[0] = sfs_sync.gone[k].tab; d[1] = sfs_sync.gone[k].c;
            sf_memcpy(p.data + 8 * n++, d, 8);
            sfs_sync.gone[k].c = 0;
        }
        for (INT k = 0; k < SFS_SEEN_MAX; k++)          /* どこまで見たか: 番号が 2 度使われたと、書いた台が気づく */
            if (sfs_tab.seen[k].tab == tab && sfs_tab.seen[k].hi > p.c) { p.tab = tab; p.c = sfs_tab.seen[k].hi; }
        sfs_unlock();
        p.total_size = n; p.chunk_len = (UH)(8 * n);
        send_pkt_to(to, &p, (UH)sizeof(p));
    }
}

static void take_gone(const SFS_PKT *pkt, UH len)
{
    UW d[2];
    BOOL twice = FALSE;              /* この知らせで、番号が 2 度使われたと分かった */
    UW   had = sfs_sync.had;         /* rolled_back が 0 にする前の値 */
#if !defined(SFS_NC_REUSE)
    if (pkt->tab == sfs_tab.seen[0].tab && pkt->c > sfs_tab.given && pkt->c <= 0x7FFFFFFFUL) { rolled_back(); twice = TRUE; }
#endif
    for (UW k = 0; k < pkt->total_size && k < SFS_GONE_MAX && len >= sizeof(SFS_PKT) - SFS_CHUNK_SIZE + 8 * (k + 1); k++) {
        sf_memcpy(d, pkt->data + 8 * k, 8);
        SFS_ENT *e = row_of(d[0], d[1]);
        /* 起動してから渡した番号: 無いのは、戻る前にその番号だった版。それより前の番号は、戻した写しにも
         * 相手にも同じ版だった物で、本当に無い。(戻した後にもう一度起動していると、どちらか言えない。
         * 消す方に倒す: 写しは old に残る。残す方だと、消した物が全部の台に戻る) */
#if defined(SFS_NC_GONE_RENEWS)      /* falsifier: 起動の前に渡した番号も、振り直す */
        had = 0;
#endif
        if (e && twice && d[1] > had) renew(e);
        else if (!e || drop_row(e)) see(d[0], d[1], d[1]);
    }
}

/* 1 件が片付いた: 頼んだ同期の分なら順番どおりか見て、相手も持つと覚える。件数だけでは、
 * 2 度届いた 1 件が、届かなかった 1 件を隠す */
static void settled(pk_node_t src, const SFS_PKT *pkt)
{
    SFS_ENT *e = row_of(pkt->tab, pkt->c);
    if (!of_sync(src, pkt)) return;
#if !defined(SFS_NC_COUNT_ONLY)      /* falsifier: 件数だけを見る */
    if (pkt->chunk_idx == sfs_sync.done)
#endif
        sfs_sync.done++;
    if (e) e->met = 1;
}

/* 応答の 1 件を見終わった (受け取った・断った・壊れていた)。送り手は、それを聞いて次を送る */
static void past(pk_node_t src, const SFS_PKT *pkt)
{
    if (of_sync(src, pkt) && pkt->chunk_idx >= sfs_sync.past && pkt->chunk_idx < SFS_ENT_MAX) sfs_sync.past = pkt->chunk_idx + 1;
}

/* それを伝える (sfs_boot_task)。again: 変わっていなくても (前のが届かなかったかもしれない) */
static __attribute__((noinline)) void ack(BOOL again)
{
    SFS_PKT p;
    if (sfs_sync.from == PK_NODE_NONE || !sfs_sync.past || (sfs_sync.past == sfs_sync.acked && !again)) return;
    sf_memset(&p, 0, (INT)sizeof(p));
    sfs_lock();
    p.magic     = SFS_MAGIC;
    p.version   = SFS_VERSION;
    p.type      = SFS_SYNC_ACK;
    p.src_node  = pk_node_v1(drpc_my_node);
    p.in_sync   = sfs_sync.round;
    p.chunk_idx = sfs_sync.acked = sfs_sync.past;
    pk_node_t to = sfs_sync.from;
    sfs_unlock();
    if (to != PK_NODE_NONE) pmesh_send(to, SFS_PORT, (const UB *)&p, (UH)(sizeof(p) - SFS_CHUNK_SIZE));
}

/* 途中で切れた: 1 分後から頼み直す */
static void sync_failed(pk_node_t n)
{
    sf_puts("[sfs] sync incomplete with node "); sf_putdec(n); sf_puts("\r\n");
    if (n >= DNODE_MAX) return;
#if !defined(SFS_NC_NO_RETRY)        /* falsifier: 切れた同期を頼み直さない */
    if (!sfs_sync.want[n]) sfs_sync.want[n] = (UH)(SFS_RETRY << sfs_sync.fails[n]);
#endif
    if (sfs_sync.fails[n] < 5) sfs_sync.fails[n]++;
}

/* 相手の持つ物が全部片付いた: 相手の見た番号は、私も見たことになる。その番号の版を相手が
 * 送ってこなかったなら、誰かが置き換えたか消した。先に私も消す (写しは old へ): 番号だけもらうと、
 * もう無い版を、私が生きていると言い続ける。印は残す (期限までは手元で効く)。FALSE = 消せない
 * 物があり、番号ももらわない */
static BOOL join(void)
{
#if !defined(SFS_NC_NO_DROP)         /* falsifier: 番号だけもらう */
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (e->used && !e->dead && !e->met && seen_has(sfs_sync.seen, e->tab, e->c) && !drop_row(e)) return FALSE;
    }
#endif
#if !defined(SFS_NC_NO_JOIN)         /* falsifier: 消すだけで、番号はもらわない */
    for (INT k = 0; k < SFS_SEEN_MAX; k++) see(sfs_sync.seen[k].tab, sfs_sync.seen[k].lo, sfs_sync.seen[k].hi);
#endif
    return TRUE;
}

static void sync_edge(pk_node_t src, const SFS_PKT *pkt, UH len)
{
    if (src >= DNODE_MAX) return;
    sfs_lock();
    BOOL mine = of_sync(src, pkt);
    if (pkt->type == SFS_SYNC_SEEN) {
        if (len >= sizeof(SFS_PKT) - SFS_CHUNK_SIZE + sizeof(sfs_sync.seen)) {
            heard((const SFS_SEEN *)pkt->data);          /* ask_lists の答え (回 0) も、ここだけ */
            if (mine) { sf_memcpy(sfs_sync.seen, pkt->data, (INT)sizeof(sfs_sync.seen)); sfs_sync.told = sfs_sync.round; }
        }
        sfs_unlock();
        return;
    }
    BOOL full = told(src, pkt) && pkt->total_size == sfs_sync.done;
    if (mine) sfs_sync.from = PK_NODE_NONE;
    if (full && !pkt->more) full = join();
    if (full) sfs_sync.fails[src] = 0;
    sfs_unlock();
    if (!mine) return;
    if (full) { sf_puts("[sfs] in sync with node "); sf_putdec(src); sf_puts("\r\n"); }
    else sync_failed(src);
    sfs_sync.rest[src] = 1;
}

/* 起動した台が、番号を渡せるように、見える全員へ一覧だけを聞く (1 台に 1 パケット、回 0 の
 * SYNC_REQ。答えは回 0 の SYNC_SEEN)。1 台ずつの同期を待つと、答えない台 (/shared の無い台も
 * ALIVE と見える) 1 台ごとに 30 秒かかる。別の関数: send_edge と同じ */
static __attribute__((noinline)) void ask_lists(void)
{
    SFS_PKT p;
    sf_memset(&p, 0, (INT)sizeof(p));
    p.magic    = SFS_MAGIC;
    p.version  = SFS_VERSION;
    p.type     = SFS_SYNC_REQ;
    p.src_node = pk_node_v1(drpc_my_node);
    sfs_lock();
    p.chunk_len = my_list(p.data);
    sfs_unlock();
    for (INT n = 0; n < DNODE_MAX; n++)
        if ((UB)n != drpc_my_node && dnode_state((UB)n) == DNODE_ALIVE) send_pkt_to((pk_node_t)n, &p, (UH)sizeof(p));
}

/* 一覧だけを聞かれた */
static __attribute__((noinline)) void send_list(pk_node_t dst)
{
    static SFS_SEEN seen[SFS_SEEN_MAX];
    sfs_lock();
    tab_load();
    my_list(seen);
    sfs_unlock();
    send_edge(dst, 0, seen, 0, 0);
}

/* sfs_boot_task がする仕事: 表の保存、net_task が決めた返事、頼まれた応答、済んだ同期の
 * 相手が持っていない物、同期を頼む・頼み直す */
static void sfs_work(void)
{
    BOOL whole;
    if (sfs_sync.dirty) tab_flush();
    if (sfs_sync.say) {
        sfs_sync.say = 0;
        for (INT i = 0; i < SFS_ENT_MAX; i++) {
            sfs_lock();
            UB t = sfs_tab.e[i].used ? sfs_tab.e[i].tell : 0;
            if (sfs_tab.e[i].tab == sfs_tab.seen[0].tab && sfs_tab.e[i].c > sfs_sync.saved) t = 0;   /* 表に書けた後で */
            else sfs_tab.e[i].tell = 0;
            sfs_unlock();
            if (t) send_row(i, t == TELL_ALL ? PK_NODE_NONE : (pk_node_t)(t - 1), 0, 0, TRUE);
        }
    }
    if (!sfs_sync.heard && sfs_tab_ok && sfs_tab.seen[0].hi > sfs_tab.given) {
#if !defined(SFS_NC_NO_ASK)          /* falsifier: 1 台ずつの同期が答える台に当たるのを待つ */
        if (sfs_sync.held++ % SFS_SOON == 0) ask_lists();
#else
        if (++sfs_sync.held % SFS_RETRY == 0) sync_each();
#endif
    }
    store_full();
    ack(sfs_sync.quiet % (1000 / TICK) == 3);
    UB last = sfs_sync.turn;
#if defined(SFS_NC_LOWEST_FIRST)     /* falsifier: いつも番号の小さい台から */
    last = DNODE_MAX - 1;
#endif
    for (INT k = 1; k <= DNODE_MAX; k++) {       /* 答えない台の頼み直しが、まだ頼んでいない台を待たせない */
        INT n = (last + k) % DNODE_MAX;
        UB r = sfs_sync.reply[n];
        if (sfs_sync.hello[n]) { sfs_sync.hello[n] = 0; send_list((pk_node_t)n); }
        if (r) { sfs_sync.reply[n] = 0; sync_reply((pk_node_t)n, r); }
        if (sfs_sync.rest[n])  { sfs_sync.rest[n] = 0; sync_scan(); send_all((pk_node_t)n, 0, &whole); }
        if (sfs_sync.want[n] && --sfs_sync.want[n] == 0) {
            if (sfs_sync.from != PK_NODE_NONE) sfs_sync.want[n] = 1;            /* 1 台ずつ */
            else if (dnode_state((UB)n) != DNODE_ALIVE) sfs_sync.want[n] = SFS_RETRY;
            else if (sfs_sync.turn = (UB)n, sync_request((pk_node_t)n) < 0) { sfs_sync.from = PK_NODE_NONE; sync_failed((pk_node_t)n); }
        }
    }
    send_gone();
    if (sfs_sync.from != PK_NODE_NONE && ++sfs_sync.quiet > SFS_QUIET) {
        pk_node_t n = sfs_sync.from;
        sfs_sync.from = PK_NODE_NONE;
        sync_failed(n);
    }
}

/* 片付いたか (錠の中): 持っている版、もう無い版 */
static void refuse(pk_node_t src, const SFS_PKT *pkt, INT j)
{
    if (j == J_LEAVE) return;
    if (j == J_SAME && !accept(src, pkt, j, FALSE)) return;
    if (j == J_GONE && pkt->sum) {           /* 捨てた印を相手がまだ持つのは、構わない */
        if (src < DNODE_MAX) tell_gone(src, pkt->tab, pkt->c);
        sf_puts("[sfs] replaced or deleted here before: "); sf_puts(pkt->path); sf_puts("\r\n");
    }
    settled(src, pkt);
}

/* 届いた中身を別名で書く: 全部書けてから置き換えるので、途中で失敗しても古い版が残る。4 KB ずつ:
 * 1 度に書くと、その間 vfs が塞がり、net_task が待つ */
static BOOL write_tmp(void)
{
    UW  at = 0, n;
    vfs_mkdir(SFS_ROOT);
    INT fd = vfs_create(SFS_TMP);
    if (fd < 0) return FALSE;
    for (; at < sfs_rx_state.received; at += n) {
        n = sfs_rx_state.received - at;
        if (n > 4096) n = 4096;
        if (vfs_write(fd, sfs_rx_state.buf + at, n) != (INT)n) break;
    }
    vfs_close(fd);
    if (at < sfs_rx_state.received) { vfs_unlink(SFS_TMP); return FALSE; }
    return TRUE;
}

/* 書いた物を版として入れる (錠の中) */
static BOOL store_rx(pk_node_t src, const SFS_PKT *head, BOOL ok)
{
    if (ok) ok = accept(src, head, J_TAKE, TRUE);
    if (ok) {
        sfs_stats.files_received++;
        sf_puts("[sfs] received \"");
        sf_puts(head->path);
        sf_puts("\"  ");
        sf_putdec(sfs_rx_state.received);
        sf_puts(" bytes  ver=");
        sf_putdec(head->ver);
        sf_puts("\r\n");
    } else {
        sfs_stats.errors++;
        sf_puts("[sfs] write failed: ");
        sf_puts(head->path);
        sf_puts("\r\n");
    }
    return ok;
}

/* 大きい物を書く (sfs_boot_task)。書くのは錠の外。full の間、net_task は SFS_TMP と受信バッファに
 * 触らない */
static void store_full(void)
{
    if (!sfs_rx_state.full) return;
    const SFS_PKT *head = &sfs_rx_state.head;
    pk_node_t src = sfs_rx_state.src;
#if !defined(SFS_NC_JUDGE_EARLY)     /* falsifier: 書く前にだけ見る */
    BOOL ok = write_tmp();
    sfs_lock();
    INT j = judge(src, head);        /* 書く間に、手元で書かれた・消されたかもしれない */
#else
    sfs_lock();
    INT j = judge(src, head);
    sfs_unlock();
    BOOL ok = write_tmp();
    sfs_lock();
#endif
    if (j != J_TAKE) { if (ok) vfs_unlink(SFS_TMP); refuse(src, head, j); }
    else if (store_rx(src, head, ok)) settled(src, head);
    past(src, head);
    sfs_rx_state.full = 0;
    sfs_unlock();
}

/* 届いた印 (錠の中) */
static BOOL take_mark(pk_node_t src, const SFS_PKT *pkt)
{
    BOOL had = shown(pkt->path) != NULL;
    if (!accept(src, pkt, J_TAKE, FALSE)) return FALSE;
    if (had && !shown(pkt->path)) {
        sfs_stats.files_deleted++;
        sf_puts("[sfs] deleted (remote): \"");
        sf_puts(pkt->path);
        sf_puts("\"\r\n");
    }
    return TRUE;
}

void sfs_rx(pk_node_t src_node, UH dst_port, const UB *data, UH len)
{
    (void)dst_port;

    if (len < (UH)(sizeof(SFS_PKT) - SFS_CHUNK_SIZE)) return;  /* ヘッダ最小長 */
    const SFS_PKT *pkt = (const SFS_PKT *)data;

    if (pkt->magic   != SFS_MAGIC)   return;
    if (pkt->version != SFS_VERSION) return;
    if (pkt->src_node == drpc_my_node) return;   /* 自分からのエコー防止 */
    if (!vfs_ready) return;

    if (src_node == sfs_sync.from) sfs_sync.quiet = 0;
    if (pkt->type == SFS_SYNC_REQ) {
        if (src_node >= DNODE_MAX || len < sizeof(SFS_PKT)) return;
        sfs_lock();
        tab_load();
        heard((const SFS_SEEN *)pkt->data);
        sfs_unlock();
#if !defined(SFS_NC_TWICE_IS_NEW)    /* falsifier: 2 度届いた頼みを、頼み直しと読む */
        if (pkt->in_sync && src_node == sfs_sync.to && pkt->in_sync == sfs_sync.out) return;     /* いま答えている */
#endif
        if (pkt->in_sync) sfs_sync.reply[src_node] = pkt->in_sync;
        else sfs_sync.hello[src_node] = 1;
        return;
    }
    if (pkt->type == SFS_SYNC_ACK) {
        if (src_node == sfs_sync.to && pkt->in_sync == sfs_sync.out && pkt->chunk_idx > sfs_sync.got && pkt->chunk_idx <= sfs_sync.sent) sfs_sync.got = pkt->chunk_idx;
        return;
    }
    if (pkt->type == SFS_SYNC_SEEN || pkt->type == SFS_SYNC_END) { sync_edge(src_node, pkt, len); return; }
    INT j;
    sfs_lock();
    tab_load();
    if (pkt->type == SFS_VER_GONE) take_gone(pkt, len);
    /* 相手が送ってきたパス。START と DELETE は一覧つきなので、全部届いた物だけ */
    if (!sfs_path_ok(pkt->path) || (pkt->type != SFS_FILE_CHUNK && len < sizeof(SFS_PKT))) { sfs_unlock(); return; }

    if (pkt->type == SFS_FILE_START || pkt->type == SFS_FILE_DELETE) heard((const SFS_SEEN *)pkt->data);
    switch (pkt->type) {

    /* ---- ファイル転送開始 ----------------------------------------- */
    case SFS_FILE_START:
        if (pkt->total_size == 0 || pkt->total_size > SFS_MAX_FILE_SIZE || pkt->sum == 0) break;
        j = judge(src_node, pkt);
        if (j != J_TAKE) { refuse(src_node, pkt, j); past(src_node, pkt); break; }
        if (sfs_rx_state.full) {     /* 前の物をまだ書いている: 後で同期する */
            if (!pkt->in_sync) soon(src_node);
            break;
        }

        /* 進行中の受信があれば破棄 */
        sf_memset(&sfs_rx_state, 0, (INT)sizeof(sfs_rx_state));
        sf_strncpy(sfs_rx_state.path, pkt->path, SFS_PATH_MAX);
        sfs_rx_state.total_size  = pkt->total_size;
        sf_memcpy(&sfs_rx_state.head, pkt, (INT)sizeof(SFS_PKT));
        sfs_rx_state.src         = src_node;
        sfs_rx_state.active      = 1;

        sf_puts("[sfs] START \"");
        sf_puts(pkt->path);
        sf_puts("\"  size=");
        sf_putdec(pkt->total_size);
        sf_puts("\r\n");
        break;

    /* ---- データチャンク ------------------------------------------- */
    case SFS_FILE_CHUNK:
        if (!sfs_rx_state.active) break;
        if (!sf_streq(sfs_rx_state.path, pkt->path)) break;
        if (pkt->src_node != sfs_rx_state.head.src_node || pkt->sum != sfs_rx_state.head.sum) break;
        if (pkt->chunk_idx != sfs_rx_state.next_chunk) break;  /* 順序外は破棄 */
        if (pkt->chunk_len == 0 || pkt->chunk_len > SFS_CHUNK_SIZE) break;
        if (len < sizeof(SFS_PKT) - SFS_CHUNK_SIZE + pkt->chunk_len) break;  /* 届いた長さを超える */
        if (sfs_rx_state.received + pkt->chunk_len > sfs_rx_state.total_size) break;

        sf_memcpy(sfs_rx_state.buf + sfs_rx_state.received,
                  pkt->data, pkt->chunk_len);
        sfs_rx_state.received   += pkt->chunk_len;
        sfs_rx_state.next_chunk++;
        sfs_stats.chunks_received++;

        /* 全チャンク受信完了チェック */
        if (sfs_rx_state.received == sfs_rx_state.total_size) {
            const SFS_PKT *head = &sfs_rx_state.head;
            sfs_rx_state.active = 0;
            if (sf_sum(sfs_rx_state.buf, sfs_rx_state.received) != head->sum) {
                sfs_stats.errors++;
                sf_puts("[sfs] damaged on the way, not written: ");
                sf_puts(head->path); sf_puts("\r\n");
                past(src_node, head);
                break;
            }
            if (sfs_rx_state.received > SFS_DIRECT) { sfs_rx_state.full = 1; break; }
            /* 受信中に手元で書かれた・消されたかもしれない */
            j = judge(src_node, head);
            if (j != J_TAKE) refuse(src_node, head, j);
            else if (store_rx(src_node, head, write_tmp())) settled(src_node, head);
            past(src_node, head);
        }
        break;

    /* ---- 消した印 ------------------------------------------------- */
    case SFS_FILE_DELETE:
        if (pkt->sum != 0) break;
        j = judge(src_node, pkt);
        if (j != J_TAKE) refuse(src_node, pkt, j);
        else if (take_mark(src_node, pkt)) settled(src_node, pkt);
        past(src_node, pkt);
        break;

    default:
        break;
    }
    sfs_unlock();
}

/* ------------------------------------------------------------------ */
/* sfs_stat — 統計と消した印の一覧を表示                              */
/* ------------------------------------------------------------------ */

void sfs_stat(void)
{
    sf_puts("[sfs] stats:\r\n");
    sf_puts("  files_sent=");     sf_putdec(sfs_stats.files_sent);
    sf_puts("  files_received="); sf_putdec(sfs_stats.files_received);
    sf_puts("  files_deleted=");  sf_putdec(sfs_stats.files_deleted);
    sf_puts("\r\n");
    sf_puts("  chunks_sent=");    sf_putdec(sfs_stats.chunks_sent);
    sf_puts("  chunks_received=");sf_putdec(sfs_stats.chunks_received);
    sf_puts("  errors=");         sf_putdec(sfs_stats.errors);
    sf_puts("  kept_old=");       sf_putdec(sfs_stats.kept_old);
    sf_puts("  marks_dropped=");  sf_putdec(sfs_stats.marks_dropped);
    sf_puts("  seen_dropped=");   sf_putdec(sfs_stats.seen_dropped);
    sf_puts("\r\n");

    sf_puts("[sfs] tombstones:\r\n");
    INT any = 0;
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        if (!sfs_tab.e[i].used || !sfs_tab.e[i].dead) continue;
        sf_puts("  "); sf_puts(sfs_tab.e[i].path); sf_puts("\r\n");
        any++;
    }
    if (!any) sf_puts("  (none)\r\n");
}

/* ------------------------------------------------------------------ */
/* sfs_list — /shared/ 以下のファイルを一覧表示                       */
/* ------------------------------------------------------------------ */

void sfs_list(void)
{
    if (!vfs_ready) {
        sf_puts("[sfs] disk not available\r\n");
        return;
    }

    static VFS_DIRENT entries[32];      /* 8 KB: シェルのスタックに載らない */
    INT n = vfs_readdir(SFS_ROOT, entries, 32);
    if (n < 0) {
        sf_puts("[sfs] " SFS_ROOT " not found (no files yet)\r\n");
        return;
    }

    sf_puts("[sfs] " SFS_ROOT ":\r\n");
    for (INT e = 0; e < n; e++) {
        if (entries[e].is_dir) continue;
        sf_puts("  "); sf_puts(entries[e].name);
        sf_puts("  ("); sf_putdec(entries[e].size); sf_puts(" B)\r\n");
    }
    if (n == 0) sf_puts("  (empty)\r\n");
}
