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

/* 版の表 (sfs-versions.md): /shared のファイルと消した印。ディスクの SFS_VERS に
 * 置く。触るのはシェル (push・delete)、net_task (sfs_rx)、sfs_boot_task なので
 * sfs_mtx の中だけで。送信は錠の外で行う (pmesh_send は net_task を待ちうる)。 */
#define SFS_VERS      SFS_ROOT "/.sfs_ver"
#define SFS_VERS_TMP  SFS_ROOT "/.sfs_ver.tmp"
#define SFS_TAB_MAGIC 0x32564653UL     /* "SFV2" LE */

typedef struct {
    char path[SFS_PATH_MAX];
    UW   ver, sum, base;     /* 版の数、中身の和 (印は 0)、前の中身の和 */
    UW   seq;                /* この表での通し番号 (変わるたびに新しい) */
    UW   day;                /* 印を付けた日 (hours / 24)               */
    UB   writer, used, dead;
    UB   met;                /* 今の同期で相手が送ってきた              */
    UB   lost;               /* 手元に見当たらない: 版だけ覚えている    */
} SFS_ENT;

static struct {
    UW      magic, tab;      /* tab: 表を作るたびに変わる id            */
    UW      seq;
    UW      hours;           /* この台が動いていた時間の合計            */
    struct { UW tab, seq; } peer[DNODE_MAX];   /* 最後まで済んだ同期での相手の seq */
    SFS_ENT e[SFS_ENT_MAX];
    UW      check;           /* ここまでの和 */
} sfs_tab;
static BOOL sfs_tab_ok;      /* 読んだか、新しく作った */
static ID   sfs_mtx, flush_mtx;   /* flush_mtx は外側: 表を書く人は 1 人 */

/* 自分が頼んだ同期: 誰に、いくつ片付いたか */
/* reply・rest: sfs_boot_task への頼み (相手ごと)。dirty: 表がディスクと違う */
static struct { pk_node_t from; UW done; UB dirty; UB reply[DNODE_MAX], rest[DNODE_MAX]; } sfs_sync;

static void sfs_lock(void)   { if (sfs_mtx > 0) tk_loc_mtx(sfs_mtx, TMO_FEVR); }
static void sfs_unlock(void) { if (sfs_mtx > 0) tk_unl_mtx(sfs_mtx); }

/* 受信バッファ (1 ファイルのみ同時受信) */
static struct {
    char  path[SFS_PATH_MAX];
    UW    total_size;
    UW    received;          /* 受信済みバイト数 */
    UW    next_chunk;        /* 期待する次のチャンク番号 */
    UB    active;
    SFS_PKT head;            /* START のヘッダ (版) */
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
    sfs_sync.from = PK_NODE_NONE;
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
 * (sfs_boot_task と、手元で書いた・消したシェル)。書く前に止まっても失う物は無い:
 * 中身の同じ版どうしは judge が合わせ、印は相手が持っている。 */
static void tab_save(void) { sfs_sync.dirty = 1; }

static void tab_flush(void)
{
#if !defined(SFS_NC_MARK_RAM)        /* falsifier: [sfs-ver] v1 v3 v5 v13 (前の形: 再起動で忘れる) */
    static UB copy[sizeof(sfs_tab)];               /* flush_mtx の中だけ */
    if (flush_mtx > 0) tk_loc_mtx(flush_mtx, TMO_FEVR);
    sfs_lock();
    BOOL go = sfs_sync.dirty && sfs_tab_ok;
    sfs_sync.dirty = 0;
    if (go) {
        sfs_tab.check = sf_sum(&sfs_tab, (UW)((UB *)&sfs_tab.check - (UB *)&sfs_tab));
        sf_memcpy(copy, &sfs_tab, (INT)sizeof(copy));
    }
    sfs_unlock();
    if (go) {
        vfs_mkdir(SFS_ROOT);
        INT fd = vfs_create(SFS_VERS_TMP);
        BOOL ok = FALSE;
        if (fd >= 0) {
            ok = vfs_write(fd, copy, sizeof(copy)) == (INT)sizeof(copy);
            vfs_close(fd);
            ok = ok && vfs_rename(SFS_VERS_TMP, SFS_VERS) == 0;
        }
        if (!ok) { sfs_stats.errors++; sf_puts("[sfs] version table not saved\r\n"); }
    }
    if (flush_mtx > 0) tk_unl_mtx(flush_mtx);
#endif
}

static void tab_load(void)
{
    if (sfs_tab_ok) return;
    INT fd = vfs_open(SFS_VERS), n = 0;
    if (fd >= 0) { n = vfs_read(fd, &sfs_tab, sizeof(sfs_tab)); vfs_close(fd); }
    if (n != (INT)sizeof(sfs_tab) || sfs_tab.magic != SFS_TAB_MAGIC ||
        sfs_tab.check != sf_sum(&sfs_tab, (UW)((UB *)&sfs_tab.check - (UB *)&sfs_tab))) {
        if (fd >= 0) sf_puts("[sfs] version table unreadable: starting a new one\r\n");
        SYSTIM t; tk_get_otm(&t);
        sf_memset(&sfs_tab, 0, (INT)sizeof(sfs_tab));
        sfs_tab.magic = SFS_TAB_MAGIC;
        sfs_tab.tab   = (UW)t.lo * 2654435761UL + drpc_my_node + 1;
    }
    sfs_tab_ok = TRUE;
}

static SFS_ENT *ent_find(const char *path)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++)
        if (sfs_tab.e[i].used && sf_streq(sfs_tab.e[i].path, path)) return &sfs_tab.e[i];
    return NULL;
}

