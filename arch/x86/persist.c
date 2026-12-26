/*
 *  persist.c (x86)
 *  Phase 7 — Flash/Disk Persistence for K-DDS Topics
 *
 *  kdds_topics[] の内容を FAT32 ディスクに定期保存し、
 *  起動時に ネットワーク復元よりも前に読み戻す。
 *
 *  ファイル命名規則:
 *    トピック名の '/' を '_' に置換し、先頭に "kd_"、末尾に ".dat" を付ける。
 *    例: "sensor/watchdog" → "/kd_sensor_watchdog.dat"
 *        "vital/0"         → "/kd_vital_0.dat"
 */

#include "persist.h"
#include "kdds.h"
#include "vfs.h"
#include "kernel.h"
#include "pk_nosw.h"
#include <tmonitor.h>

/* ------------------------------------------------------------------ */
/* モジュール状態                                                      */
/* ------------------------------------------------------------------ */

PERSIST_STATS persist_stats;

/* ------------------------------------------------------------------ */
/* 内部ユーティリティ                                                  */
/* ------------------------------------------------------------------ */

static void ps_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    tm_putstring((UB *)s);
    (void)n;
}

static void ps_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { ps_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    ps_puts(&buf[i]);
}

/* トピック名 → ファイル名 変換
 *   "sensor/watchdog" → "/kd_sensor_watchdog.dat"
 *   out_buf: 少なくとも 48 bytes */
static void topic_to_filename(const char *name, char *out_buf)
{
    INT i = 0;
    out_buf[i++] = '/';
    out_buf[i++] = 'k';
    out_buf[i++] = 'd';
    out_buf[i++] = '_';
    for (INT j = 0; name[j] && i < 44; j++, i++)
        out_buf[i] = (name[j] == '/') ? '_' : name[j];
    out_buf[i++] = '.';
    out_buf[i++] = 'd';
    out_buf[i++] = 'a';
    out_buf[i++] = 't';
    out_buf[i]   = '\0';
}

static void ps_memcpy(void *dst, const void *src, INT n)
{
    const UB *s = (const UB *)src;
    UB *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = s[i];
}

static INT ps_strlen(const char *s)
{
    INT n = 0; while (s[n]) n++; return n;
}

static INT ps_streq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

/* ------------------------------------------------------------------ */
/* persist_save_one — 単一トピックをディスクに書く                    */
/* ------------------------------------------------------------------ */

_Static_assert(sizeof(((PERSIST_RECORD *)0)->data) == KDDS_DATA_MAX,
               "a record must hold the largest topic");

/* 書き込み中のファイル。"kd_*.dat" なので、置き換えの直前に電源が落ちても
 * 復元の対象になる (中の rec.name がトピック名)。 */
#define PERSIST_TMP  "/kd_~new.dat"

static BOOL persist_save_one(const KDDS_TOPIC *t)
{
    static PERSIST_RECORD rec;   /* 同時に 1 つ (persist_checkpoint) */
    PK_NOSW_ENTER();             /* 発行や受信が書き換えている途中を読まない */
    rec.magic    = PERSIST_MAGIC;
    rec.version  = PERSIST_VERSION;
    rec.qos      = t->qos;
    rec.data_len = (t->data_len > KDDS_DATA_MAX) ? KDDS_DATA_MAX : t->data_len;

    /* name をゼロクリアしてコピー */
    for (INT i = 0; i < 32; i++) rec.name[i] = '\0';
    for (INT i = 0; t->name[i] && i < 31; i++) rec.name[i] = t->name[i];

    ps_memcpy(rec.data, t->data, rec.data_len);
    replica_num_get((W)(t - kdds_topics), rec.num);
    PK_NOSW_LEAVE();
#if defined(RP_NC_DISK_NO_NUM)       /* falsifier: 番号を残さない */
    for (INT k = 0; k < REPLICA_NUM_MAX; k++) rec.num[k].c = 0;
#endif
    /* 残りをゼロクリア */
    for (INT i = (INT)rec.data_len; i < KDDS_DATA_MAX; i++) rec.data[i] = 0;

    char fname[48];
    topic_to_filename(rec.name, fname);

    /* 別名で全部書けてから置き換える: 途中で失敗しても前の版が残る */
    INT fd = vfs_create(PERSIST_TMP);
    if (fd < 0) {
        ps_puts("[persist] create failed: ");
        ps_puts(fname);
        ps_puts("\r\n");
        persist_stats.errors++;
        return FALSE;
    }

    INT r = vfs_write(fd, &rec, (UW)sizeof(rec));
    vfs_close(fd);

    if (r != (INT)sizeof(rec) || vfs_rename(PERSIST_TMP, fname) < 0) {
        vfs_unlink(PERSIST_TMP);
        ps_puts("[persist] write failed: ");
        ps_puts(fname);
        ps_puts("\r\n");
        persist_stats.errors++;
        return FALSE;
    }

    persist_stats.saved++;
    return TRUE;
}

