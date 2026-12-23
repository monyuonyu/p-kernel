/*
 *  cluster_stat.c — クラスタ状態モニタ (ring-3 デーモン)
 *
 *  K-DDS トピックを subscribe してクラスタ全体の状態を表示する。
 *
 *  購読トピック:
 *    "vital/0"     — ノード 0 の Vital Signs (生存監視、分散モードのみ)
 *    "moe/score/0" — ノード 0 の MoE スコア (各クラスの推論精度)
 *    "proc/0"      — プロセス表の 1 行目
 *
 *  表示内容:
 *    - 各ノードの生存状態と負荷
 *    - MoE スコア (クラスごとの推論精度)
 *    - プロセス表の 1 行目
 *
 *  実行方法:
 *    p-kernel shell> spawn cluster_stat.elf
 *    → クラスタ状態を 3 回サンプリングして終了
 */

#include "plibc.h"

/* ------------------------------------------------------------------ */
/* Vital Signs (arch/common/include/vital.h の VITAL_DATA と同レイアウト) */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) {
    unsigned char node_id;
    unsigned char peers_alive;  /* ALIVE と見ているピア数 */
    unsigned char topics;       /* 開いている K-DDS トピック数 */
    unsigned char _pad;
    unsigned int  uptime_s;
    unsigned int  replica_sent;
    unsigned int  replica_recv;
    unsigned int  recovered;
} VitalPkt;     /* 20 bytes */

/* ------------------------------------------------------------------ */
/* MoE スコアパケット (moe.h の MOE_SCORE と同レイアウト)              */
/* ------------------------------------------------------------------ */
typedef struct {
    unsigned char node_id;
    unsigned char accuracy[3];   /* [0]=normal [1]=alert [2]=critical */
    unsigned int  total_infer;
    unsigned int  correct[3];
} MoeScore;

/* ------------------------------------------------------------------ */
/* プロセス表の 1 行 (dproc.h の DPROC_ENTRY と同レイアウト)           */
/* ------------------------------------------------------------------ */
typedef struct __attribute__((packed)) {
    char           path[28];
    unsigned int   tid;
    unsigned char  node_id;
    unsigned char  state;       /* 0=FREE 1=RUNNING 2=EXITED 3=KILLED */
    unsigned short _pad;
    unsigned int   start_tick;
} ProcStat;     /* 40 bytes */

/* ------------------------------------------------------------------ */
/* 出力ヘルパー                                                        */
/* ------------------------------------------------------------------ */
static void puts_s(const char *s)
{
    sys_write(1, s, plib_strlen(s));
}

static void putu(unsigned int v)
{
    char buf[12]; int i = 11; buf[i] = '\0';
    if (v == 0) { puts_s("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = '0' + (v % 10); v /= 10; }
    puts_s(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* 各トピックの表示                                                    */
/* ------------------------------------------------------------------ */
static void show_vital(int h_vital)
{
    VitalPkt v;
    int n = sys_topic_sub(h_vital, &v, (int)sizeof(v), 500);
    if (n != (int)sizeof(v)) {
        puts_s("  vital/0    : (no data)\r\n");
        return;
    }
    puts_s("  vital/0    : node="); putu(v.node_id);
    puts_s("  peers=");  putu(v.peers_alive);
    puts_s("  topics="); putu(v.topics);
    puts_s("  uptime="); putu(v.uptime_s);
    puts_s("s  replica sent/recv="); putu(v.replica_sent);
    puts_s("/");         putu(v.replica_recv);
    puts_s("\r\n");
}

static void show_moe(int h_moe)
{
    MoeScore m;
    int n = sys_topic_sub(h_moe, &m, (int)sizeof(m), 500);
    if (n != (int)sizeof(m)) {
        puts_s("  moe/score/0: (no data)\r\n");
        return;
    }
    puts_s("  moe/score/0: node="); putu(m.node_id);
    puts_s("  acc=[normal=");   putu(m.accuracy[0]); puts_s("%");
    puts_s(" alert=");          putu(m.accuracy[1]); puts_s("%");
    puts_s(" critical=");       putu(m.accuracy[2]); puts_s("%]");
    puts_s("  total=");         putu(m.total_infer);
    puts_s("\r\n");
}

static void show_proc(int h_proc)
{
    ProcStat p;
    int n = sys_topic_sub(h_proc, &p, (int)sizeof(p), 200);
    if (n != (int)sizeof(p)) {
        puts_s("  proc/0     : (no data)\r\n");
        return;
    }
    puts_s("  proc/0     : path="); puts_s(p.path);
    puts_s("  tid="); putu(p.tid);
    puts_s("  node="); putu(p.node_id);
    puts_s(p.state == 1 ? "  RUNNING" : p.state == 2 ? "  EXITED" : "  KILLED");
    puts_s("\r\n");
}

/* ------------------------------------------------------------------ */
/* メイン                                                              */
/* ------------------------------------------------------------------ */
void _start(void)
{
    puts_s("[cluster_stat] p-kernel cluster state monitor\r\n");

    /* QoS=2 (LATEST_ONLY): 最後の値をすぐ返す */
    int h_vital = sys_topic_open("vital/0",     2);
    int h_moe   = sys_topic_open("moe/score/0", 2);
    int h_proc  = sys_topic_open("proc/0",      2);

    if (h_vital < 0 || h_moe < 0 || h_proc < 0) {
        puts_s("[cluster_stat] ERROR: topic_open failed\r\n");
        sys_exit(1);
    }

    int rounds = 3;

    for (int i = 0; i < rounds; i++) {
        puts_s("\r\n--- cluster stat [");
        putu((unsigned int)(i + 1));
        puts_s("/");
        putu((unsigned int)rounds);
        puts_s("] ---\r\n");

        show_vital(h_vital);
        show_moe(h_moe);
        show_proc(h_proc);

        if (i + 1 < rounds)
            tk_dly_tsk(2000);   /* 2 秒待って再サンプリング */
    }

    sys_topic_close(h_vital);
    sys_topic_close(h_moe);
    sys_topic_close(h_proc);

    puts_s("[cluster_stat] done\r\n");
    sys_exit(0);
}
