/*
 *  pfs_repl.h — p-fs P1: region-scoped gossip replication of blocks.
 *
 *  Spec: docs/architecture/20-architecture/p-fs.md §2.2 (gossip 複製), §5 (P1 row).
 *
 *  P1 generalizes sfs.c from "/shared files, all-to-all" to "any
 *  content-addressed block, region-scoped":
 *
 *    pfs_put on node A (new block)
 *      -> ANNOUNCE {id, len, origin} on K-DDS topic "pfs/ann"
 *         (KDDS_SCOPE_REGION — only same-region peers hear it)
 *      -> a peer lacking the id publishes WANT {id} on "pfs/want"
 *      -> any holder streams the bytes to the requester over a private
 *         pmesh UDP port (PFSR_PORT) in sfs.c-style 512B chunks
 *         (block payloads are <= PFS_BLOCK_MAX = 4096 B, far over the
 *          KDDS_DATA_MAX = 192 B topic-payload limit — exactly the
 *          "sfs.c 型の独自 UDP を一般化" row of p-fs.md §4)
 *      -> the receiver re-hashes the assembled bytes, verifies the
 *         block-id (content addressing makes transfers self-checking),
 *         and pfs_put_origin()s it — which dedups naturally and
 *         re-announces, so the block gossips on through the region.
 *
 *  Boot sync (sfs_boot_sync generalized): a starting node publishes
 *  SYNC on "pfs/sync"; every holder streams it all of its blocks.
 *  Duplicate streams are harmless — the store dedups by id.
 *
 *  Symmetric by construction: every node runs the same task; there is
 *  no master copy, no central index (p-fs.md §4 invariants).
 *
 *  NOT yet in this minimal P1 (honest scope): tombstones (blocks are
 *  immutable and there is no pfs delete yet) and the consistent-hash
 *  responsibility set (that is P3).
 *
 *  LP64 / wire discipline: every wire field is U1/UH/UW (8/16/32 bit —
 *  include/typedef.h pins UW to unsigned int on all four arches); the
 *  block-id stays U1[PFS_ID_LEN]. _Static_asserts in pfs_repl.c pin
 *  every packet's exact byte size so the wire image is ABI-identical
 *  across aarch64 / x86_64 / i686 (feedback_lp64_typedef_trap).
 */

#pragma once
#include "kernel.h"
#include "pk_node.h"   /* pk_node_t, pk_node8_t (N2a) */
#include "pfs_block.h"

/* ------------------------------------------------------------------ */
/* constants                                                           */
/* ------------------------------------------------------------------ */

#define PFSR_PORT        7382          /* pmesh port for chunk transfer  */
#define PFSR_VERSION     1
#define PFSR_CHUNK_SIZE  512           /* sfs.c chunk size, generalized  */

/* control-message magics (K-DDS payloads) */
#define PFSR_ANN_MAGIC   0x4E414650UL  /* "PFAN" LE */
#define PFSR_WANT_MAGIC  0x54574650UL  /* "PFWT" LE */
#define PFSR_SYNC_MAGIC  0x59534650UL  /* "PFSY" LE */

/* chunk-transfer magic (private UDP port, sfs-style) */
#define PFSR_BLK_MAGIC   0x4B424650UL  /* "PFBK" LE */
#define PFSR_BLK_CHUNK   0x01          /* the only type so far           */

/* G35: hold-ACK magic — a UNICAST "I durably hold your block" sent point-to-
 * point to the block's origin (same pmesh port as CHUNK, discriminated by
 * magic). The K-DDS announce/announce-back plane is a single LATEST_ONLY slot
 * that loses DISTINCT holders under concurrent multi-point replication, so the
 * origin's holder_count (the grounded-threat signal) can lag far behind the
 * real, already-durable replicas. This reliable point-to-point ack closes that
 * perception gap without a shared, clobberable slot — each holder confirms on
 * its own unicast path, so plural protection's threat falls promptly. */
#define PFSR_HOLD_MAGIC  0x444C4650UL  /* "PFLD" LE */

/* boot list (hosted; research/ark-keys-recovery.md section 2, second slice): a
 * starting node asks each peer of its region what it holds and wants only what it
 * lacks. An older node knows neither magic and drops both. */
#define PFSR_LASK_MAGIC  0x414C4650UL  /* "PFLA" LE */
#define PFSR_LIST_MAGIC  0x4C4C4650UL  /* "PFLL" LE */
#define PFSR_LIST_N      16            /* ids in one answer                */
#define PFSR_LIST_HEAD   44            /* PFSR_LIST_PKT before its ids     */

/* K-DDS topics (all REGION-scoped) */
#define PFSR_TOPIC_ANN   "pfs/ann"
#define PFSR_TOPIC_WANT  "pfs/want"
#define PFSR_TOPIC_SYNC  "pfs/sync"

/* want-retry policy: a peer that heard an ANNOUNCE but still lacks the
 * block re-publishes WANT until the block arrives (lost control msgs /
 * lost chunks self-heal) or the try budget runs out. */
