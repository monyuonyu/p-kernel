/* ark_peer.h - 4a of 30-module/ark-handover.md §8, slice 2 (ARK-PUB-CARRIER):
 * the carrier of ark_pub.c's record. A node asks a peer directly for its signed
 * ark key record over a pmesh port of its own (no p-fs name: the name table is
 * 16 refs; no kdds topic: the hosted singleton budget is 18 of 20 named). The
 * reader checks it with arkp_accept and keeps the pins in a node-local file
 * (ark.pins in PKERNEL_PFS_DIR, next to ark.key; never replicated).
 *
 * Shell (hosted only, `ark peer ...`):
 *   ark peer self          this node's ark public key (only if it has an ark.key)
 *   ark peer ask <node>    ask the node for its record (10 s): NEW / NEWER /
 *                          STALE / refused (...) / no answer
 *   ark peer list          the pins
 *   ark peer forget <node> the person forgets a pin (a reinstalled node)
 * A node with no ark.key does not answer (asking never makes a key on the peer).
 * A record is taken only from the node asked, while the ask is open. */
#ifndef PKERNEL_ARK_PEER_H
#define PKERNEL_ARK_PEER_H

#include "kernel.h"

#define ARKPEER_PORT      7389          /* pmesh port (pmesh_bind), hosted only */
#define ARKPEER_ASK_MAGIC 0x31515041u   /* "APQ1" little endian */
#define ARKPEER_REC_MAGIC 0x31525041u   /* "APR1" little endian */
#define ARKPEER_ASK_MS    10000         /* how long `ark peer ask` waits         */

/* bind the pmesh port; after pmesh_init (usermain, hosted Linux only) */
void ark_peer_init(void);
/* `ark peer <a..>`: a points after "peer" */
void ark_peer_cmd(const UB *a, UW al, void (*pr)(const char *));
/* 4e: `ark peer ask` for the custody task: 1 = it answered now and is pinned by this ask
 * (NEW), 0 = it answered and was pinned before (NEWER, STALE), -1 = no answer, -2 = refused (another node key, a bad record),
 * -3 = another ask is open */
INT ark_peer_ask(UW node, void (*pr)(const char *));
/* `ark peer forget`: 0 = forgotten, -1 = no pin, -3 = an ask is open */
INT ark_peer_drop(UW node, void (*pr)(const char *));
/* 4b-2: copy the pinned peers (node, ark public key), at most max; how many */
INT ark_peer_pinned(UW *node, U1 (*ark)[32], INT max);

#endif
