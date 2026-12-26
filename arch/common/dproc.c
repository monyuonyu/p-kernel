/*
 *  dproc.c (x86)
 *  Distributed Process Registry — 分散プロセスレジストリ
 *
 *  K-DDS トピック "proc/0".."proc/7" を使って ELF プロセスの
 *  ライフサイクルをクラスタ全体で追跡する。
 *
 *  設計の核心:
 *    「ユーザーが意図して停止したものは、ノードが死んでも復活しない」
 *    KILLED / EXITED 状態は "墓石" として機能し、
 *    フェイルオーバー時の誤った再起動を防ぐ。
 */

#include "dproc.h"
#include "kdds.h"
#include "vfs.h"
#include "elf_loader.h"
#include "kernel.h"
#include "pk_nosw.h"
#include "heal.h"
#include <tmonitor.h>

/* ------------------------------------------------------------------ */
/* 出力ヘルパー                                                        */
/* ------------------------------------------------------------------ */

static void dp_puts(const char *s) { tm_putstring((UB *)s); }

static void dp_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { dp_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    dp_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* 文字列ユーティリティ                                                */
/* ------------------------------------------------------------------ */

static INT dp_strlen(const char *s) { INT n = 0; while (s[n]) n++; return n; }

static INT dp_streq(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == '\0' && *b == '\0';
}

/* パス末尾のファイル名部分を返す: "/foo/bar.elf" → "bar.elf" */
static const char *dp_basename(const char *path)
{
    const char *p = path;
    const char *last = path;
    while (*p) { if (*p == '/') last = p + 1; p++; }
    return last;
}

/* "name" が path の末尾 (basename) と一致するか、または完全パスと一致するか */
static INT dp_name_match(const char *path, const char *name)
{
    if (dp_streq(path, name)) return 1;
    return dp_streq(dp_basename(path), name);
}

static void dp_memcpy(void *dst, const void *src, INT n)
{
    const UB *s = (const UB *)src; UB *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = s[i];
}

static void dp_memset(void *dst, UB val, INT n)
{
    UB *d = (UB *)dst;
    for (INT i = 0; i < n; i++) d[i] = val;
}

/* ------------------------------------------------------------------ */
/* K-DDS トピック名生成: "proc/N"                                     */
/* ------------------------------------------------------------------ */

static void slot_topic_name(INT slot, char *out)
{
    /* "proc/0" .. "proc/7" */
    out[0] = 'p'; out[1] = 'r'; out[2] = 'o'; out[3] = 'c'; out[4] = '/';
    out[5] = (char)('0' + slot);
    out[6] = '\0';
}

/* ------------------------------------------------------------------ */
/* モジュール状態                                                      */
/* ------------------------------------------------------------------ */

static W dproc_handles[DPROC_MAX];   /* K-DDS ハンドル (pub 用) */

/* このノードで動いているプロセス: スロットごとに、自分が書いた行 (tid 0 = 無し)。
 * 他ノードの行を見て止めるのは、その行がここと同じプロセスの話のときだけ
 * (再起動前の古い行の tid は、いまは別のタスクかもしれない)。 */
static DPROC_ENTRY own[DPROC_MAX];
static UW own_lost[DPROC_MAX];       /* 別のプロセスへの kill が同じスロットに見えた時刻 (0 = 無し) */

/* 相手が「落ちた」と読み違えると、同じプロセスの写しが別のノードで動き出す。
 * DPROC_ENTRY.took = 写しが代わりをしている、最初の 1 つの行の目印 (写しの写しも同じ目印)。
 * 0 = 最初の 1 つ。どちらかの行を見れば、同じプロセスかどうかと、どちらが残るかが決まる。
 * 古いカーネルは 0 を書き、読まない (今までどおり 2 つ動く)。 */
static UH row_mark(UB node, UW tid, UW start)
{
    UW h = start ^ (start >> 15) ^ (start >> 30) ^ tid * 37 ^ (UW)node * 1021;
    return (UH)((h & 0x7FFF) ? (h & 0x7FFF) : 1);
}
static UH first_of(const DPROC_ENTRY *e) { return e->took ? e->took : row_mark(e->node_id, e->tid, e->start_tick); }

/* 直接届いた行は data_seq を進めず (kdds_rx)、同じ番号で中身の違う行は複製で合わさらない。
 * 切れていた間に別のノードが書いた行と比べられるように、番号を先へ進めてから書く:
 * 写し < 取り戻し < kill。下の 6 ビットは書いたノード (DNODE_MAX は 64): 別のノードが同じ番号を
 * 書かない。限界: 直接届いた中身は受け手の番号のまま残るので、まれに同じ番号の違う行がまだできる。
 * 切れている間に同じスロットを 60 回ほど kill すると半周を越え、戻った相手の古い行の方が
 * 新しく見える。 */
#define STEP_COPY 64
#define STEP_BACK 256
#define STEP_KILL 512

/* タスクを終わらせてカーネル側の資源も返す (kill の共通部分) */
static void end_task(ID tid)
{
    tk_ter_tsk(tid);
    user_proc_teardown(tid);
    tk_del_tsk(tid);
}

/* ------------------------------------------------------------------ */
/* 内部: スロットに DPROC_ENTRY を書き込んで K-DDS へ pub する         */
/* ------------------------------------------------------------------ */

static void pub_entry(INT slot, const DPROC_ENTRY *e)
{
    W h = dproc_handles[slot];
    if (h < 0) return;
    kdds_pub(h, e, (W)sizeof(*e));
}

static void pub_ahead(INT slot, W topic, const DPROC_ENTRY *e, UH step)
{
#if !defined(DPROC_NC_NO_STEP)      /* falsifier: [store-unit] DPROC n1 (early), [dproc-back] B5 */
    PK_NOSW_ENTER();
    UH n = (UH)((kdds_topics[topic].data_seq + step) & ~63);
    kdds_topics[topic].data_seq = (UH)(n + (drpc_my_node & 63) - 1);     /* kdds_pub が +1 する */
    PK_NOSW_LEAVE();
#endif
    pub_entry(slot, e);
}

static BOOL still_there(ID tid)
{
    T_RTSK r;
    return tk_ref_tsk(tid, &r) == E_OK && !(r.tskstat & TTS_DMT);
}

/* own[slot] がまだ tid なら忘れる。TRUE = いま忘れた: 見回りは heal・drpc・swim・シェルの
 * どのタスクからも来るので、止めるのは TRUE を受けた 1 つだけ */
static BOOL disown(INT slot, UW tid)
{
    PK_NOSW_ENTER();
    BOOL had = tid && own[slot].tid == tid;
    if (had) own[slot].tid = 0;
    PK_NOSW_LEAVE();
    return had;
}

/* ------------------------------------------------------------------ */
/* dproc_init                                                          */
/* ------------------------------------------------------------------ */

void dproc_init(void)
{
    for (INT s = 0; s < DPROC_MAX; s++) {
        char tname[8];
        slot_topic_name(s, tname);
        dproc_handles[s] = kdds_open(tname, KDDS_QOS_LATEST_ONLY);
    }
    dp_puts("[dproc] process registry ready  slots=");
    dp_putdec((UW)DPROC_MAX);
    dp_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* 空きスロット検索                                                    */
/* (K-DDS トピックデータを読んで state を確認する)                     */
/* ------------------------------------------------------------------ */

static INT find_free_slot(void)
{
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        if (own[s].tid) continue;            /* 表がどうでも、ここで動いている物のスロット */
        slot_topic_name(s, tname);
        /* kdds_topics[] を直接参照して state を確認 */
        BOOL free_slot = TRUE;
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;
            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            if (e.state == DPROC_RUNNING) { free_slot = FALSE; break; }
            /* EXITED / KILLED / FREE は再利用可 */
        }
        if (free_slot) return s;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* dproc_register — exec 直後に呼ぶ                                   */
/* ------------------------------------------------------------------ */

void dproc_register(const char *path, ID tid)
{
    dproc_reap_killed();   /* 空いて見えるスロットが「まだ止めていない自分の行」のことがある */
    INT slot = find_free_slot();
    if (slot < 0) {
        dp_puts("[dproc] slot full, cannot register: ");
        dp_puts(path);
        dp_puts("\r\n");
        return;
    }

    DPROC_ENTRY e;
    dp_memset(&e, 0, (INT)sizeof(e));
    INT plen = dp_strlen(path);
    if (plen >= DPROC_PATH_MAX) plen = DPROC_PATH_MAX - 1;
    dp_memcpy(e.path, path, plen);
    e.path[plen] = '\0';
    e.tid        = (UW)tid;
    e.node_id    = pk_node_v1(drpc_my_node);
    e.state      = DPROC_RUNNING;
    { SYSTIM st; tk_get_otm(&st); e.start_tick = (UW)st.lo; }

    own[slot] = e;
    pub_entry(slot, &e);

    dp_puts("[dproc] registered  slot=");
    dp_putdec((UW)slot);
    dp_puts("  path=");
    dp_puts(path);
    dp_puts("  tid=");
    dp_putdec((UW)tid);
    dp_puts("  node=");
    dp_putdec((UW)drpc_my_node);
    dp_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* dproc_exit_by_tid — 正常終了時に呼ぶ (再起動しない)                */
/* ------------------------------------------------------------------ */

void dproc_exit_by_tid(ID tid)
{
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++)      /* 行が写しの物になっていても、もう無い */
        disown(s, (UW)tid);
    for (INT s = 0; s < DPROC_MAX; s++) {
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;

            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            if (e.tid != (UW)tid) continue;
            if (e.node_id != drpc_my_node) continue;
            if (e.state != DPROC_RUNNING) continue;

            e.state = DPROC_EXITED;
            pub_entry(s, &e);

            dp_puts("[dproc] exited  slot=");
            dp_putdec((UW)s);
            dp_puts("  path=");
            dp_puts(e.path);
            dp_puts("\r\n");
            return;
        }
    }
}

/* ------------------------------------------------------------------ */
/* dproc_kill_by_name — 明示的に kill (再起動しない)                  */
/* ------------------------------------------------------------------ */

W dproc_kill_by_name(const char *name)
{
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;

            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            if (e.state != DPROC_RUNNING) continue;
            if (!dp_name_match(e.path, name)) continue;

            /* T-Kernel タスクを終了させる (ローカルの場合のみ)
             * Debt wave (RING3-B follow-up): ter/del alone leaked the
             * victim's kernel-side resources (page tables, fds, ssy
             * state).  user_proc_teardown() is the context-independent
             * half of the SYS_EXIT unwind, callable on a foreign task
             * once it is terminated.  Gate: `dproc test`.            */
            if (e.node_id == drpc_my_node) {
                disown(s, e.tid);
                end_task((ID)e.tid);
            }

            e.state = DPROC_KILLED;
            pub_ahead(s, i, &e, STEP_KILL);

            dp_puts("[dproc] killed  slot=");
            dp_putdec((UW)s);
            dp_puts("  path=");
            dp_puts(e.path);
            dp_puts("  node=");
            dp_putdec((UW)e.node_id);
            dp_puts("\r\n");
            return 0;
        }
    }
    dp_puts("[dproc] kill: not found: ");
    dp_puts(name);
    dp_puts("\r\n");
    return -1;
}

