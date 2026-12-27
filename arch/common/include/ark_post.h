/* ark_post.h - K1 of 30-module/research/ark-keys-recovery.md: signposts. The
 * written-down backup is ark.key (64 hex); to restore, a new device also needs the
 * id of the newest sealed index (AKSD), which changes with every version and is
 * nowhere but on the device that broke. So the owner's device leaves it with the
 * peers it has pinned, and those that took its `ark key back`: {id, records, version,
 * time, and a MAC over them under ark.key's secret} sealed to its OWN ark key. Sealing
 * takes the public key only, which every peer has: without the MAC a peer could name an
 * index it wrote itself, and its text came back as the owner's records (audit-334). A peer
 * cannot read it, keeps the newest one per device of that person, and hands them back
 * once the owner has proved it holds ark.key (`ark key back`, ark_move.h).
 *
 * Wire (pmesh ARKPEER_PORT, little endian), handled by the custody task (ark_cust.c):
 *   ASP1 magic | version | n | 0 | blob ARKPOST_BLOB | Ed25519 signature 64
 *        n = the number of the ark/rec version (newer only, per device key); signed
 *        by the device, checked under the key the peer has pinned for the sender
 *   ASK1 magic | version | n | MAC 32              kept: the owner stops sending it, if the MAC
 *        is good (ark_cust_kept_mac: under the token of K2, which goes out just before the
 *        signpost). The sender of a packet is a claim: one liar said "kept" for everyone, no
 *        signpost was left anywhere and the 64 hex brought nothing back (audit-337). Without
 *        a good one it is sent again after 5 s, 10 s, ... then once an hour
 *   ASG1 magic | version | 0 | 0 | blob            given back, before the AMR1
 *
 * Which one: the one with the most records, then the newest. Records are only ever added,
 * so what a device wrote after a restore has at least as many as what it restored; a
 * record written on a new device BEFORE the restore is an index of one, and newer. The
 * others heard are kept (ark.sign, the newest of each device) and named in full by
 * `ark rec restore`.
 *
 * Nobody pinned: nowhere to leave it (a limit; the pins come with the deposit).
 * Falsifiers: -DARK_POST_NC_NO_SEND, -DARK_POST_NC_FIRST (run_ark_post_live.sh),
 * -DARK_POST_NC_NO_MAC, -DARK_POST_NC_BY_TIME (run_ark_post_liar.sh), and those of
 * run_ark_post.sh. */
#ifndef PKERNEL_ARK_POST_H
#define PKERNEL_ARK_POST_H

#include "kernel.h"
#include "ark_crypto.h"

#define ARKPOST_PUT   0x31505341u          /* "ASP1" */
#define ARKPOST_ACK   0x314B5341u          /* "ASK1" */
#define ARKPOST_GIVE  0x31475341u          /* "ASG1" */
#define ARKPOST_BODY  56                   /* id 32 | records 4 | n 4 | time 8 | the device's key, 8 bytes */
#define ARKPOST_PT    (ARKPOST_BODY + 32)  /* and the MAC */
#define ARKPOST_BLOB  (ARKC_WRAP_LEN + ARKPOST_PT + 16)
#define ARKPOST_PUT_LEN  (16 + ARKPOST_BLOB + 64)
#define ARKPOST_ACK_LEN  (12 + 32)
#define ARKPOST_GIVE_LEN (16 + ARKPOST_BLOB)

/* the net side: 1 if d is one of these (ark_cust.c copies it to its task) */
INT  ark_post_is(const UB *d, UH len);
/* the custody task: one of these from src; asked: src is the peer this device has asked
 * to take it back just now (a given signpost counts only then) */
void ark_post_msg(UW src, const U1 *m, INT asked);
/* the custody task: hand src every signpost kept for the person with this ark key */
void ark_post_give(UW src, const U1 ark[32]);
/* the custody task, every tick: the newest index to each such peer that is up and has
 * not said it keeps it */
void ark_post_tick(void);
/* a record version was written: look soon */
void ark_post_wrote(void);
/* `ark rec restore` with no id: the i-th best index heard of (0: the one to take).
 * 1 = id and *nrec, 0 = no such */
INT  ark_post_heard(UW i, U1 id[32], UW *nrec);

#endif
