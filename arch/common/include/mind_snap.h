/*
 *  mind_snap.h — ROADMAP 1-5, the mind snapshot (PR-1). Hosted only.
 *
 *  Design and pass lines: docs/architecture/30-module/research/mind-snapshot.md
 *  Test: tests/host/run_mind_snapshot.sh (+ _nc.sh for the four negatives).
 *
 *  A MIND_SNAP record pins, by content id, the versions of everything the
 *  mind is made of at one moment: the self-built code, the dtr weights, the
 *  r3 weights, the facts, the engrams, the lineage, the law floor, the stop
 *  state and the human chapter. It is saved under the node-local name
 *  "self/snap" (self/ names never leave the node, pfs_dag.c pd_self_name)
 *  and one self/lin entry of kind LM_SELF_EV_SNAPSHOT names it.
 *
 *  Bare metal has none of this (no `mind snapshot`); every declaration here
 *  is inside _TK_HOSTED_LIBC_ so the bare .text does not change.
 */
#ifndef MIND_SNAP_H
#define MIND_SNAP_H

#ifdef _TK_HOSTED_LIBC_
#include "kernel.h"
#include "pfs_block.h"      /* PFS_ID_LEN */

#define MSNAP_MAGIC    0x50414E53UL   /* "SNAP" LE */
#define MSNAP_VER      1
#define MSNAP_NSLOT    9

/* slot kinds, in record order (memo §2) */
#define MSNAP_K_CODE     1
#define MSNAP_K_DTR      2
#define MSNAP_K_R3       3
#define MSNAP_K_FACTS    4
#define MSNAP_K_ENGRAMS  5
#define MSNAP_K_LINEAGE  6
#define MSNAP_K_FLOOR    7
#define MSNAP_K_STOP     8
#define MSNAP_K_HUMAN    9

/* slot states */
#define MSNAP_S_ABSENT      0   /* nothing there (id all zero)                 */
#define MSNAP_S_HEAD        1   /* id = a p-fs head manifest id (can go back)  */
#define MSNAP_S_DIGEST      2   /* id = sha256 of RAM state (can only compare) */
#define MSNAP_S_UNREADABLE  3   /* there, but could not be read                */

typedef struct {
    U1 kind;                    /* MSNAP_K_*                                   */
    U1 state;                   /* MSNAP_S_*                                   */
    U2 _pad;
    U4 seq;                     /* head: manifest seq; digest: a count / epoch */
    U1 id[PFS_ID_LEN];
} __attribute__((packed)) MSNAP_SLOT;          /* 40 B */

typedef struct {
    U4 magic;                   /* MSNAP_MAGIC                                 */
    U4 version;                 /* MSNAP_VER                                   */
    U4 nslot;                   /* MSNAP_NSLOT                                 */
    U4 _pad;                    /* no time: the same state is the same id      */
    MSNAP_SLOT slot[MSNAP_NSLOT];
} __attribute__((packed)) MSNAP_REC;           /* 16 + 9 x 40 = 376 B */

_Static_assert(sizeof(MSNAP_SLOT) == 40, "MSNAP_SLOT is 40 bytes");
_Static_assert(sizeof(MSNAP_REC) == 376, "MSNAP_REC is 376 bytes (one p-fs block)");
_Static_assert(sizeof(MSNAP_REC) <= PFS_BLOCK_MAX, "a snapshot fits one block");

#define MSNAP_REF      "self/snap"
#define MSNAP_REF_LEN  9

/* `mind snapshot [show]` (called from mind_cmd, under its gate) */
void mind_snap_cmd(const UB *p, const UB *end);

/* providers, each in the module that owns the state (hosted only) */
/* r3_incontext.c: sha256 of the live rw[] and the merge epoch; sha256 of the
 * held (key, value) pairs sorted by key, and their count */
void r3_snap_digest(U1 rw_id[PFS_ID_LEN], UW *epoch, U1 facts_id[PFS_ID_LEN], UW *nfacts);
/* swarm_stop.c: sha256 of the persisted stop state (signed, local, epoch, keys) */
void swarm_stop_snap(U1 id[PFS_ID_LEN], UW *nkeys);
/* pfs_dag.c: head manifest id + seq of a name from the local ref table (1 known, 0 not) */
INT  pfs_dag_head_id(const UB *name, UW nlen, U1 man_id[PFS_ID_LEN], UW *seq);
/* pfs_dag.c: a local, well-formed manifest by id (1) or not (0); own scratch */
INT  pfs_dag_man_get(const U1 id[PFS_ID_LEN], U1 prev[PFS_ID_LEN],
                     U1 content[PFS_ID_LEN], UW *seq);
/* lm_self.c: append one self/lin entry of kind LM_SELF_EV_SNAPSHOT naming the record */
INT  lm_self_append_snapshot(const U1 snap_id[PFS_ID_LEN]);
#endif /* _TK_HOSTED_LIBC_ */

#endif /* MIND_SNAP_H */