/* ------------------------------------------------------------------ */
/* dproc_reap_killed — 自分のプロセスと表の行を見比べる               */
/* (kill した側は行を KILLED にするだけ。heal_elf_task が定期的に呼ぶ) */
/* ------------------------------------------------------------------ */

void dproc_reap_killed(void)
{
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        PK_NOSW_ENTER();
        DPROC_ENTRY o = own[s];
        PK_NOSW_LEAVE();
        if (!o.tid) continue;
        if (!still_there((ID)o.tid)) { disown(s, o.tid); continue; }   /* 自分で終わった: 取り戻さない */
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;

            DPROC_ENTRY e;
            PK_NOSW_ENTER();
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            PK_NOSW_LEAVE();
            BOOL mine = e.node_id == o.node_id && e.tid == o.tid && e.start_tick == o.start_tick;
            BOOL same = mine;        /* この行は、自分のプロセスか、その写しの物 */
            BOOL copy = o.took != 0;
            UW   lost = own_lost[s];
            own_lost[s] = 0;
#if !defined(DPROC_NC_NO_BACK)       /* falsifier: [store-unit] DPROC b1 b2 b7 b8, [dproc-back] B1 */
            same = mine || first_of(&e) == first_of(&o);
#endif
            if (e.state == DPROC_RUNNING) {
                if (mine || !same) break;            /* そのまま、または別のプロセスがスロットを使った */
                if (!copy) {
                    pub_ahead(s, i, &o, STEP_BACK);
                    dp_puts("[dproc] still running here, taken back from node ");
                    dp_putdec((UW)e.node_id);
                    dp_puts("  path="); dp_puts(e.path); dp_puts("\r\n");
                    break;
                }
                /* 写しは、最初の 1 つと、番号の小さいノードの写しに譲る。
                 * その相手が落ちて見える間は譲らない (1 つも残らないことがある) */
                BOOL yield = !e.took || e.node_id < o.node_id;
#if !defined(DPROC_NC_YIELD_TO_DEAD) /* falsifier: [store-unit] DPROC d1 */
                if (e.node_id < DNODE_MAX && dnode_state(e.node_id) == DNODE_DEAD) yield = FALSE;
#endif
                if (!yield) { pub_ahead(s, i, &o, STEP_COPY); break; }
            } else if (e.state != DPROC_KILLED || !same) {
                /* 動いているのに、表では終わっているか別の古い行: 書き直す (無いと kill が届かない)。
                 * 別のプロセスへの kill なら、その持ち主が見るまで消さずに待つ */
                if (e.state == DPROC_KILLED) {
                    SYSTIM st; tk_get_otm(&st);
                    if (!lost) lost = (UW)st.lo | 1;
                    if ((UW)st.lo - lost + 1 < 2 * HEAL_WATCH_INTERVAL) { own_lost[s] = lost; break; }
                }
                pub_entry(s, &o);
                break;
            }

            if (!disown(s, o.tid)) break;
            end_task((ID)o.tid);
            if (e.state == DPROC_KILLED) {
                dp_puts("[dproc] killed by another node  slot="); dp_putdec((UW)s);
            } else {
                dp_puts("[dproc] copy ended, it runs on node "); dp_putdec((UW)e.node_id);
            }
            dp_puts("  path="); dp_puts(e.path); dp_puts("\r\n");
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* dproc_on_node_dead — フェイルオーバー                              */
/* RUNNING のプロセスのみ再起動。EXITED/KILLED は再起動しない。        */
/* ------------------------------------------------------------------ */

void dproc_on_node_dead(pk_node_t dead_node)
{
    if (!vfs_ready) return;
    dproc_reap_killed();   /* ここに写しがもうあれば、それが続ける。もう 1 つ起動しない */

    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;

            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));

            /* RUNNING かつ dead_node のプロセスだけフェイルオーバー */
            if (e.state != DPROC_RUNNING) continue;
            if (e.node_id != dead_node)   continue;

            dp_puts("[dproc] failover: re-exec \"");
            dp_puts(e.path);
            dp_puts("\" from node ");
            dp_putdec((UW)dead_node);
            dp_puts(" -> node ");
            dp_putdec((UW)drpc_my_node);
            dp_puts("\r\n");

            /* ELF を自ノードで再起動 (daemon mode: stdin 不接続) */
            ID new_tid = elf_exec(e.path, e.path);
            if (new_tid < E_OK) {
                dp_puts("[dproc] re-exec failed: ");
                dp_puts(e.path);
                dp_puts("\r\n");
                /* スロットを EXITED にして誤った再試行を防ぐ */
                e.state = DPROC_EXITED;
                pub_entry(s, &e);
                continue;
            }

            /* 新しい実行情報でスロットを更新 */
            e.took       = first_of(&e);
            e.node_id    = pk_node_v1(drpc_my_node);
            e.tid        = (UW)new_tid;
            e.state      = DPROC_RUNNING;
            { SYSTIM st; tk_get_otm(&st); e.start_tick = (UW)st.lo; }
            own[s] = e;
            pub_ahead(s, i, &e, STEP_COPY);

            dp_puts("[dproc] re-exec ok  new_tid=");
            dp_putdec((UW)new_tid);
            dp_puts("\r\n");
        }
    }
}

