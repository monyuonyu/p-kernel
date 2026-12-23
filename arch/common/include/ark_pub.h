/* ark_pub.h - 4a of 30-module/ark-handover.md §8: how a node learns a peer's
 * ark public key (the X25519 key its heir shares are wrapped to).
 *
 * The record a node hands to whoever asks for its ark key (ark-handover.md §8:
 * asked for directly at the hand-over (the carrier is slice 2), not spread as a p-fs name -- the name
 * table is 16 refs and one name per peer would crowd out the node's own
 * ark/rec) is {magic, version, node, seq, ark public key, Ed25519 public key}
 * and an Ed25519 signature over all of it by that node's key (sign.h, one key
 * per NODE, never a person). Anyone can answer for any node, so the reader
 * decides what to believe:
 *   - the body names the node of the name (a record of node 7 given as
 *     node 9's is refused) and its signature verifies under its own Ed25519 key
 *   - the first such record pins that Ed25519 key for the node (TOFU, the trust
 *     model of signing.md §3: there is no directory of node keys to ask)
 *   - later records must verify under the pinned key; a higher seq replaces the
 *     ark key, an equal or lower one is stale; another Ed25519 key for a pinned
 *     node is refused until the person forgets the pin (a reinstalled node has
 *     a new key: as ssh's known_hosts)
 * Limit (TOFU): whoever is read first for a node is pinned; a forger that
 * answers for node n before node n itself is believed until forgotten.
 *
 * Pure: the caller signs with the node's secret key (sign.h in the product) and
 * keeps the pin table (a node-local pfs_dur file in the product, 4a wiring). Not yet called
 * by the product. */
#ifndef PKERNEL_ARK_PUB_H
#define PKERNEL_ARK_PUB_H

#include <stdint.h>

#define ARKP_MAGIC    0x50424B41u   /* "AKBP" little endian */
#define ARKP_VERSION  1u
#define ARKP_BODY_LEN (16 + 32 + 32)
#define ARKP_REC_LEN  (ARKP_BODY_LEN + 64)
#define ARKP_PIN_MAX  64

#define ARKP_STALE    0      /* signed by the pinned key, seq not newer: nothing changed */
#define ARKP_NEW      1      /* first record of the node: its Ed25519 key is pinned */
#define ARKP_NEWER    2      /* a newer seq under the pinned key: the ark key replaced */
#define ARKP_E_ARG    (-1)
#define ARKP_E_FORM   (-2)   /* magic or version */
#define ARKP_E_NODE   (-3)   /* the body names another node than the name */
#define ARKP_E_SIG    (-4)   /* the signature does not verify */
#define ARKP_E_OTHER  (-5)   /* a valid record under another key than the pinned one */
#define ARKP_E_FULL   (-6)   /* no room for a new node */

typedef struct {
    uint32_t node, seq;
    uint8_t  ed_pub[32];
    uint8_t  ark_pub[32];
} arkp_pin;

typedef struct {
    arkp_pin p[ARKP_PIN_MAX];
    int      n;
} arkp_pins;

/* the signed body only (the first ARKP_BODY_LEN bytes of the record), for a
 * caller that signs with a key it does not hand out (the product: sign.h's
 * sign_artifact over these bytes into out + ARKP_BODY_LEN). ARKP_BODY_LEN or
 * ARKP_E_ARG */
int arkp_body(uint8_t out[ARKP_BODY_LEN], uint32_t node, uint32_t seq,
              const uint8_t ark_pub[32], const uint8_t ed_pub[32]);
/* the record of `node` at `seq`; ed_sk is the node's Ed25519 secret key
 * (seed || public, ed25519.h). ARKP_REC_LEN bytes, or ARKP_E_ARG */
int arkp_make(uint8_t out[ARKP_REC_LEN], uint32_t node, uint32_t seq,
              const uint8_t ark_pub[32], const uint8_t ed_sk[64]);
/* the record given as node name_node's, into the table: ARKP_NEW / NEWER /
 * STALE, or an error and the table unchanged */
int arkp_accept(arkp_pins *t, uint32_t name_node, const uint8_t rec[ARKP_REC_LEN]);
/* the ark key believed for the node, or NULL */
const uint8_t *arkp_ark_pub(const arkp_pins *t, uint32_t node);
/* the person forgets the node's pin: 1 if there was one */
int arkp_forget(arkp_pins *t, uint32_t node);

/* the names the person gives to devices ("Mom's phone"). A name belongs to the
 * device's Ed25519 key, not to its number: another device under the same number
 * must not inherit it, since the person picks by name who keeps their shares.
 * 1..ARKP_NAME_MAX bytes of UTF-8, no control characters, no line or paragraph
 * separators, no direction marks (they would redraw the number next to the name),
 * no invisible U+200B or U+FEFF, not only blanks. Never sent to anyone. */
#define ARKP_NAME_MAX 48
typedef struct { uint8_t ed_pub[32]; uint8_t len; char s[ARKP_NAME_MAX]; } arkp_name;
typedef struct { arkp_name e[ARKP_PIN_MAX]; int n; } arkp_names;
/* 0; len 0 takes the name away; ARKP_E_ARG (not a name) or ARKP_E_FULL, and the
 * table unchanged */
int arkp_name_set(arkp_names *t, const uint8_t ed_pub[32], const char *s, int len);
const arkp_name *arkp_name_get(const arkp_names *t, const uint8_t ed_pub[32]);

#endif
