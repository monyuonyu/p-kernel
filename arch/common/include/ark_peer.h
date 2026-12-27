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
 *   ark peer forget <node> the person forgets a pin (a reinstalled node), and its name
 *   ark peer name <node> [name]  the person's own name for a pinned device (none: taken
 *                          away). Kept in ark.names next to ark.pins, never sent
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
/* K2 (ark_move.h): the pinned nodes with this ark public key, at most max; how many */
INT ark_peer_by_ark(const U1 ark[32], UW *node, INT max);
/* K2: the pinned ark public key of node (0), or -1 (not pinned) */
INT ark_peer_pin_ark(UW node, U1 ark[32]);
/* K2: 1 if both numbers are pinned, with the same ark public key */
INT ark_peer_same_ark(UW a, UW b);
/* K2: node proved it holds ark's secret and named ed as its device key: pin it so.
 * 1 = a new number, or another device key than the pinned one (then old_ed = that
 * one, else zero), 0 = pinned so already, -2 = the number is pinned with another ark
 * key (someone else's device), -3 = an ask is open, -4 = the table is full */
INT ark_peer_move(UW node, const U1 ark[32], const U1 ed[32], U1 old_ed[32]);
/* `ark peer forget`: 0 = forgotten, -1 = no pin, -3 = an ask is open */
INT ark_peer_drop(UW node, void (*pr)(const char *));
/* 4b-2: copy the pinned peers (node, ark public key), at most max; how many */
INT ark_peer_pinned(UW *node, U1 (*ark)[32], INT max);
/* the person's name for a pinned device; len 0 takes it away. 0 = kept, -1 = not
 * written, -3 = an ask is open, -4 = not pinned (a name needs the key), -5 = not a name */
INT ark_peer_name_set(UW node, const char *s, INT len);
/* the same from the page: "<node> <name>" or "<node>"; -5 also when it is neither */
INT ark_peer_name_http(const char *b, INT len);
/* the name for JSON (`"` and `\` escaped, NUL ended), its length, 0 = none: of a pinned
 * node, or (ark not NULL, node unused) of the pinned device with that ark public key */
#define ARKPEER_NAME_JSON (2 * 48 + 1)
INT ark_peer_name_json(UW node, const U1 *ark, char out[ARKPEER_NAME_JSON]);

#endif
