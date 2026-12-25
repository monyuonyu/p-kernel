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

/* 版の表 (sfs-versions.md): /shared のファイルと消した印。ディスクの SFS_VERS に
 * 置く。触るのはシェル (push・delete)、net_task (sfs_rx)、sfs_boot_task なので
 * sfs_mtx の中だけで。送信は錠の外で行う (pmesh_send は net_task を待ちうる)。 */
#define SFS_VERS      SFS_ROOT "/.sfs_ver"
#define SFS_VERS_TMP  SFS_ROOT "/.sfs_ver.tmp"
#define SFS_TAB_MAGIC 0x33564653UL     /* "SFV3" LE */

typedef struct {
    char path[SFS_PATH_MAX];
    UW   ver, sum, base;     /* 版の数、中身の和 (印は 0)、前の中身の和 */
    UW   tab, c;             /* この版の番号: 書いた台の表の id と、その台の何回目か (c 0 = 分からない) */
    UW   seq;                /* この表で変わった順 (古い印から捨てる) */
    UW   day;                /* 印を付けた日 (hours / 24)               */
    UB   writer, used, dead;
    UB   met;                /* 今の同期で相手が送ってきた (2: 前の版も全部見た相手から、同じ物を) */
    UB   lost;               /* 手元に見当たらない: 版だけ覚えている    */
    UB   back;               /* lost の後、覚えていた版より古い物で受け直した */
    UB   part;               /* この版の前の版を全部は見ていない: 印でも捨てない */
    UB   tell;               /* sfs_boot_task が送る: 相手 + 1、TELL_ALL = 全員 */
} SFS_ENT;
#define TELL_ALL 0xFF

typedef struct {
    UW       magic, seq;
    UW       hours;          /* この台が動いていた時間の合計            */
    SFS_SEEN seen[SFS_SEEN_MAX];   /* 見た番号。[0] は自分: {表の id, 1, 書いた回数} */
    SFS_ENT  e[SFS_ENT_MAX];
    UW       check;          /* ここまでの和 */
} SFS_TAB;
static SFS_TAB sfs_tab;
static BOOL sfs_tab_ok;      /* 読んだか、新しく作った */
static ID   sfs_mtx, flush_mtx;   /* flush_mtx は外側: 表を書く人は 1 人 */

/* 自分が頼んだ同期: 誰に、いくつ片付いたか */
/* reply・rest・want・say: sfs_boot_task への頼み (相手ごと)。dirty: 表がディスクと違う */
static struct {
    pk_node_t from; UW done;
    UW   saved;              /* ディスクの表にある、自分の書いた回数 */
    UW   quiet;              /* from から何も届かない時間 (TICK) */
    UB   dirty, say;         /* say: tell の付いた件がある */
    UB   reply[DNODE_MAX], rest[DNODE_MAX], fails[DNODE_MAX];
    UH   want[DNODE_MAX];    /* あと何 TICK で同期を頼むか (0 = 頼まない) */
} sfs_sync;
#define TICK       250                    /* sfs_boot_task の一回り (ms) */
#define SFS_SOON   (10 * 1000 / TICK)     /* 配りが抜けたと気づいてから */
#define SFS_RETRY  (60 * 1000 / TICK)     /* 途中で切れた後。切れるたびに倍、32 分まで */
#define SFS_QUIET  (30 * 1000 / TICK)     /* これだけ黙っていたら切れた */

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
 * 中身の同じ版どうしは judge が合わせ、印は相手が持っている。ただし自分の番号は、表に
 * 書くまで誰にも渡さない (saved): 止まった後に同じ番号をもう一度使うと、相手は新しい物を
 * 「前に見た物」と読む。 */
static void tab_save(void) { sfs_sync.dirty = 1; }