#define PFSR_PENDING_MAX    8          /* outstanding wanted blocks      */
#define PFSR_WANT_RETRY_MS  600        /* re-WANT interval               */
#define PFSR_WANT_TRIES     10         /* give up after this many WANTs  */

/* ------------------------------------------------------------------ */
/* wire formats — fixed-width fields only, sizes pinned in pfs_repl.c  */
/* ------------------------------------------------------------------ */

/* ANNOUNCE — "I just stored a new block" (K-DDS "pfs/ann", REGION).
 * seq is a per-announcer counter: subscribers poll the LATEST_ONLY
 * topic and act once per (src_node, seq), dkva.c-style. */
typedef struct {
    UW   magic;                    /* PFSR_ANN_MAGIC                    */
    UW   seq;                      /* per-announcer, starts at 1        */
    pk_node8_t src_node;                 /* announcer                         */
    pk_node8_t origin;                   /* node that first created the block */
    UH   _pad;
    UW   len;                      /* block length in bytes             */
    U1   id[PFS_ID_LEN];           /* block-id = sha256(bytes)          */
} __attribute__((packed)) PFSR_ANN_PKT;     /* 4+4+1+1+2+4+32 = 48 B   */

/* WANT — "send me this block" (K-DDS "pfs/want", REGION). */
typedef struct {
    UW   magic;                    /* PFSR_WANT_MAGIC                   */
    UW   seq;                      /* per-requester, starts at 1        */
    pk_node8_t src_node;                 /* requester                         */
    U1   _pad[3];
    U1   id[PFS_ID_LEN];
} __attribute__((packed)) PFSR_WANT_PKT;    /* 4+4+1+3+32 = 44 B       */

/* SYNC — "stream me everything you have" (K-DDS "pfs/sync", REGION).
 * The block-granular sfs_boot_sync(). */
typedef struct {
    UW   magic;                    /* PFSR_SYNC_MAGIC                   */
    UW   seq;                      /* per-requester, starts at 1        */
    pk_node8_t src_node;                 /* requester                         */
    U1   _pad[3];                  /* [0] = 1 (hosted): I read lists, a
                                    * node that gives them streams nothing;
                                    * 0 before 2026-12-28, on bare metal and
                                    * when the lists did not bring it all */
} __attribute__((packed)) PFSR_SYNC_PKT;    /* 4+4+1+3 = 12 B          */

/* CHUNK — block bytes over the private pmesh port. Generalizes
 * sfs.c's FILE_START + FILE_CHUNK pair: because every chunk is
 * self-describing (id + total_len in each packet), chunk_idx == 0
 * doubles as the START that (re)initializes the receiver state. */
typedef struct {
    UW   magic;                    /* PFSR_BLK_MAGIC                    */
    U1   version;                  /* PFSR_VERSION                      */
    U1   type;                     /* PFSR_BLK_CHUNK                    */
    pk_node8_t src_node;                 /* sender                            */
    pk_node8_t origin;                   /* creator (preserved across hops)   */
    U1   id[PFS_ID_LEN];           /* block-id                          */
    UW   total_len;                /* whole-block byte count            */
    UW   chunk_idx;                /* 0-based, in order (sfs-style)     */
    UH   chunk_len;                /* valid bytes in data[]             */
    UH   _pad;
    U1   data[PFSR_CHUNK_SIZE];
} __attribute__((packed)) PFSR_BLK_PKT;     /* 52 + 512 = 564 B        */

/* HOLD-ACK — unicast "I (src_node) durably hold block id" to its origin.
 * Sent on PFSR_PORT; discriminated from CHUNK by magic. (G35 reliable
 * holder confirmation — see PFSR_HOLD_MAGIC.) */
typedef struct {
    UW   magic;                    /* PFSR_HOLD_MAGIC                   */
    pk_node8_t src_node;                 /* the holder confirming             */
    pk_node8_t origin;                   /* creator (= the intended receiver) */
    UH   _pad;
    U1   id[PFS_ID_LEN];           /* block-id held                     */
} __attribute__((packed)) PFSR_HOLD_PKT;    /* 4+1+1+2+32 = 40 B       */

/* LASK: which ids after h.id do you hold? (unicast, h.magic = PFSR_LASK_MAGIC) */
typedef struct {
    PFSR_HOLD_PKT h;
    UW   nonce;                    /* random, new for each page: src of a
                                    * packet can be anybody's word, so only
                                    * an answer that repeats it is read   */
} __attribute__((packed)) PFSR_LASK_PKT;    /* 40 + 4 = 44 B            */

/* LIST: the ids after `after` that src holds, smallest first (unicast) */
typedef struct {
    UW   magic;                    /* PFSR_LIST_MAGIC                   */
    pk_node8_t src_node;
    U1   n;                        /* ids that follow                   */
    U1   last;                     /* 1 = nothing after these           */
    U1   _pad;
    UW   nonce;                    /* the question's                    */
    U1   after[PFS_ID_LEN];        /* the question's id                 */
    U1   ids[PFSR_LIST_N][PFS_ID_LEN];   /* only n of them are sent     */
} __attribute__((packed)) PFSR_LIST_PKT;    /* 44 + 16*32 = 556 B      */

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

