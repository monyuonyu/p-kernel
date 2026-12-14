/* ark_cust.h - 4c-3a of 30-module/ark-handover.md §8: the wiring of the
 * owner's signed sign of life (ark_life.c) to its custodians, and the
 * custodian keeping its share. Hosted Linux only.
 *
 * Wire (pmesh ARKPEER_PORT, little endian):
 *   APL1 magic u32 | AKSS id 32 | the owner's Ed25519 public key 32 (a claim,
 *   never trusted: only the NC build and the log use it) | AKSL ARKL_REC_LEN
 * Owner: after `ark heir deposit` and on `ark heir life`, one APL1 per
 * custodian of the deposit (the heir: the one key of ark/heir; none set: not
 * sent). Custodian: the net task copies an APL1 into a 4-slot inbox; the
 * custody task checks it under the owner's PINNED Ed25519 key (ark.pins;
 * unpinned: refused), takes it (arkl_take: newer seq only), fetches the AKSS,
 * holds it only if it names the signed heir key and epoch and opens with this
 * node's ark.key, and keeps it in the node-local file ark.custody (8 owners).
 * Shell: `ark heir life` (send again), `ark heir kept` (the kept list).
 * Falsifier: -DARK_CUST_NC_NOPIN (an unpinned owner's claimed key believed). */
#ifndef PKERNEL_ARK_CUST_H
#define PKERNEL_ARK_CUST_H

#include "kernel.h"

#define ARKCUST_MAGIC 0x314C5041u          /* "APL1" little endian */

/* the custody task and its inbox (from ark_peer_init) */
void ark_cust_init(void);
/* the net side: an APL1 from src (copied, the task does the rest); 1 if it was one */
INT  ark_cust_rx(UW src, const UB *d, UH len);
/* owner: send the note to the n custodians of a deposit; the number sent */
INT  ark_cust_send(const U1 (*ids)[32], const UH *nodes, INT n, const U1 heir_pub[32],
                   UW epoch, void (*pr)(const char *));
/* `ark heir kept` */
void ark_cust_list(void (*pr)(const char *));

#endif