static void tab_flush(void)
{
#if !defined(SFS_NC_MARK_RAM)        /* falsifier: [sfs-ver] v1 v3 v5 v13 (前の形: 再起動で忘れる) */
    static SFS_TAB copy;                           /* flush_mtx の中だけ */
    if (flush_mtx > 0) tk_loc_mtx(flush_mtx, TMO_FEVR);
    sfs_lock();
    BOOL go = sfs_sync.dirty && sfs_tab_ok;
    sfs_sync.dirty = 0;
    if (go) {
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
        if (ok) sfs_sync.saved = copy.seen[0].hi;
        else { sfs_stats.errors++; sf_puts("[sfs] version table not saved\r\n"); }
    }
    if (flush_mtx > 0) tk_unl_mtx(flush_mtx);
#else
    sfs_sync.saved = sfs_tab.seen[0].hi;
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
        /* 前の表と同じ id になると、新しい物が「前に見た物」に見える。起動からの時刻だけでは
         * 数百通りしかない */
        SYSTIM t; UW id = 0;
        tk_get_otm(&t);
#if !defined(SFS_NC_SAME_ID)         /* falsifier: [sfs-ver] xg */
        (void)sign_entropy((unsigned char *)&id, (int)sizeof id);
#endif
        id ^= (UW)t.lo * 2654435761UL + drpc_my_node + 1;
        sf_memset(&sfs_tab, 0, (INT)sizeof(sfs_tab));
        sfs_tab.magic = SFS_TAB_MAGIC;
        sfs_tab.seen[0].tab = id ? id : 1;
        sfs_tab.seen[0].lo  = 1;
    }
    sfs_sync.saved = sfs_tab.seen[0].hi;
    sfs_tab_ok = TRUE;
}

/* 見た番号: その版か、それより新しい版が、この表に一度は載った。載っていないのに見た
 * 番号の物は、持っていて消した物 */
static BOOL seen_has(UW tab, UW c)
{
    for (INT i = 0; i < SFS_SEEN_MAX; i++)
        if (sfs_tab.seen[i].tab == tab && c >= sfs_tab.seen[i].lo && c <= sfs_tab.seen[i].hi) return TRUE;
    return FALSE;
}

/* tab の 1 〜 c 回目を全部見た */
static BOOL seen_all(UW tab, UW c)
{
    if (c == 0) return TRUE;
    for (INT i = 0; i < SFS_SEEN_MAX; i++)
        if (sfs_tab.seen[i].tab == tab && sfs_tab.seen[i].lo == 1 && c <= sfs_tab.seen[i].hi) return TRUE;
    return FALSE;
}

/* tab の lo 〜 hi を見た。TRUE = その前に見ていない番号がある (配りが抜けた) */
static BOOL see(UW tab, UW lo, UW hi)
{
    SFS_SEEN *s = sfs_tab.seen, *to = NULL, *least = &s[1];
    if (lo == 0 || hi < lo || hi > 0x7FFFFFFFUL) return FALSE;
    if (tab == s[0].tab) {              /* 自分の番号。知らない先まで見た台がある: ディスクが昔の写しに戻った */
        if (hi > s[0].hi) { s[0].hi = hi; tab_save(); }
        return FALSE;
    }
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

/* 届いた版が片付いた (受け取った、または手元の方が新しい)。配りで抜けや part に
 * 気づいたら、送り手とすぐ同期する */
static void saw(pk_node_t src, const SFS_PKT *pkt, const SFS_ENT *e)
{
    BOOL gap = e && e->part;
#if !defined(SFS_NC_SEEN_AT_SYNC)    /* falsifier: [sfs-ver] xl (前の形: 番号を覚えるのは同期の終わりだけ) */
    if (see(pkt->tab, pkt->c, pkt->c)) gap = TRUE;
#endif
    if (gap && !pkt->in_sync && src < DNODE_MAX &&
        (!sfs_sync.want[src] || sfs_sync.want[src] > SFS_SOON)) sfs_sync.want[src] = SFS_SOON;
}

static SFS_ENT *ent_find(const char *path)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++)
        if (sfs_tab.e[i].used && sf_streq(sfs_tab.e[i].path, path)) return &sfs_tab.e[i];
    return NULL;
}