/* 今の起動の中でだけ意味を持つトピック: 要求と応答、生死、告知 (replica_transient)。前の起動の値を
 * 戻すと、要求番号が同じになった時に古い応答が今の応答として使われ、いないノードが見える。
 * 保存も復元もしない (前の版が書いたファイルも読み飛ばす)。 */
#define topic_transient replica_transient

/* 見た番号の一覧。題目の記録と前後してよい: 持っていた番号も書くので、起動した時に記録の無い物が分かる */
#define PERSIST_TAB      "/replica.tab"
#define PERSIST_TAB_TMP  "/replica.new"
static REPLICA_DISK_TAB num_tab;     /* 起動時と persist_checkpoint (同時に 1 つ) */

static void num_save(void)
{
#if !defined(RP_NC_NO_TAB)           /* falsifier: 一覧を残さない */
    INT r = replica_tab_get(&num_tab);
    if (r < 0) ps_puts("[persist] too many topics: deletes are not kept over a restart\r\n");
    if (r <= 0) { vfs_unlink(PERSIST_TAB); return; }
    INT fd = vfs_create(PERSIST_TAB_TMP);
    BOOL ok = FALSE;
    if (fd >= 0) {
        ok = vfs_write(fd, &num_tab, (UW)sizeof(num_tab)) == (INT)sizeof(num_tab);
        vfs_close(fd);
        ok = ok && vfs_rename(PERSIST_TAB_TMP, PERSIST_TAB) == 0;
    }
    if (!ok) persist_stats.errors++;
#endif
}

static void num_load(void)
{
    INT fd = vfs_open(PERSIST_TAB);
    if (fd < 0) return;
    if (vfs_read(fd, &num_tab, (UW)sizeof(num_tab)) == (INT)sizeof(num_tab)) replica_tab_put(&num_tab);
    vfs_close(fd);
}

/* 以前の fat32.c は長い名前を 8.3 に切り詰めて作り、30 秒ごとに同名のファイルを
 * 増やしていた。保存し直せたトピックについて、その切れた名前のファイルを消す。 */
static void remove_cut_files(const char *name)
{
    char f[48], cut[16];
    topic_to_filename(name, f);

    INT base = ps_strlen(f) - 5;            /* '/' と ".dat" を除く長さ */
    if (base <= 8) return;                  /* 切られていない */
    INT i = 0;
    for (; i < 9; i++) cut[i] = f[i];       /* '/' + 8 文字 */
    for (INT k = 0; k < 5; k++) cut[i++] = ".dat"[k];

    /* その名前を正しく使っているトピックがあれば触らない */
    for (W t = 0; t < KDDS_TOPIC_MAX; t++) {
        if (!kdds_topics[t].open) continue;
        topic_to_filename(kdds_topics[t].name, f);
        if (ps_streq(f, cut)) return;
    }
    while (vfs_unlink(cut) == 0) { }
}

/* クラスタから消された (`topic del`、他ノードの tombstone) トピックの名前。次の
 * チェックポイントでファイルも消す: 残すと次の起動で戻ってくる。フックは net タスク
 * からも来るので、名前を覚えるだけ (ディスクは触らない)。あふれた分のファイルは、次の起動で
 * replica_tab_put が消す。 */
#if !defined(RP_NC_FORGET8)          /* falsifier: 30 秒に 9 個目から、記録が残る */
#define FORGET_MAX 64
#else
#define FORGET_MAX 8
#endif
static char forget[FORGET_MAX][32];

