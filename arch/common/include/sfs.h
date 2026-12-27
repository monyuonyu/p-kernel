/*
 *  sfs.h (x86)
 *  Shared Folder Sync — 特定フォルダのクラスタ間ファイル同期
 *
 *  "/shared/" 以下のファイルだけを全 ALIVE ノードで複製する。
 *  K-DDS の 128 バイト制限を回避するため、独自 UDP プロトコル (port 7381) を使う。
 *
 *  動作フロー:
 *    書き込み:  vfs_write("/shared/foo.txt") → sfs_push("/shared/foo.txt")
 *               → 全 ALIVE ノードへ 512B チャンク転送 → 受信側がディスクに書く
 *
 *    削除:      vfs_unlink("/shared/foo.txt") → sfs_delete("/shared/foo.txt")
 *               → 全 ALIVE ノードへ DELETE パケット → 受信側もファイルを消す
 *               → 消した印を版の表に残す (同期での再配布を防ぐ)
 *
 *    起動時と 24 時間ごと: sfs_boot_task() → 見えるノードへ SYNC_REQ → 相手が全ファイルと印を送る
 *
 *  どちらが新しいかは版 (数, 書いた台) で決める。負けた物は /shared/old に残る。
 *  決まりは docs/architecture/30-module/sfs-versions.md。
 *
 *  制約:
 *    - 1 ファイル最大 SFS_MAX_FILE_SIZE (32 KB)
 *    - 同時受信は 1 ファイルのみ (2 ノード構成では十分)
 *    - SFS_ROOT 以外のパスは自動同期しない
 */

#pragma once
#include "kernel.h"
#include "pk_node.h"   /* pk_node_t, pk_node8_t (N2a) */

/* ------------------------------------------------------------------ */
/* 定数                                                                */
/* ------------------------------------------------------------------ */

#define SFS_PORT          7381
#define SFS_MAGIC         0x53465348UL    /* "SHFS" LE */
#define SFS_VERSION       2               /* 2: 版つき。1 とは同期しない  */
#define SFS_CHUNK_SIZE    512             /* チャンクサイズ (bytes)      */
#ifndef SFS_ENT_MAX                       /* 小さくするのは試験 (run_sfs_ver.sh の sfs_all) だけ */
#define SFS_MAX_FILE_SIZE (32 * 1024)     /* 1 ファイル最大サイズ (32 KB) */
#define SFS_ENT_MAX       96              /* 版の表: ファイルの版と消した印 */
#endif
#define SFS_MARK_DAYS     90              /* 消した印の期限 (動いていた日数) */
#define SFS_PATH_MAX      64              /* ファイルパス最大長           */
#define SFS_ROOT          "/shared"       /* 同期対象フォルダ             */
#define SFS_OLD           SFS_ROOT "/old" /* 負けた版の置き場 (同期しない) */

/* パケットタイプ */
#define SFS_FILE_START    0x01   /* 転送開始 (ファイルメタデータ)        */
#define SFS_FILE_CHUNK    0x02   /* データチャンク                       */
#define SFS_FILE_DELETE   0x03   /* 消した印                             */
#define SFS_SYNC_REQ      0x04   /* 同期要求 — 持っているファイルを全部送れ。data = 見た番号の一覧。
                                  * in_sync = 0: 一覧だけくれ (SFS_SYNC_SEEN が in_sync = 0 で返る) */
#define SFS_SYNC_END      0x05   /* その終わり: total_size = 送った件数、more = 1: 全部は送れなかった */
#define SFS_SYNC_SEEN     0x06   /* その始まり: data = 見た番号の一覧 (SFS_SEEN) */
#define SFS_VER_GONE      0x07   /* 送り手がまだ持っている、もう無い版: data = 番号 (tab, c) が total_size 個、
                                  * どれも同じ tab。頭の tab, c = その tab を何回目まで見たか */

#define SFS_SYNC_ACK      0x08   /* 頼んだ側から: 応答の chunk_idx 件目までは片付いた (受け取った・断った) */

/* ------------------------------------------------------------------ */
/* パケット構造 (624 bytes, PMESH_DATA_MAX 内)                        */
/* ------------------------------------------------------------------ */