/* 期限の過ぎた印を捨てる。消した版の番号は全部見ているので、捨てても生き返らない (J_PAST) */
static void marks_expire(void)
{
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        SFS_ENT *e = &sfs_tab.e[i];
        if (e->used && e->dead && !e->part && sfs_tab.hours / 24 - e->day > SFS_MARK_DAYS) e->used = 0;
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
        else if (e->dead && (!mark || e->part < mark->part || (e->part == mark->part && e->seq < mark->seq))) mark = e;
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

static void ent_set(SFS_ENT *e, UW ver, UB writer, UW sum, UW base, UW tab, UW c)
{
    e->ver = ver; e->writer = writer; e->sum = sum; e->base = base;
    e->tab = tab; e->c = c;
    e->dead = (sum == 0); e->lost = 0; e->back = 0; e->day = sfs_tab.hours / 24;
    e->seq = ++sfs_tab.seq;
    tab_save();
}
/* この台が書いた版 (sum 0 = 消した) */
static void ent_mine(SFS_ENT *e, UW ver, UW sum, UW base)
{ ent_set(e, ver, (UB)drpc_my_node, sum, base, sfs_tab.seen[0].tab, ++sfs_tab.seen[0].hi); }
/* 相手の版。前の版を全部見たと言えるのは: 初めての版か、手元の物のすぐ次の版で、書いた台の
 * それまでの番号にも抜けが無いとき */
static void ent_from(SFS_ENT *e, const SFS_PKT *p)
{
#if !defined(SFS_NC_NO_PART)         /* falsifier: [sfs-ver] xq xr */
    BOOL next = e->ver || e->sum ? p->ver == e->ver + 1 && p->base == e->sum : p->ver <= 1 && p->base == 0;
    if (!next || !seen_all(p->tab, p->c - 1)) e->part = 1;
#endif
    ent_set(e, p->ver, p->writer, p->sum, p->base, p->tab, p->c);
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
    ent_mine(e, e->ver + 1, sum, e->sum);
    if (!known && !wrote) e->ver = e->writer = 0;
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

/* 来た版をどうするか。J_PAST: 前に見て、消したか別の物に置き換えた版 */
enum { J_TAKE, J_SAME, J_OLD, J_PAST, J_LEAVE };
static INT judge(const SFS_PKT *pkt)
{
    /* 手元の物が同期しない大きさ: どの版か言えない。消さず、触らない */
    if (note_local(pkt->path, FALSE) == 1) return J_LEAVE;
    SFS_ENT *e = ent_find(pkt->path);
    BOOL past = pkt->c != 0 && seen_has(pkt->tab, pkt->c);
#if defined(SFS_NC_NO_GONE)          /* falsifier: [sfs-ver] v5 v7 と x の多く */
    past = FALSE;
#endif
    if (!e) return past ? J_PAST : J_TAKE;
#if !defined(SFS_NC_LOST_IS_KNOWN)   /* falsifier: [sfs-ver] v11 */
    if (e->lost && pkt->sum != 0) return J_TAKE;
#endif
    BOOL up = pkt->ver != e->ver ? pkt->ver > e->ver :
              pkt->writer != e->writer ? pkt->writer > e->writer : pkt->sum > e->sum;
#if defined(SFS_NC_PEER_WINS)        /* falsifier: [sfs-ver] v1 v3 v10 v16 (前の形: 届いた方が勝つ) */
    up = TRUE; past = FALSE;
#endif
    if (e->sum == pkt->sum) {        /* 中身は同じ (印どうしも): 版だけ合わせる */
        if (up && (pkt->ver != e->ver || pkt->writer != e->writer)) ent_from(e, pkt);
        else if (!e->c && pkt->c) { e->tab = pkt->tab; e->c = pkt->c; tab_save(); }
        return J_SAME;
    }
    /* 数は大きいが前に見た版: 印を捨てた後の作り直しは数が 1 に戻っている */
#if !defined(SFS_NC_ORDER_ONLY)      /* falsifier: [sfs-ver] xj xk */
    if (up && past && !e->lost
#if !defined(SFS_NC_BACK_IS_KNOWN)   /* falsifier: [sfs-ver] xn */
        && !e->back
#endif
       ) return J_PAST;
#endif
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
 * 錠の外で呼ぶ (e は写し)。中身が途中で変わったら和が合わず、相手は書かない。
 * FALSE = 開けない、または同期しない大きさなので、何も送っていない */
static BOOL send_ent(pk_node_t dst, const SFS_ENT *e, UB in_sync)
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
    pkt.tab = e->tab; pkt.c = e->c; pkt.part = e->part;
#if !defined(SFS_NC_BEFORE_SAVE)     /* falsifier: [sfs-ver] xf xp */
    if (e->tab == sfs_tab.seen[0].tab && e->c > sfs_sync.saved) pkt.c = 0;    /* まだ表に書けていない */
#endif

    INT fd = -1;
    if (!e->dead) {
        fd = vfs_open(e->path);
        if (fd < 0) return FALSE;
        pkt.total_size = vfs_fsize(fd);
        if (pkt.total_size == 0 || pkt.total_size > SFS_MAX_FILE_SIZE) { vfs_close(fd); return FALSE; }
    }
    #define OUT() do { if (dst == PK_NODE_NONE) broadcast_pkt(&pkt, (UH)sizeof(pkt)); \
                       else send_pkt_to(dst, &pkt, (UH)sizeof(pkt)); } while (0)
    OUT();
    if (fd < 0) return TRUE;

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
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* sfs_push — ファイルを全 ALIVE ノードへ転送                         */
/* ------------------------------------------------------------------ */

void sfs_push(const char *path)
{
    if (!sfs_path_ok(path) || !vfs_ready) return;

    SFS_ENT e;
    sfs_lock();
    tab_load();
    BOOL ok = note_local(path, TRUE) == 2;     /* 群れの外でも版は付ける: 戻ったときに効く */
    if (ok) e = *ent_find(path);
    sfs_unlock();
    tab_flush();
    if (!ok || drpc_my_node == 0xFF) return;

    if (!send_ent(PK_NODE_NONE, &e, 0)) return;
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

    SFS_ENT m;
    sfs_lock();
    tab_load();
    SFS_ENT *e = ent_take(path);
    if (e) {
        /* 呼び元が消してからここまでに、相手から同じ物が届き直していることがある */
        UW sum;
        if (!e->dead && file_sum(path, &sum) == 2 && sum == e->sum) vfs_unlink(path);
        ent_mine(e, e->ver + 1, 0, e->sum);
        m = *e;
    }
    sfs_unlock();
    tab_flush();
    if (!e || drpc_my_node == 0xFF) return;

    send_ent(PK_NODE_NONE, &m, 0);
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
        sfs_sync.from = node; sfs_sync.done = 0; sfs_sync.quiet = 0;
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
 * 送った件数を返す。*whole = FALSE: 送れない物、古い版しか無い物があった */
static UW send_all(pk_node_t dst, UB in_sync, BOOL *whole)
{
    UW cnt = 0;
    *whole = TRUE;
    for (INT i = 0; i < SFS_ENT_MAX; i++) {
        sfs_lock();
        SFS_ENT e = sfs_tab.e[i];
        sfs_unlock();
        if (!e.used || (!in_sync && e.met)) continue;
        if (e.lost || e.back) *whole = FALSE;
        if (e.lost) continue;
        if (send_ent(dst, &e, in_sync)) cnt++; else *whole = FALSE;
    }
    return cnt;
}

/* 別の関数: パケット (616 B) を、表の走査の深いスタックの下に置かない */
static __attribute__((noinline)) void send_end(pk_node_t dst, const SFS_SEEN *seen, UW cnt)
{
    SFS_PKT end;
    sf_memset(&end, 0, (INT)sizeof(end));
    end.magic    = SFS_MAGIC;
    end.version  = SFS_VERSION;
    end.type     = SFS_SYNC_END;
    end.src_node = pk_node_v1(drpc_my_node);
    end.total_size = cnt;
    if (seen) {
        end.chunk_len = (UH)(SFS_SEEN_MAX * (INT)sizeof(SFS_SEEN));
        sf_memcpy(end.data, seen, end.chunk_len);
    }
    send_pkt_to(dst, &end, (UH)sizeof(end));
}

static void sync_reply(pk_node_t src_node)
{
    static SFS_SEEN seen[SFS_SEEN_MAX];
    BOOL whole;
    sync_scan();
#if !defined(SFS_NC_BEFORE_SAVE)
    if (sfs_tab.seen[0].hi > sfs_sync.saved) { sfs_sync.dirty = 1; tab_flush(); }
#endif
    sfs_lock();
    sf_memcpy(seen, sfs_tab.seen, (INT)sizeof(seen));   /* 送る前の写し: 途中で変わった物は含めない */
    sfs_unlock();
    BOOL safe = seen[0].hi <= sfs_sync.saved;
    UW cnt = send_all(src_node, 1, &whole);
#if defined(SFS_NC_BEFORE_SAVE)
    safe = TRUE;
#endif
#if defined(SFS_NC_LOST_OFFERS)      /* falsifier: [sfs-ver] xd xe */
    whole = TRUE;
#endif
    /* 見た番号を渡すのは、番号の指す物を全部送れたときだけ: 受け取った台は「見た番号なのに
     * 持っていない物」を消した物と読む */
    send_end(src_node, whole && safe ? seen : NULL, cnt);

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
    if (e) e->met = !pkt->part && pkt->c && e->tab == pkt->tab && e->c == pkt->c ? 2 : 1;
}

/* 途中で切れた: 1 分後から頼み直す */
static void sync_failed(pk_node_t n)
{
    sf_puts("[sfs] sync incomplete with node "); sf_putdec(n); sf_puts("\r\n");
    if (n >= DNODE_MAX) return;
#if !defined(SFS_NC_NO_RETRY)        /* falsifier: [sfs-ver] xm */
    if (!sfs_sync.want[n]) sfs_sync.want[n] = (UH)(SFS_RETRY << sfs_sync.fails[n]);
#endif
    if (sfs_sync.fails[n] < 5) sfs_sync.fails[n]++;
}

static void sync_end(pk_node_t src, const SFS_PKT *pkt, UH len)
{
    if (src >= DNODE_MAX || pkt->chunk_len > SFS_CHUNK_SIZE ||
        len < sizeof(SFS_PKT) - SFS_CHUNK_SIZE + pkt->chunk_len) return;
    sfs_lock();
    BOOL mine = src == sfs_sync.from;
    BOOL full = mine && pkt->total_size == sfs_sync.done;
    if (mine) sfs_sync.from = PK_NODE_NONE;
    if (full) {                      /* 相手の持つ物は全部片付いた: 相手の見た番号は、私も見た */
        SFS_SEEN s;
        for (INT at = 0; at + (INT)sizeof(s) <= pkt->chunk_len; at += (INT)sizeof(s)) {
            sf_memcpy(&s, pkt->data + at, (INT)sizeof(s));
            see(s.tab, s.lo, s.hi);
        }
        if (pkt->chunk_len)
            for (INT i = 0; i < SFS_ENT_MAX; i++)
                if (sfs_tab.e[i].met == 2 && sfs_tab.e[i].part) { sfs_tab.e[i].part = 0; tab_save(); }
        sfs_sync.fails[src] = 0;
    }
    sfs_unlock();
    if (!mine) return;
    if (full) { sf_puts("[sfs] in sync with node "); sf_putdec(src); sf_puts("\r\n"); }
    else sync_failed(src);
    sfs_sync.rest[src] = 1;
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
            SFS_ENT e = sfs_tab.e[i];
            sfs_tab.e[i].tell = 0;
            sfs_unlock();
            if (e.used && e.tell && !e.lost) send_ent(e.tell == TELL_ALL ? PK_NODE_NONE : (pk_node_t)(e.tell - 1), &e, 0);
        }
    }
    for (INT n = 0; n < DNODE_MAX; n++) {
        if (sfs_sync.reply[n]) { sfs_sync.reply[n] = 0; sync_reply((pk_node_t)n); }
        if (sfs_sync.rest[n])  { sfs_sync.rest[n] = 0; sync_scan(); send_all((pk_node_t)n, 0, &whole); }
        if (sfs_sync.want[n] && --sfs_sync.want[n] == 0) {
            if (sfs_sync.from != PK_NODE_NONE) sfs_sync.want[n] = 1;            /* 1 台ずつ */
            else if (dnode_state((UB)n) != DNODE_ALIVE) sfs_sync.want[n] = SFS_RETRY;
            else if (sync_request((pk_node_t)n) < 0) { sfs_sync.from = PK_NODE_NONE; sync_failed((pk_node_t)n); }
        }
    }
    if (sfs_sync.from != PK_NODE_NONE && ++sfs_sync.quiet > SFS_QUIET) {
        pk_node_t n = sfs_sync.from;
        sfs_sync.from = PK_NODE_NONE;
        sync_failed(n);
    }
}

/* 自分の方が新しい (相手だけに)、または前に見た物だった (印か、今の物を相手の数より上の
 * 版にして全員に)。送るのは sfs_boot_task: 新しい番号は表に書いてから渡す (錠の中) */
static void answer(pk_node_t src, const SFS_PKT *pkt, INT j)
{
    SFS_ENT *p = j == J_PAST ? ent_take(pkt->path) : ent_find(pkt->path);
    if (!p || src >= DNODE_MAX) return;
    if (j == J_PAST) {
        ent_mine(p, pkt->ver + 1, p->sum, 0);      /* base 0: 相手は old に残す */
        sf_puts(p->dead ? "[sfs] deleted here before: " : "[sfs] replaced here before: ");
        sf_puts(pkt->path); sf_puts("\r\n");
    }
    p->tell = j == J_PAST || (p->tell && p->tell != src + 1) ? TELL_ALL : (UB)(src + 1);
    sfs_sync.say = 1;
}

/* 届いたファイルを書く (錠の中)。別名で全部書けてから置き換える: 途中で失敗しても
 * 古い版が残る */
static BOOL store_rx(const SFS_PKT *head)
{
    SFS_ENT *e = ent_find(head->path);
    BOOL fresh = !e, ok = FALSE;
    /* 表に載せられない物は受け取らない: 載っていない物は「消した物」に見える */
    if (fresh && !(e = ent_take(head->path))) return FALSE;
    BOOL back = e->lost && (head->ver != e->ver ? head->ver < e->ver : head->writer < e->writer);
    vfs_mkdir(SFS_ROOT);
    INT  fd = vfs_create(SFS_TMP);
    if (fd >= 0) {
        ok = vfs_write(fd, sfs_rx_state.buf, sfs_rx_state.received) == (INT)sfs_rx_state.received;
        vfs_close(fd);
        ok = ok && (fresh || keep_old(e, head->base)) && vfs_rename(SFS_TMP, head->path) == 0;
        if (!ok) vfs_unlink(SFS_TMP);
    }
    if (ok) { ent_from(e, head); e->back = back; }
    else if (fresh) e->used = 0;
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
    if ((e = ent_take(pkt->path)) != NULL) ent_from(e, pkt);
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

    if (src_node == sfs_sync.from) sfs_sync.quiet = 0;
    if (pkt->type == SFS_SYNC_REQ) { if (src_node < DNODE_MAX) sfs_sync.reply[src_node] = 1; return; }
    if (pkt->type == SFS_SYNC_END) { sync_end(src_node, pkt, len); return; }
    if (!sfs_path_ok(pkt->path)) return;         /* 相手が送ってきたパス */

    INT j = J_SAME;
    sfs_lock();
    tab_load();

    switch (pkt->type) {

    /* ---- ファイル転送開始 ----------------------------------------- */
    case SFS_FILE_START:
        if (pkt->total_size == 0 || pkt->total_size > SFS_MAX_FILE_SIZE || pkt->sum == 0) break;
        j = judge(pkt);
        if (j == J_LEAVE) break;
        if (j != J_TAKE) { saw(src_node, pkt, ent_find(pkt->path)); settled(src_node, pkt); break; }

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
            j = judge(head);
            if (j == J_LEAVE) break;
            if (j == J_TAKE) { if (!store_rx(head)) break; j = J_SAME; }
            saw(src_node, head, ent_find(head->path));
            settled(src_node, head);
        }
        break;

    /* ---- 消した印 ------------------------------------------------- */
    case SFS_FILE_DELETE:
        if (pkt->sum != 0) break;
        j = judge(pkt);
        if (j == J_LEAVE || (j == J_TAKE && !take_mark(pkt))) break;
        if (j == J_TAKE || (j == J_PAST && !ent_find(pkt->path))) j = J_SAME;    /* 捨てた印を相手がまだ持つだけ */
        saw(src_node, pkt, ent_find(pkt->path));
        settled(src_node, pkt);
        break;

    default:
        break;
    }
    if (j == J_OLD || j == J_PAST) answer(src_node, pkt, j);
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