static void topic_dropped(const char *name)
{
    PK_NOSW_ENTER();
    INT s = 0;
    while (s < FORGET_MAX && forget[s][0] && !ps_streq(forget[s], name)) s++;
    if (s < FORGET_MAX) {
        INT i = 0;
        for (; name[i] && i < 31; i++) forget[s][i] = name[i];
        forget[s][i] = '\0';
    }
    PK_NOSW_LEAVE();
    if (s == FORGET_MAX) ps_puts("[persist] too many deletions at once: a file stays until the next start\r\n");
}

static void remove_forgotten(void)
{
    for (INT s = 0; s < FORGET_MAX; s++) {
        char name[32], f[48];
        BOOL open = FALSE;
        if (!forget[s][0]) continue;
        PK_NOSW_ENTER();
        for (INT i = 0; i < 32; i++) name[i] = forget[s][i];
        forget[s][0] = '\0';
        for (W t = 0; t < KDDS_TOPIC_MAX; t++)      /* 作り直された */
            if (kdds_topics[t].open && ps_streq(kdds_topics[t].name, name)) open = TRUE;
        PK_NOSW_LEAVE();
        if (!name[0] || open) continue;
        topic_to_filename(name, f);
        vfs_unlink(f);
    }
}

/* ------------------------------------------------------------------ */
/* persist_checkpoint — 全 open トピックを保存                        */
/* ------------------------------------------------------------------ */

void persist_checkpoint(void)
{
    if (!vfs_ready) return;

    /* persist_task とシェルの persist save が呼ぶ。レコードと一時ファイルは 1 つ。 */
    static BOOL busy = FALSE;
    PK_NOSW_ENTER();
    BOOL running = busy;
    busy = TRUE;
    PK_NOSW_LEAVE();
    if (running) {
        ps_puts("[persist] a checkpoint is already running\r\n");
        return;
    }

    num_save();                 /* 先に: この後の記録に無い番号は、持っていた物として書いてある */
    remove_forgotten();

    static BOOL cleaned = FALSE;
    INT  count = 0;
    BOOL all = TRUE;
    for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
        if (!kdds_topics[i].open)         continue;
        if (kdds_topics[i].data_len == 0) continue;   /* 未発行トピックはスキップ */
        if (topic_transient(kdds_topics[i].name)) continue;
        if (persist_save_one(&kdds_topics[i])) count++;
        else all = FALSE;
    }
    if (all && !cleaned) {      /* 切れた名前は複数のトピックが共有しうるので全部の後 */
        for (W i = 0; i < KDDS_TOPIC_MAX; i++)
            if (kdds_topics[i].open && kdds_topics[i].data_len > 0)
                remove_cut_files(kdds_topics[i].name);
        cleaned = TRUE;
    }
    busy = FALSE;

    persist_stats.checkpoints++;
    if (count > 0) {
        ps_puts("[persist] checkpoint: ");
        ps_putdec((UW)count);
        ps_puts(" topic(s) saved\r\n");
    }
}

/* 読めた r バイトが正しいレコードか。バージョン 1 (data が 128B)・2 (番号が無い) も受け付ける。
 * 番号の無い物は、配りが始まってからこの台の番号が付く */
static BOOL record_ok(PERSIST_RECORD *rec, INT r)
{
    INT max = (rec->version == 1) ? PERSIST_V1_DATA : KDDS_DATA_MAX;
    INT num = (rec->version >= 3) ? (INT)sizeof(rec->num) : 0;
    if (r < (INT)sizeof(*rec) - (INT)sizeof(rec->num) - KDDS_DATA_MAX + max + num) return FALSE;
    if (rec->magic != PERSIST_MAGIC) return FALSE;
    if (rec->version < 1 || rec->version > PERSIST_VERSION) return FALSE;
    if (!num) for (INT k = 0; k < REPLICA_NUM_MAX; k++) rec->num[k].tab = rec->num[k].c = 0;
    rec->name[31] = '\0';
    return rec->data_len > 0 && rec->data_len <= max;
}