/* ------------------------------------------------------------------ */
/* dproc_list — クラスタ全体のプロセス一覧                            */
/* ------------------------------------------------------------------ */

static const char *state_name(UB st)
{
    switch (st) {
    case DPROC_RUNNING: return "RUNNING";
    case DPROC_EXITED:  return "EXITED ";
    case DPROC_KILLED:  return "KILLED ";
    default:            return "FREE   ";
    }
}

void dproc_list(void)
{
    dp_puts("[dproc] cluster process table:\r\n");
    dp_puts("  slot  state    node  tid   path\r\n");

    BOOL any = FALSE;
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;

            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            if (e.state == DPROC_FREE) continue;

            dp_puts("  "); dp_putdec((UW)s);
            dp_puts("     "); dp_puts(state_name(e.state));
            dp_puts("  "); dp_putdec((UW)e.node_id);
            dp_puts("     "); dp_putdec(e.tid);
            dp_puts("  "); dp_puts(e.path);
            dp_puts("\r\n");
            any = TRUE;
        }
    }
    if (!any) dp_puts("  (no processes registered)\r\n");
}

/* ------------------------------------------------------------------ */
/* dproc_running_count — READ-ONLY count of cluster processes in the    */
/* RUNNING state (self-access R0). Iterates the SAME K-DDS-backed slot   */
/* topics dproc_list reads; mutates nothing.                            */
/* ------------------------------------------------------------------ */
UW dproc_running_count(void)
{
    UW running = 0;
    char tname[8];
    for (INT s = 0; s < DPROC_MAX; s++) {
        slot_topic_name(s, tname);
        for (W i = 0; i < KDDS_TOPIC_MAX; i++) {
            if (!kdds_topics[i].open) continue;
            if (!dp_streq(kdds_topics[i].name, tname)) continue;
            if (kdds_topics[i].data_len < (UH)sizeof(DPROC_ENTRY)) continue;
            DPROC_ENTRY e;
            dp_memcpy(&e, kdds_topics[i].data, (INT)sizeof(e));
            if (e.state == DPROC_RUNNING) running++;
        }
    }
    return running;
}