/* 期限の過ぎた印を捨てる。捨てても生き返らない (judge の GONE) */
static void marks_expire(void)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (e->used && e->dead && sfs_tab.hours / 24 - e->day > SFS_MARK_DAYS) e->used = 0;
    }
}

/* path の枠。無ければ空き、それも無ければ一番古い印をどける (黙っては捨てない) */
static SFS_ENT *ent_take(const char *path)
{
    SFS_ENT *e = ent_find(path), *free = NULL, *mark = NULL;
    if (e) return e;
    marks_expire();
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        e = &sfs_tab.e[i];
        if (!e->used) { if (!free) free = e; }
        else if (e->dead && (!mark || e->seq < mark->seq)) mark = e;
    }
    if (!free && mark) {
        sfs_stats.marks_dropped++;
        sf_puts("[sfs] version table full: the oldest delete mark goes: ");
        sf_puts(mark->path); sf_puts("\r\n");
        free = mark;
    }
    if (!free) { sfs_stats.errors++; sf_puts("[sfs] version table full of files\r\n"); return NULL; }
    sf_memset(free, 0, (INT)sizeof(*free));
    sf_strncpy(free->path, path, SFS_PATH_MAX);
    free->used = 1;
    return free;
}

static void ent_set(SFS_ENT *e, UW ver, UB writer, UW sum, UW base)
{
    e->ver = ver; e->writer = writer; e->sum = sum; e->base = base;
    e->dead = (sum == 0); e->lost = 0; e->day = sfs_tab.hours / 24;
    e->seq = ++sfs_tab.seq;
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

/* 手元のファイルを表に合わせる。中身が表と違えば、この台が書いた新しい版。
 * wrote: 書いたと分かっている (FALSE で表に無い物は、表より前からある版 0)。
 * 返り値は file_sum と同じ: 0 = 無い、1 = 同期しない大きさ (表はそのまま)、2 = 表に載った */
static INT note_local(const char *path, BOOL wrote)
{
    UW sum;
    INT r = file_sum(path, &sum);
    SFS_ENT *e = ent_find(path);
    if (r == 0 && e && !e->dead && !e->lost) {
        /* 見当たらない: 消したとは限らない (rm の途中かもしれない)。版は覚えたまま、
         * 相手から受け直す */
        e->lost = 1;
        tab_save();
    }
    if (r != 2) return r;
    if (e && !e->dead && e->sum == sum) { e->lost = 0; return 2; }
    BOOL known = e != NULL;
    if (!e && !(e = ent_take(path))) return 1;
    if (known || wrote) ent_set(e, e->ver + 1, (UB)drpc_my_node, sum, e->sum);
    else                ent_set(e, 0, 0, sum, 0);
    tab_save();
    return 2;
}

static void old_name(char *out, const SFS_ENT *e)      /* out: SFS_PATH_MAX + 48 */
{
    static const char hex[] = "0123456789abcdef";
    const char *s = SFS_OLD "/", *nm = e->path + sizeof(SFS_ROOT);
    INT n = 0;
    while (*s) out[n++] = *s++;
    for (; *nm; nm++) out[n++] = *nm == '/' ? '_' : *nm;
    char d[12]; INT k;
    UW part[2] = { e->ver, e->writer };
    for (INT i = 0; i < 2; i++) {
        out[n++] = i ? '-' : '.';
        k = 0; do { d[k++] = (char)('0' + part[i] % 10); part[i] /= 10; } while (part[i]);
        while (k) out[n++] = d[--k];
    }
    out[n++] = '-';
    for (INT i = 28; i >= 0; i -= 4) out[n++] = hex[(e->sum >> i) & 15];
    out[n] = 0;
}

/* 手元の版が来た版に負けた。来た版がその次の版なら要らない (base)、でなければ old へ */
static BOOL keep_old(const SFS_ENT *e, UW base)
{
    if (!e || e->dead || e->lost || e->sum == base) return TRUE;
#if defined(SFS_NC_NO_KEEP)          /* falsifier: [sfs-ver] v2 v5 v9 */
    vfs_unlink(e->path);
    return TRUE;
#else
    char to[SFS_PATH_MAX + 48];
    old_name(to, e);
    vfs_mkdir(SFS_OLD);
    if (vfs_rename(e->path, to) != 0) {
        sfs_stats.errors++;
        sf_puts("[sfs] cannot keep the old copy, so the new one is not taken: ");
        sf_puts(e->path); sf_puts("\r\n");
        return FALSE;
    }
    sfs_stats.kept_old++;
    sf_puts("[sfs] the losing copy is kept: "); sf_puts(to); sf_puts("\r\n");
    return TRUE;
#endif
}

/* 来た版をどうするか */
enum { J_TAKE, J_SAME, J_OLD, J_GONE, J_LEAVE };
static INT judge(pk_node_t src, const SFS_PKT *pkt)
{
    /* 手元の物が同期しない大きさ: どの版か言えない。消さず、触らない */
    if (note_local(pkt->path, FALSE) == 1) return J_LEAVE;
    SFS_ENT *e = ent_find(pkt->path);
#if !defined(SFS_NC_NO_GONE)         /* falsifier: [sfs-ver] v5 v7 */
    /* 前の同期で相手が持っていた物を、私は知らない = 持っていて消し、印を捨てた */
    if (!e && src < DNODE_MAX && pkt->seq != 0 && sfs_tab.peer[src].tab == pkt->tab &&
        pkt->seq <= sfs_tab.peer[src].seq) return J_GONE;
#endif
#if !defined(SFS_NC_LOST_IS_KNOWN)   /* falsifier: [sfs-ver] v11 */
    if (e && e->lost && pkt->sum != 0) return J_TAKE;
#endif
    if (!e) return J_TAKE;
    BOOL up = pkt->ver != e->ver ? pkt->ver > e->ver :
              pkt->writer != e->writer ? pkt->writer > e->writer : pkt->sum > e->sum;
#if defined(SFS_NC_PEER_WINS)        /* falsifier: [sfs-ver] v1 v3 v10 v16 (前の形: 届いた方が勝つ) */
    up = TRUE;
#endif
    if (e->sum == pkt->sum) {        /* 中身は同じ (印どうしも): 版だけ合わせる */
        if (up && (pkt->ver != e->ver || pkt->writer != e->writer)) {
            ent_set(e, pkt->ver, pkt->writer, pkt->sum, pkt->base);
            tab_save();
        }
        return J_SAME;
    }
    return up ? J_TAKE : J_OLD;
}

/* ------------------------------------------------------------------ */
/* 単一ノードへパケット送信                                            */
/* ------------------------------------------------------------------ */

static void send_pkt_to(pk_node_t node_id, const SFS_PKT *pkt, UH len)
{
    pmesh_send(node_id, SFS_PORT, (const UB *)pkt, len);
}

/* ------------------------------------------------------------------ */
/* 全ノードへパケット送信 (自ノードを除く、pmesh で中継)              */
/* ------------------------------------------------------------------ */

static void broadcast_pkt(const SFS_PKT *pkt, UH len)
{
    if (drpc_my_node == 0xFF) return;   /* 非分散モード */
    for (INT n = 0; n < DNODE_MAX; n++) {
        if ((UB)n == drpc_my_node) continue;
        pmesh_send((UB)n, SFS_PORT, (const UB *)pkt, len);
    }
}

/* 表の 1 件を送る: ファイルなら中身も、印なら DELETE。dst = PK_NODE_NONE は全員。
 * 錠の外で呼ぶ (e は写し)。中身が途中で変わったら和が合わず、相手は書かない。 */
static void send_ent(pk_node_t dst, const SFS_ENT *e, UW tab, UB in_sync)
{
    SFS_PKT pkt;
    sf_memset(&pkt, 0, (INT)sizeof(pkt));
    pkt.magic    = SFS_MAGIC;
    pkt.version  = SFS_VERSION;
    pkt.type     = e->dead ? SFS_FILE_DELETE : SFS_FILE_START;
    pkt.src_node = pk_node_v1(drpc_my_node);
    pkt.in_sync  = in_sync;
    sf_strncpy(pkt.path, e->path, SFS_PATH_MAX);
    pkt.writer = e->writer; pkt.ver = e->ver; pkt.sum = e->sum; pkt.base = e->base;
    pkt.seq    = e->seq;    pkt.tab = tab;

    INT fd = -1;
    if (!e->dead) {
        fd = vfs_open(e->path);
        if (fd < 0) return;
        pkt.total_size = vfs_fsize(fd);
    }
    #define OUT() do { if (dst == PK_NODE_NONE) broadcast_pkt(&pkt, (UH)sizeof(pkt)); \
                       else send_pkt_to(dst, &pkt, (UH)sizeof(pkt)); } while (0)
    OUT();
    if (fd < 0) return;

    INT n;
    pkt.type = SFS_FILE_CHUNK;
    while ((n = vfs_read(fd, pkt.data, SFS_CHUNK_SIZE)) > 0) {
        pkt.chunk_len = (UH)n;
        OUT();
        sfs_stats.chunks_sent++;
        pkt.chunk_idx++;
    }
    #undef OUT
    vfs_close(fd);
    sfs_stats.files_sent++;
}

