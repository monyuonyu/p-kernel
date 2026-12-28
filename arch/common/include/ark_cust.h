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

#include <stdint.h>
#include "kernel.h"

#define ARKCUST_MAGIC       0x314C5041u    /* "APL1" little endian */
#define ARKCUST_OFFER_MAGIC 0x314F5041u    /* "APO1": the heir's offer (4c-3b) */
#define ARKCUST_ANS_MAGIC   0x31415041u    /* "APA1": the custodian's answer */

/* K2 (ark_move.h, ark-keys-recovery.md): the owner back on another device.
 *   AMQ1 magic | version | the owner's ark public key 32 | its device key 32 | nonce 16
 *   AMC1 magic | version | scheme | 0 | the challenge (ARKC_WRAP_LEN)
 *   AMP1 magic | the proof (ARKM_PROOF_LEN)
 *   AMR1 magic | version | status | offers dropped | MAC 32 under the token (zero: none)
 *   AMK1 magic | version | the token wrapped to the custodian's ark key (80 + 32 + 16) |
 *        the owner's device's signature 64: sent with every note (ark_cust.c, "the token")
 * A peer that has that ark key among its pins sends a challenge; with a good proof
 * it pins the new device key (ark_peer_move), drops every waiting offer on what it
 * keeps for that person (any number it had), and starts the numbers over where the
 * last note it holds is under another key. The custodian hands no numbers out: one
 * lying peer that answers "seq 4294967295" would lock the owner out of all others.
 * An heir takes the new key the same way. The node-local file ark.moved keeps the old
 * device key (an old note still counts at the heir, or the handover is lost when the
 * owner is gone again before depositing anew), and from which number a person proved
 * itself (a newer version under that number is a sign of life for the person's deposits
 * under other numbers, and its heirs are theirs).
 * Falsifiers: -DARK_CUST_NC_NO_WAS, -DARK_CUST_NC_NO_LINK (run_ark_move_live.sh), and
 * those of run_ark_back.sh. */
#define ARKCUST_BACK_ASK  0x31514D41u      /* "AMQ1" */
#define ARKCUST_BACK_CH   0x31434D41u      /* "AMC1" */
#define ARKCUST_BACK_PR   0x31504D41u      /* "AMP1" */
#define ARKCUST_BACK_RES  0x31524D41u      /* "AMR1" */
#define ARKCUST_TOKEN     0x314B4D41u      /* "AMK1" */

/* the custody task and its inbox (from ark_peer_init) */
void ark_cust_init(void);
/* the net side: an APL1 from src (copied, the task does the rest); 1 if it was one */
INT  ark_cust_rx(UW src, const UB *d, UH len);
/* owner: send the note to the n custodians of a deposit; the number sent. head:
 * the head of the AKSH chain sealed to heir_pub (the caller picks it: after a
 * rotate by hand the deposit's key is the old one, ARK-ROTATE-HEAD) */
INT  ark_cust_send(const U1 (*ids)[32], const UH *nodes, INT n, const U1 heir_pub[32],
                   UW epoch, const U1 head[32], void (*pr)(const char *));
/* this node's clock in seconds (time(NULL); `ark heir clock` moves it in test builds) */
uint64_t ark_cust_now_s(void);
/* `ark heir kept` */
void ark_cust_list(void (*pr)(const char *));
/* 4c-3b: `ark heir claim <owner> <node>` (the heir offers with this node's ark
 * public key; the answer comes to the custody task), `ark heir recover <owner>`
 * (the kept shares combined and compared with the heir key the owner signed),
 * `ark heir clock <days>` (-DARK_CUST_TEST_CLOCK only: this node's clock on). */
void ark_cust_claim(UW owner, UW node, const U1 my_pub[32], void (*pr)(const char *));
/* 1 = recovered: sk_out the heir key (the caller wipes it), head_out the AKSH
 * chain head of the owner's newest checked note (4c-3c); 0 = not (both zero) */
INT  ark_cust_recover(UW owner, U1 sk_out[32], U1 head_out[32], void (*pr)(const char *));
/* `ark key back [node]`: the owner of this ark.key is on this device now. PK_NODE_NONE:
 * every peer SWIM holds ALIVE, and from then on (ark.back) each one that shows up
 * later, by the custody task; a number: that peer, now. Waits up to 6 s for each */
void ark_cust_back(UW node, void (*pr)(const char *));
/* 1 if node said it took the proof of `ark key back` from this device (proven or not) */
INT  ark_cust_took(UW node);
/* the custody task: its token to node, if node is pinned (ark_cust.c, "the token") */
void ark_cust_token(UW node);
/* the proof in "I keep your signpost" (ark_post.c): a MAC under the token over the signpost's
 * own signature (another at every sealing: an answer to an earlier one is worth nothing), who
 * keeps it, and the version. ark: the person, at the peer; NULL: this device's own ark.key,
 * at the owner. 0 = made */
INT  ark_cust_kept_mac(U1 out[32], const U1 *ark, UW peer, const U1 sig[64], UW n);
void ark_cust_clock(UW days, void (*pr)(const char *));

#endif