/* Init: open the three REGION-scoped K-DDS topics, bind PFSR_PORT on
 * pmesh, register the pfs_block put-hook. Call at boot after
 * pmesh_init() + kdds_init() (same ordering rule as kdds itself). */
void pfs_repl_init(void);

/* Replication task (poll the control topics, retry WANTs, one-shot
 * boot sync). Create after drpc_init() — needs drpc_my_node. */
void pfs_repl_task(INT stacd, void *exinf);

/* Store a block tagged with this node as creator (origin =
 * drpc_my_node when distributed, PFS_ORIGIN_SELF otherwise) so every
 * replica's `pfs ls` shows the same origin. The put-hook then
 * announces it to the region. */
INT  pfs_repl_put(const void *buf, UW len, U1 id_out[PFS_ID_LEN]);

/* Ask the region for a block by id (rides the pending-WANT retry
 * table; no-op if already held or not distributed). Used by the P2
 * DAG layer to fetch a manifest learned from a ref beacon. */
void pfs_repl_want(const U1 id[PFS_ID_LEN]);

/* B5 wire stage 2 (research/b5-wire2.md §2 1): the same two, quiet. The put
 * is not announced; a block wanted quietly is not re-announced when it
 * arrives. Per id (a ring of 64), never the global announce_suppress below.
 * pfs_repl_quiet_count: the announces left out so far. Hosted only. */
#if defined(_TK_HOSTED_LIBC_)
INT  pfs_repl_put_quiet(const void *buf, UW len, U1 id_out[PFS_ID_LEN]);
void pfs_repl_want_quiet(const U1 id[PFS_ID_LEN]);
UW   pfs_repl_quiet_count(void);
/* the quiet want sent straight to one holder (unicast, not the region slot) */
void pfs_repl_want_from(const U1 id[PFS_ID_LEN], pk_node_t holder);
/* `pfs orgtest` (PFS-ORIGIN-SELF-ON-SEND, O4): the origin a block is sent with,
 * in and out of the table, own and a peer's. Single node, PKERNEL_PFS_DIR. */
INT  pfs_repl_origin_self_test(void (*emit)(const char *));
#endif

/* Shell helpers (`pfs put <text>` / `pfs ls`) — print via tmonitor. */
void pfs_repl_put_cmd(const UB *text, UW len);
void pfs_repl_ls(void);

/* UDP receive callback (bound to PFSR_PORT). */
void pfs_repl_rx(pk_node_t src_node, UH dst_port, const UB *data, UH len);

/* ------------------------------------------------------------------ */
/* G28 hooks — let the protected-object layer (protect.c) ride P1.     */
/* ------------------------------------------------------------------ */

/* Announce observer: fires for every fresh ANNOUNCE this node HEARS from a
 * peer (per (src_node, seq)), whether or not we already hold the block.
 * protect.c registers here to count, from gossip alone, how many neighbours
 * durably hold a protected unit — the grounded signal that lowers its
 * threat. NULL clears it. Keeps pfs_repl.c oblivious to protect.c. */
typedef void (*PFSR_ANN_HOOK)(pk_node_t src_node, const U1 id[PFS_ID_LEN]);
void pfs_repl_set_announce_hook(PFSR_ANN_HOOK fn);

/* Actuator: re-announce a block we already hold so lacking / late
 * neighbours WANT + pull it into their durable store. No-op if we do not
 * hold it or are not distributed. This is how the protect layer pours the
 * network's force onto an at-risk unit (drives it toward >=R replicas). */
void pfs_repl_reannounce(const U1 id[PFS_ID_LEN]);

/* G35: DIRECTLY push (unicast) a block we hold to one neighbour — point-to-
 * point, bypassing the clobberable region announce slot. The receiver stores
 * it (idempotent: a duplicate is ignored) and unicasts a hold-ack back. The
 * protect actuator uses this to RELIABLY place a protected unit on a specific
 * non-holder neighbour even while many points replicate at once (the broadcast
 * announce loses DISCOVERY under concurrency; this does not). No-op if we don't
 * hold it / not distributed / dst invalid. */
void pfs_repl_push(const U1 id[PFS_ID_LEN], pk_node_t dst_node);

/* When set, a NEW local block store does NOT auto-announce to the region
 * (the ambient P1 push is suppressed). protect.c brackets a protected put
 * with this so the protect actuator is the *sole* driver of that unit's
 * replication — separating the protected unit from the protecting power and
 * making the actuator-off control experiment honest. Default off. */
void pfs_repl_set_announce_suppress(INT on);

/* SYNC filter: when set, the boot-SYNC responder calls this for every block a
 * (re)joining peer asked for; a non-zero return EXCLUDES that block from the
 * stream. protect.c uses it so a quietly-held, not-yet-actuator-driven
 * protected unit does NOT escape via ambient sync — the protecting POWER is
 * the sole spreader of a protected unit (§2 / G28). NULL clears it; ordinary
 * blocks are then served unconditionally (P1 boot-sync unchanged). */
typedef INT (*PFSR_SYNC_FILTER)(const U1 id[PFS_ID_LEN]);
void pfs_repl_set_sync_filter(PFSR_SYNC_FILTER fn);