/* ------------------------------------------------------------------ */
/* sfs_push — ファイルを全 ALIVE ノードへ転送                         */
/* ------------------------------------------------------------------ */

void sfs_push(const char *path)
{
    if (!sfs_path_ok(path) || !vfs_ready) return;

    SFS_ENT e; UW tab;
    sfs_lock();
    tab_load();
    BOOL ok = note_local(path, TRUE) == 2;     /* 群れの外でも版は付ける: 戻ったときに効く */
    if (ok) e = *ent_find(path);
    tab = sfs_tab.tab;
    sfs_unlock();
    tab_flush();
    if (!ok || drpc_my_node == 0xFF) return;

    send_ent(PK_NODE_NONE, &e, tab, 0);
    sf_puts("[sfs] pushed \"");
    sf_puts(path);
    sf_puts("\"  ver=");
    sf_putdec(e.ver);
    sf_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* sfs_delete — ファイル削除を全 ALIVE ノードへ伝播 (消した印を残す)  */
/* ------------------------------------------------------------------ */

void sfs_delete(const char *path)
{
    if (!sfs_path_ok(path) || !vfs_ready) return;

    SFS_ENT m; UW tab;
    sfs_lock();
    tab_load();
    SFS_ENT *e = ent_take(path);
    if (e) {
        /* 呼び元が消してからここまでに、相手から同じ物が届き直していることがある */
        UW sum;
        if (!e->dead && file_sum(path, &sum) == 2 && sum == e->sum) vfs_unlink(path);
        ent_set(e, e->ver + 1, (UB)drpc_my_node, 0, e->sum);
        tab_save();
        m = *e;
    }
    tab = sfs_tab.tab;
    sfs_unlock();
    tab_flush();
    if (!e || drpc_my_node == 0xFF) return;

    send_ent(PK_NODE_NONE, &m, tab, 0);
    sfs_stats.files_deleted++;
    sf_puts("[sfs] delete broadcast: \"");
    sf_puts(path);
    sf_puts("\"\r\n");
}

/* ------------------------------------------------------------------ */
/* sfs_boot_sync — 全 ALIVE ノードへ SYNC_REQ を送信                  */
/* ------------------------------------------------------------------ */

static W sync_request(pk_node_t node)
{
    if (vfs_ready) {
        sfs_lock();
        tab_load();
        sfs_sync.from = node; sfs_sync.done = 0;
        for (INT i = 0; i < SFS_ENT_MAX; i++) sfs_tab.e[i].met = 0;
        sfs_unlock();
    }
    SFS_PKT pkt;
    sf_memset(&pkt, 0, (INT)sizeof(pkt));
    pkt.magic    = SFS_MAGIC;
    pkt.version  = SFS_VERSION;
    pkt.type     = SFS_SYNC_REQ;
    pkt.src_node = pk_node_v1(drpc_my_node);

    W r = pmesh_send(node, SFS_PORT, (const UB *)&pkt, (UH)sizeof(pkt));
    if (r >= 0) {
        sf_puts("[sfs] sync request sent to node ");
        sf_putdec(node);
        sf_puts("\r\n");
    }
    return r;
}

void sfs_boot_sync(void)
{
    if (drpc_my_node == 0xFF) return;

    INT sent = 0;
    for (INT n = 0; n < DNODE_MAX; n++)
        if ((UB)n != drpc_my_node && sync_request((UB)n) >= 0) sent++;
    if (!sent) sf_puts("[sfs] sync request: no peer reachable\r\n");
}

/* sfs_boot_task の待ち。その間、net_task が残した仕事をする */
static void sfs_work(void);
static void rest(W ms)
{
    for (; ms > 0; ms -= 250) { sfs_work(); tk_dly_tsk(250); }
}

/* 見えているピアに 1 台ずつ頼む (受信は同時に 1 ファイルなので、全員に同時に
 * 頼むと応答が混ざる) */
static BOOL sync_each(void)
{
    BOOL any = FALSE;
    for (INT n = 0; n < DNODE_MAX; n++) {
        if ((UB)n == drpc_my_node || dnode_state((UB)n) != DNODE_ALIVE) continue;
        sync_request((UB)n);
        any = TRUE;
        rest(3000);
    }
    return any;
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
 * 送った件数を返す */
static UW send_all(pk_node_t dst, UB in_sync)
{
    UW cnt = 0;
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        sfs_lock();
        SFS_ENT e = sfs_tab.e[i];
        UW tab = sfs_tab.tab;
        sfs_unlock();
        if (!e.used || e.lost || (!in_sync && e.met)) continue;
        send_ent(dst, &e, tab, in_sync);
        cnt++;
    }
    return cnt;
}

/* 別の関数: パケット (616 B) を、表の走査の深いスタックの下に置かない */
static __attribute__((noinline)) void send_end(pk_node_t dst, UW tab, UW seq, UW cnt)
{
    SFS_PKT end;
    sf_memset(&end, 0, (INT)sizeof(end));
    end.magic    = SFS_MAGIC;
    end.version  = SFS_VERSION;
    end.type     = SFS_SYNC_END;
    end.src_node = pk_node_v1(drpc_my_node);
    end.tab      = tab;
    end.seq      = seq;
    end.total_size = cnt;
    send_pkt_to(dst, &end, (UH)sizeof(end));
}

static void sync_reply(pk_node_t src_node)
{
    sync_scan();
    sfs_lock();
    UW tab = sfs_tab.tab, seq = sfs_tab.seq;   /* 送る前の番号: 途中で変わった物は含めない */
    sfs_unlock();
    send_end(src_node, tab, seq, send_all(src_node, 1));

    sf_puts("[sfs] sync response sent to node ");
    sf_putdec(src_node);
    sf_puts("\r\n");
}

/* 1 件が片付いた: 頼んだ同期の分なら数え、相手も持つと覚える */
static void settled(pk_node_t src, const SFS_PKT *pkt)
{
    SFS_ENT *e = ent_find(pkt->path);
    if (src != sfs_sync.from || !pkt->in_sync) return;
    sfs_sync.done++;
    if (e) e->met = 1;
}

static void sync_end(pk_node_t src, const SFS_PKT *pkt)
{
    sfs_lock();
    BOOL mine = src == sfs_sync.from && src < DNODE_MAX;
    BOOL full = mine && pkt->total_size == sfs_sync.done;
    if (mine) sfs_sync.from = PK_NODE_NONE;
    if (full) {
        sfs_tab.peer[src].tab = pkt->tab;
        sfs_tab.peer[src].seq = pkt->seq;
        tab_save();
    }
    sfs_unlock();
    if (!mine) return;
    sf_puts(full ? "[sfs] in sync with node " : "[sfs] sync incomplete with node ");
    sf_putdec(src); sf_puts("\r\n");
    if (src < DNODE_MAX) sfs_sync.rest[src] = 1;
}

/* sfs_boot_task がする仕事: 頼まれた応答、済んだ同期の相手が持っていない物、表の保存 */
static void sfs_work(void)
{
    for (INT n = 0; n < DNODE_MAX; n++) {
        if (sfs_sync.reply[n]) { sfs_sync.reply[n] = 0; sync_reply((pk_node_t)n); }
        if (sfs_sync.rest[n])  { sfs_sync.rest[n] = 0; sync_scan(); send_all((pk_node_t)n, 0); }
    }
    if (sfs_sync.dirty) tab_flush();
}

/* 自分の方が新しい (e の写しを相手だけに)、または消した物だった (印を全員に) */
static void answer(pk_node_t src, const SFS_PKT *pkt, INT j)
{
    SFS_ENT e; UW tab; BOOL ok;
    sfs_lock();
    SFS_ENT *p = j == J_GONE ? ent_take(pkt->path) : ent_find(pkt->path);
    ok = p != NULL;
    if (ok && j == J_GONE) {
        ent_set(p, pkt->ver + 1, (UB)drpc_my_node, 0, 0);   /* base 0: 相手は old に残す */
        tab_save();
        sf_puts("[sfs] deleted here before: "); sf_puts(pkt->path); sf_puts("\r\n");
    }
    if (ok) e = *p;
    tab = sfs_tab.tab;
    sfs_unlock();
    if (ok) send_ent(j == J_GONE ? PK_NODE_NONE : src, &e, tab, 0);
}

/* 届いたファイルを書く (錠の中)。別名で全部書けてから置き換える: 途中で失敗しても
 * 古い版が残る */
static BOOL store_rx(const SFS_PKT *head)
{
    SFS_ENT *e = ent_find(head->path);
    vfs_mkdir(SFS_ROOT);
    INT  fd = vfs_create(SFS_TMP);
    BOOL ok = FALSE;
    if (fd >= 0) {
        ok = vfs_write(fd, sfs_rx_state.buf, sfs_rx_state.received) == (INT)sfs_rx_state.received;
        vfs_close(fd);
        ok = ok && keep_old(e, head->base) && vfs_rename(SFS_TMP, head->path) == 0;
        if (!ok) vfs_unlink(SFS_TMP);
    }
    if (ok && (e = ent_take(head->path)) != NULL) {
        ent_set(e, head->ver, head->writer, head->sum, head->base);
        tab_save();
    }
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

/* 届いた印 (錠の中) */
static BOOL take_mark(const SFS_PKT *pkt)
{
    SFS_ENT *e = ent_find(pkt->path);
    BOOL had = e && !e->dead && !e->lost;
    if (!keep_old(e, pkt->base)) return FALSE;
    if (had && e->sum == pkt->base && vfs_unlink(pkt->path) != 0) { sfs_stats.errors++; return FALSE; }
    if ((e = ent_take(pkt->path)) != NULL) {
        ent_set(e, pkt->ver, pkt->writer, 0, pkt->base);
        tab_save();
    }
    if (had) {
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

    if (pkt->type == SFS_SYNC_REQ) { if (src_node < DNODE_MAX) sfs_sync.reply[src_node] = 1; return; }
    if (pkt->type == SFS_SYNC_END) { sync_end(src_node, pkt); return; }
    if (!sfs_path_ok(pkt->path)) return;         /* 相手が送ってきたパス */

    INT j = J_SAME;
    sfs_lock();
    tab_load();

    switch (pkt->type) {

    /* ---- ファイル転送開始 ----------------------------------------- */
    case SFS_FILE_START:
        if (pkt->total_size == 0 || pkt->total_size > SFS_MAX_FILE_SIZE || pkt->sum == 0) break;
        j = judge(src_node, pkt);
        if (j == J_LEAVE) break;
        if (j != J_TAKE) { settled(src_node, pkt); break; }

        /* 進行中の受信があれば破棄 */
        sf_memset(&sfs_rx_state, 0, (INT)sizeof(sfs_rx_state));
        sf_strncpy(sfs_rx_state.path, pkt->path, SFS_PATH_MAX);
        sfs_rx_state.total_size  = pkt->total_size;
        sf_memcpy(&sfs_rx_state.head, pkt, (INT)(sizeof(SFS_PKT) - SFS_CHUNK_SIZE));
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
                break;
            }
            /* 受信中に手元で書かれた・消されたかもしれない */
            j = judge(src_node, head);
            if (j == J_LEAVE) break;
            if (j == J_TAKE) { if (!store_rx(head)) break; j = J_SAME; }
            settled(src_node, head);
        }
        break;

    /* ---- 消した印 ------------------------------------------------- */
    case SFS_FILE_DELETE:
        if (pkt->sum != 0) break;
        j = judge(src_node, pkt);
        if (j == J_LEAVE || (j == J_TAKE && !take_mark(pkt))) break;
        if (j == J_TAKE || j == J_GONE) j = J_SAME;    /* 捨てた印を相手がまだ持つだけ */
        settled(src_node, pkt);
        break;

    default:
        break;
    }
    sfs_unlock();
    if (j == J_OLD || j == J_GONE) answer(src_node, pkt, j);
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