/* ------------------------------------------------------------------ */
/* persist_restore_all — 起動時にディスクから復元                     */
/* ------------------------------------------------------------------ */

void persist_restore_all(void)
{
    if (!vfs_ready) return;
    kdds_drop_hook = topic_dropped;

    /* ルートディレクトリを列挙し "kd_*.dat" を探す
     * static: 初期タスクのスタックが 1KB しかないためスタックオーバーフロー防止 */
    static VFS_DIRENT entries[32];
    INT restored = 0;

    /* 32 件ずつ全部見る: kd_*.dat はディスクの他のファイルより後ろにある */
    for (INT pos = 0, n; (n = vfs_readdir_from("/", pos, entries, 32)) > 0; pos += n)
    for (INT e = 0; e < n; e++) {
        if (entries[e].is_dir) continue;

        /* "kd_" で始まり ".dat" で終わるファイルを対象とする */
        const char *nm = entries[e].name;
        INT len = ps_strlen(nm);
        if (len < 8) continue;   /* "kd_a.dat" = 8 chars minimum */
        if (nm[0] != 'k' || nm[1] != 'd' || nm[2] != '_') continue;
        if (nm[len-4] != '.' || nm[len-3] != 'd' ||
            nm[len-2] != 'a' || nm[len-1] != 't') continue;

        /* ファイルを読み込む */
        char fpath[48];
        fpath[0] = '/'; INT fi = 1;
        for (INT k = 0; nm[k] && fi < 47; k++) fpath[fi++] = nm[k];
        fpath[fi] = '\0';

        INT fd = vfs_open(fpath);
        if (fd < 0) continue;

        /* static: ループ内でも 232B をスタックに積まないよう static 化 */
        static PERSIST_RECORD rec;
        INT r = vfs_read(fd, &rec, (UW)sizeof(rec));
        vfs_close(fd);

        if (!record_ok(&rec, r) || topic_transient(rec.name)) continue;

        /* kdds_topics[] に直接書き込む (ネットワーク前なので broadcast 不要) */
        W slot = -1;
        /* 既存トピックを探す */
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (kdds_topics[i].open && ps_streq(kdds_topics[i].name, rec.name)) {
                slot = i; break;
            }
        }
        /* 1 つのトピックに複数のファイルがあれば、正しい名前のものを取る
         * (切れた名前の古いファイル、置き換え前の PERSIST_TMP) */
        if (slot >= 0) {
            char own[48];
            topic_to_filename(rec.name, own);
            if (!ps_streq(own, fpath)) continue;
        }
        /* なければ空きスロットを確保 */
        if (slot < 0) {
            for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
                if (!kdds_topics[i].open) { slot = i; break; }
            }
        }
        if (slot < 0) {
            ps_puts("[persist] topic table full, cannot restore: ");
            ps_puts(rec.name);
            ps_puts("\r\n");
            continue;
        }

        /* スロットにデータを書き込む */
        KDDS_TOPIC *t = &kdds_topics[slot];
        for (INT i = 0; i < 32; i++) t->name[i] = rec.name[i];
        ps_memcpy(t->data, rec.data, rec.data_len);
        t->data_len = rec.data_len;
        t->qos      = rec.qos;
        t->data_seq = 1;   /* 復元済みを示す (0 = 未発行 と区別) */
        t->open     = 1;
        replica_num_put(slot, rec.num);

        ps_puts("[persist] restored \"");
        ps_puts(rec.name);
        ps_puts("\"\r\n");

        restored++;
        persist_stats.restored++;
    }

    num_load();

    if (restored > 0) {
        ps_puts("[persist] total ");
        ps_putdec((UW)restored);
        ps_puts(" topic(s) restored from disk\r\n");
    }
}

/* ------------------------------------------------------------------ */
/* persist_task — 定期保存タスク                                      */
/* ------------------------------------------------------------------ */

void persist_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;

    ps_puts("[persist] task started (interval=");
    ps_putdec(PERSIST_INTERVAL_S);
    ps_puts("s)\r\n");

    /* 起動直後は少し待つ (他のタスクがトピックを開くまで) */
    tk_dly_tsk(5000);

    for (;;) {
        persist_checkpoint();
        tk_dly_tsk((TMO)(PERSIST_INTERVAL_S * 1000));
    }
}

