/* ark_move.h - K2 of 30-module/research/ark-keys-recovery.md (the pure part): the
 * owner back on another device proves it holds ark.key, so that a peer takes the
 * new device's Ed25519 key for the owner.
 *
 * Why: a custodian believes only notes (AKSL, ark_life.h) under the Ed25519 key it
 * pinned. That key is the DEVICE's (node.key) and is not in the written-down
 * backup, which is ark.key alone: the owner of a broken device came back as a
 * stranger and could not stop an heir's offer (decision 12: "back = it stops").
 *
 * ark.key is an X25519 key: it cannot sign, it can open. So:
 *   ask       "my ark public key is A, my device key is E"
 *   challenge a fresh random k wrapped to A as the PEER pinned it (arkc_box_wrap)
 *   proof     HMAC-SHA-512 under k over the whole context: scheme, the owner's
 *             number, the peer's number, the owner's current note counter, A, E and
 *             the challenge itself; and E's signature over the same bytes
 * The peer keeps k (one use, ARKM_LIFE_S seconds). An old proof answers no new
 * challenge; a proof for one peer or one device key is no proof for another.
 *
 * version / scheme: scheme 1 = the X25519 wrap. A layered one (X25519 and ML-KEM,
 * inbox #65) is a new scheme number and a longer challenge; the peer names the
 * scheme and the MAC covers it, so it cannot be talked down in between.
 *
 * Whoever holds ark.key is the owner here (as for the records it opens): a leaked
 * ark.key can move the owner too (hole K3, not closed by this).
 * Pure: the caller signs, sends, and keeps the clock. Hosted only. */
#ifndef PKERNEL_ARK_MOVE_H
#define PKERNEL_ARK_MOVE_H

#include <stdint.h>
#include "ark_crypto.h"

#define ARKM_VERSION  1u
#define ARKM_X25519   1u
#define ARKM_LIFE_S   60u            /* a challenge is good for this long */

#define ARKM_OK       0
#define ARKM_E_ARG    (-1)
#define ARKM_E_FORM   (-2)           /* version, scheme, or no such challenge open */
#define ARKM_E_OLD    (-3)           /* the challenge is too old */
#define ARKM_E_CTX    (-4)           /* another owner, peer, ark key or device key */
#define ARKM_E_PROOF  (-5)           /* the MAC: not opened with ark.key */
#define ARKM_E_SIG    (-6)           /* not signed by the device key it names */

/* version 4 | scheme 4 | owner 4 | peer 4 | note seq 4 | 0 4 | ark public 32 | Ed25519 public 32 */
#define ARKM_BODY_LEN  (24 + 64)
#define ARKM_PROOF_LEN (ARKM_BODY_LEN + 64 + 64)      /* body, MAC, signature */
/* what the MAC and the signature cover: a label 16, the body, the challenge */
#define ARKM_MSG_LEN   (16 + ARKM_BODY_LEN + ARKC_WRAP_LEN)

/* a challenge the peer has open (one per asking node) */
typedef struct {
    uint8_t  used;
    uint32_t src;
    uint64_t t;
    uint8_t  k[32], ark_pub[32], ed_pub[32], wrap[ARKC_WRAP_LEN];
} arkm_open;

/* the peer: a fresh challenge for src, who says it holds ark_pub (the caller has
 * found that key among its pins) and names ed_pub. ARKM_OK and o->wrap to send */
int arkm_challenge(arkm_open *o, uint32_t src, const uint8_t ark_pub[32],
                   const uint8_t ed_pub[32], uint64_t now);
/* the owner: the proof for `peer`'s challenge, without its signature; msg = what
 * the caller signs with the device key into out + ARKM_PROOF_LEN - 64. E_PROOF:
 * the challenge does not open with ark_sk */
int arkm_prove(uint8_t out[ARKM_PROOF_LEN], uint8_t msg[ARKM_MSG_LEN],
               const uint8_t wrap[ARKC_WRAP_LEN], const uint8_t ark_sk[32],
               uint32_t owner, uint32_t peer, uint32_t seq, const uint8_t ed_pub[32]);
/* the peer: ARKM_OK and the owner's note counter in *seq. A challenge of src is
 * used up by any answer from src, right or wrong */
int arkm_verify(arkm_open *o, uint32_t src, uint32_t me,
                const uint8_t proof[ARKM_PROOF_LEN], uint64_t now, uint32_t *seq);

#endif /* PKERNEL_ARK_MOVE_H */
