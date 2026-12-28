/* ark_life.h - 4c-2 of 30-module/ark-handover.md §8 (the pure part): the
 * owner's signed word to its custodians ("AKSL", a sign of life).
 *
 * Why: a custodian holds a share of the owner's heir key (AKSS, 4b-2) but the
 * AKSS header names no owner and is not authenticated (audit-290), and the
 * owner's self/rec and self/heir never leave the owner's node (pfs_dag.c,
 * SELF-REF-REGION-SHARED). So the owner tells its custodians, signed with its
 * node's Ed25519 key: its node, a note counter seq, the largest self/rec and
 * self/heir versions, the heirs' keys and W of that self/heir, and the heir
 * public key and epoch it deposited. The custodian checks the note under the
 * owner's PINNED Ed25519 key (ark.pins, 4a; an unpinned owner is not believed),
 * keeps only a note newer (seq) than the last it took (a replayed old note
 * cannot bring back an old heir key or old heirs), feeds the versions to
 * ark_heir (see_heir, see_rec: H2-H4 run on signed numbers), and holds an AKSS
 * block only if its header's heir public key and epoch are the signed ones.
 *
 * Pure: the caller signs (sign.h in the product), keeps the custody record
 * (a node-local file in the product, 4c-3) and its clock. Hosted only. */
#ifndef PKERNEL_ARK_LIFE_H
#define PKERNEL_ARK_LIFE_H

#include <stdint.h>
#include "ark_heir.h"
#include "ark_depo.h"

#define ARKL_OK      0
#define ARKL_TAKEN   1        /* take: a newer note, taken (versions fed to ark_heir) */
#define ARKL_STALE   2        /* take: signed by the owner, seq not newer: nothing changed */
#define ARKL_E_ARG   (-1)
#define ARKL_E_FORM  (-2)     /* magic, version, n heirs, W */
#define ARKL_E_NODE  (-3)     /* the note is another owner's */
#define ARKL_E_SIG   (-4)     /* not signed by the pinned key */

/* "AKSL" 4, version 1, n heirs 1, 0 2, owner 4, seq 4, rec version 4,
 * heir version 4, W seconds 8, epoch 4, 0 4, heir public 32, heirs 4 x 32,
 * the AKSH chain head 32 (4c-3c; zero: no chain yet) */
#define ARKL_BODY_LEN (40 + 32 + ARKH_HEIRS_MAX * ARKH_KEY_LEN + 32)
#define ARKL_REC_LEN  (ARKL_BODY_LEN + 64)

typedef struct {
    uint32_t owner, seq;
    uint32_t rec_ver, heir_ver;          /* the largest self/rec, self/heir versions */
    uint64_t wait_s;                     /* W of that self/heir (>= ARKH_W_MIN) */
    uint32_t epoch;                      /* of the deposit (arkd_deposit.epoch) */
    uint8_t  heir_pub[32];               /* the deposited heir public key */
    int      n_heirs;                    /* 0..ARKH_HEIRS_MAX (0 = the heir cleared, 4c-5) */
    uint8_t  heirs[ARKH_HEIRS_MAX][ARKH_KEY_LEN];
    uint8_t  head[32];                   /* the AKSH chain head (ark.heir.head), 4c-3c */
} arkl_note;

/* the custodian's record for one owner (one per owner node) */
typedef struct {
    uint32_t       owner, seq;           /* seq 0: no note taken yet */
    uint32_t       epoch;
    uint8_t        heir_pub[32];
    arkh_custody_t h;
} arkl_keep;

/* the signed body (the first ARKL_BODY_LEN bytes): ARKL_BODY_LEN or E_ARG / E_FORM */
int arkl_body(uint8_t out[ARKL_BODY_LEN], const arkl_note *n);
/* the note signed with ed_sk (seed || public): ARKL_REC_LEN or an error */
int arkl_make(uint8_t out[ARKL_REC_LEN], const arkl_note *n, const uint8_t ed_sk[64]);
/* the note as owner's, under owner's pinned Ed25519 key: ARKL_OK and n, or an
 * error with n zero */
int arkl_check(const uint8_t rec[ARKL_REC_LEN], uint32_t owner, const uint8_t ed_pub[32], arkl_note *n);

/* start the record of owner (no note yet) */
void arkl_keep_init(arkl_keep *k, uint32_t owner);
/* a note for k's owner under its pinned key: TAKEN (seq newer: epoch, heir
 * public taken, the versions fed to ark_heir at now), STALE, or an error and k
 * unchanged */
int arkl_take(arkl_keep *k, const uint8_t rec[ARKL_REC_LEN], const uint8_t ed_pub[32], uint64_t now);
/* K2 (ark_move.h): the owner proved it holds ark.key. alive: every waiting offer is
 * dropped. move: that, and the numbers start over, for the owner now signs with
 * another device's key, whose counters know nothing of the old device's: the next
 * note must be newer than seq (the new device's counter, inside its proof), and any
 * version in it is newer than none. The heirs and the block stay as they are (the
 * handover goes on if the owner is gone again). Both: how many offers were dropped.
 * The caller calls move only if the last note it holds is under another key. */
int arkl_alive(arkl_keep *k);
int arkl_move(arkl_keep *k, uint32_t seq);
/* K2: the same person has written a newer version under another number (now): that
 * number's heirs are the heirs of the old number's deposit too (an heir taken away under
 * the new number must not get the old deposit), and its waiting offers are dropped. The
 * longer of the two waits holds (rule 12: never shorter). How many offers were dropped */
int arkl_follow(arkl_keep *old, const arkl_keep *now);
/* 1 if the AKSS block's header names the heir public key and epoch k took from
 * the owner's note (no note yet: 0) */
int arkl_holds(const arkl_keep *k, const uint8_t blk[ARKD_BLK_LEN]);

#endif /* PKERNEL_ARK_LIFE_H */