/* ------------------------------------------------------------------ */
/* persist_list — ディスク上の保存済みトピックを表示                  */
/* ------------------------------------------------------------------ */

void persist_list(void)
{
    if (!vfs_ready) {
        ps_puts("[persist] disk not available\r\n");
        return;
    }

    static VFS_DIRENT entries[32];
    if (vfs_readdir("/", entries, 32) < 0) {
        ps_puts("[persist] readdir failed\r\n");
        return;
    }

    ps_puts("[persist] saved topics:\r\n");
    ps_puts("  File                              Name             Bytes\r\n");

    INT found = 0;
    for (INT pos = 0, n; (n = vfs_readdir_from("/", pos, entries, 32)) > 0; pos += n)
    for (INT e = 0; e < n; e++) {
        if (entries[e].is_dir) continue;
        const char *nm = entries[e].name;
        INT len = ps_strlen(nm);
        if (len < 8) continue;
        if (nm[0] != 'k' || nm[1] != 'd' || nm[2] != '_') continue;
        if (nm[len-4] != '.' || nm[len-3] != 'd' ||
            nm[len-2] != 'a' || nm[len-1] != 't') continue;

        /* レコードを読んでトピック名を取得 */
        char fpath[48];
        fpath[0] = '/'; INT fi = 1;
        for (INT k = 0; nm[k] && fi < 47; k++) fpath[fi++] = nm[k];
        fpath[fi] = '\0';

        INT fd = vfs_open(fpath);
        if (fd < 0) continue;

        static PERSIST_RECORD rec;
        INT r = vfs_read(fd, &rec, (UW)sizeof(rec));
        vfs_close(fd);

        if (!record_ok(&rec, r)) continue;

        ps_puts("  "); ps_puts(nm);
        /* パディング */
        INT pad = 34 - ps_strlen(nm);
        for (INT p = 0; p < pad; p++) ps_puts(" ");
        ps_puts(rec.name);
        pad = 17 - ps_strlen(rec.name);
        for (INT p = 0; p < pad; p++) ps_puts(" ");
        ps_putdec(rec.data_len);
        ps_puts("\r\n");
        found++;
    }

    if (!found) ps_puts("  (なし)\r\n");

    ps_puts("[persist] stats: saved=");
    ps_putdec(persist_stats.saved);
    ps_puts(" restored=");
    ps_putdec(persist_stats.restored);
    ps_puts(" checkpoints=");
    ps_putdec(persist_stats.checkpoints);
    ps_puts(" errors=");
    ps_putdec(persist_stats.errors);
    ps_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* persist_clear — ディスク上の保存済みトピックを全削除               */
/* ------------------------------------------------------------------ */

void persist_clear(void)
{
    if (!vfs_ready) {
        ps_puts("[persist] disk not available\r\n");
        return;
    }

    static VFS_DIRENT entries[32];
    INT deleted = 0, before = 0;

    /* 消した分だけ後ろのエントリが前に詰まる */
    for (INT pos = 0, n; (n = vfs_readdir_from("/", pos, entries, 32)) > 0;
         pos += n - (deleted - before), before = deleted)
    for (INT e = 0; e < n; e++) {
        if (entries[e].is_dir) continue;
        const char *nm = entries[e].name;
        INT len = ps_strlen(nm);
        if (len < 8) continue;
        if (nm[0] != 'k' || nm[1] != 'd' || nm[2] != '_') continue;
        if (nm[len-4] != '.' || nm[len-3] != 'd' ||
            nm[len-2] != 'a' || nm[len-1] != 't') continue;

        char fpath[48];
        fpath[0] = '/'; INT fi = 1;
        for (INT k = 0; nm[k] && fi < 47; k++) fpath[fi++] = nm[k];
        fpath[fi] = '\0';

        if (vfs_unlink(fpath) == 0) {
            ps_puts("[persist] deleted: "); ps_puts(fpath); ps_puts("\r\n");
            deleted++;
        }
    }
    vfs_unlink(PERSIST_TAB);

    ps_puts("[persist] cleared ");
    ps_putdec((UW)deleted);
    ps_puts(" file(s)\r\n");
}