typedef struct {
    UW   magic;                  /* SFS_MAGIC                           */
    UB   version;                /* SFS_VERSION                         */
    UB   type;                   /* SFS_FILE_*                          */
    pk_node8_t src_node;
    UB   in_sync;                /* 同期の回の番号: SYNC_REQ が付け、応答に写す (0 = 配り、一覧だけ) */
    char path[SFS_PATH_MAX];     /* ファイルパス (null terminated)      */
    UW   total_size;             /* ファイル全体バイト数 (START のみ)   */
    UW   chunk_idx;              /* チャンク番号 (0 始まり)。START・DELETE では応答の何件目か */
    UH   chunk_len;              /* このチャンクのデータバイト数        */
    pk_node8_t writer;           /* 版: 書いた (消した) 台              */
    UB   found : 1;              /* 版: 書いた所を見ていない物          */
    UB   more  : 1;              /* 送り手は、この名前の版をほかにも持っている */
    UW   ver;                    /* 版: 数                              */
    UW   sum;                    /* 中身の和 (印は 0)                   */
    UW   base;                   /* この版の前の中身の和 (0 = 無い)     */
    UW   tab, c;                 /* 版: 書いた台の表の id と、その台の何回目か */
    UW   otab, oc;               /* 版: 置き換えた (消した) 版の番号 (oc 0 = 無い) */
    UB   data[SFS_CHUNK_SIZE];   /* チャンクデータ。START・DELETE では送り手の見た番号の一覧 */
} __attribute__((packed)) SFS_PKT;
/* 4+1+1+1+1+64+4+4+2+1+1+4*7+512 = 624 bytes */

/* 見た番号の範囲: 表 tab の台が書いた lo 回目から hi 回目まで */
typedef struct { UW tab, lo, hi; } __attribute__((packed)) SFS_SEEN;   /* パケットの中でも読む */
#define SFS_SEEN_MAX  (SFS_CHUNK_SIZE / (INT)sizeof(SFS_SEEN))   /* 42: 1 パケットに入る数 */

/* ------------------------------------------------------------------ */
/* 統計                                                                */
/* ------------------------------------------------------------------ */

typedef struct {
    UW files_sent;        /* 送信完了ファイル数 */
    UW files_received;    /* 受信完了ファイル数 */
    UW files_deleted;     /* 削除伝播回数       */
    UW chunks_sent;       /* 送信チャンク数     */
    UW chunks_received;   /* 受信チャンク数     */
    UW errors;            /* エラー数           */
    UW kept_old;          /* old に移した版の数 */
    UW marks_dropped;     /* 枠が埋まって捨てた印の数 */
    UW seen_dropped;      /* 枠が埋まって忘れた「見た番号」の範囲の数 */
} SFS_STATS;

extern SFS_STATS sfs_stats;

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

/* 初期化 (分散モード検出後に呼ぶ) */
void sfs_init(void);

/* ファイルを全 ALIVE ノードへ送信する。
 * path が SFS_ROOT 以下でない場合は何もしない。 */
void sfs_push(const char *path);

/* ファイルを全 ALIVE ノードで削除する (消した印を残す)。
 * ローカルファイルは呼び出し前に vfs_unlink() 済みであること。 */
void sfs_delete(const char *path);

/* 全 ALIVE ノードとの同期を頼む。sfs_boot_task が 1 台ずつ行う。 */
void sfs_boot_sync(void);

/* 最初のピアが ALIVE になるまで待ち、同期を頼む。sfs_boot_task はそれを起動時に 1 回、
 * その後は動いている 24 時間ごとに行うタスク (途中で切れた同期は 1 分後から頼み直す) */
void sfs_first_sync(void);
void sfs_boot_task(INT stacd, void *exinf);

/* UDP 受信コールバック (SFS_PORT に登録) */
void sfs_rx(pk_node_t src_node, UH dst_port, const UB *data, UH len);

/* パスが SFS_ROOT 以下かどうかを確認する */
BOOL sfs_is_shared(const char *path);

/* 統計と消した印の一覧を表示 */
void sfs_stat(void);

/* /shared/ 以下のファイルを一覧表示 */
void sfs_list(void);
