/*
 *  persist.h (x86)
 *  Phase 7 — Flash/Disk Persistence for K-DDS Topics
 *
 *  目標: 全ノードが同時に電源を失っても K-DDS トピックが消えない。
 *
 *  仕組み:
 *    - persist_task() が 30 秒ごとに全 open トピックを FAT32 に書き込む
 *    - 起動直後 (ネットワーク前) に persist_restore_all() がディスクから復元
 *    - シェルから手動操作も可能 (persist save / list / clear)
 *
 *  ファイル形式:
 *    ファイルパス: /kd_<name_escaped>.dat
 *    name_escaped: トピック名の '/' を '_' に置換
 *    例:  "sensor/watchdog" → /kd_sensor_watchdog.dat
 *
 *  レコード形式 (PERSIST_RECORD, 264 bytes。バージョン 1 は data が 128B の
 *  168 bytes、2 は num の無い 232 bytes で、どちらも読める):
 *    magic    4B   PERSIST_MAGIC
 *    version  1B   PERSIST_VERSION
 *    qos      1B   KDDS_QOS_*
 *    data_len 2B   有効データバイト数
 *    name    32B   トピック名 (null terminated)
 *    data   192B   最新データ (KDDS_DATA_MAX)
 *    num     32B   題目が作られた時の番号 (replica.h)
 *
 *  /replica.tab: 見た番号の一覧 (REPLICA_DISK_TAB)。無いか壊れていれば、題目は番号だけで戻る
 */

#pragma once
#include "kernel.h"
#include "kdds.h"         /* KDDS_DATA_MAX */
#include "replica.h"      /* REPLICA_NUM */

/* ------------------------------------------------------------------ */
/* 定数                                                                */
/* ------------------------------------------------------------------ */

#define PERSIST_MAGIC      0x544B4450UL   /* "PDKT" LE */
#define PERSIST_VERSION    3
#define PERSIST_V1_DATA    128            /* バージョン 1 の data[] の大きさ */
#define PERSIST_INTERVAL_S 30             /* 自動保存間隔 (秒) */

/* ------------------------------------------------------------------ */
/* レコード構造                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    UW   magic;           /* PERSIST_MAGIC                     */
    UB   version;         /* PERSIST_VERSION                   */
    UB   qos;             /* KDDS_QOS_*                        */
    UH   data_len;        /* data[] の有効バイト数             */
    char name[32];        /* トピック名 (null terminated)      */
    UB   data[KDDS_DATA_MAX]; /* 最新データ                    */
    REPLICA_NUM num[REPLICA_NUM_MAX];
} __attribute__((packed)) PERSIST_RECORD;   /* 264 bytes */

/* ------------------------------------------------------------------ */
/* 統計                                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    UW saved;       /* 保存したトピック数 (累計)  */
    UW restored;    /* 復元したトピック数         */
    UW checkpoints; /* チェックポイント実行回数   */
    UW errors;      /* 書き込みエラー数           */
} PERSIST_STATS;

extern PERSIST_STATS persist_stats;

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

/* 全 open トピックをディスクに保存する (ネットワーク前後どちらからも呼べる) */
void persist_checkpoint(void);

/* 起動時: ディスクから kdds_topics[] へ復元 (ネットワーク前に呼ぶ) */
void persist_restore_all(void);

/* 定期保存タスク (30 秒ごとに persist_checkpoint を呼ぶ) */
void persist_task(INT stacd, void *exinf);

/* シェル: ディスク上の保存済みトピックを一覧表示 */
void persist_list(void);

/* シェル: 保存済みトピックを全削除 */
void persist_clear(void);
