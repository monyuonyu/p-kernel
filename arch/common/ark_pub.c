/* ark_pub.c - 4a of 30-module/ark-handover.md §8: the signed record
 * a node hands over and the reader's pin table (see ark_pub.h).
 *
 * Record (little endian): magic u32 | version u32 | node u32 | seq u32 |
 * ark public key [32] | Ed25519 public key [32] | Ed25519 signature [64] over
 * the first ARKP_BODY_LEN bytes. The reader checks, in this order: the form,
 * the node against the name, the signature under the record's own Ed25519 key,
 * then the pin (so a bit flipped in the Ed25519 key is E_SIG, not E_OTHER).
 * Falsifiers: -DARKP_NC_NOSIG, -DARKP_NC_NOPIN, -DARKP_NC_NONODE. */
#include <string.h>
#include "ark_pub.h"
#include "ed25519.h"

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int arkp_body(uint8_t out[ARKP_BODY_LEN], uint32_t node, uint32_t seq,
              const uint8_t ark_pub[32], const uint8_t ed_pub[32])
{
    if (!out || !ark_pub || !ed_pub) return ARKP_E_ARG;
    put32(out, ARKP_MAGIC);
    put32(out + 4, ARKP_VERSION);
    put32(out + 8, node);
    put32(out + 12, seq);
    memcpy(out + 16, ark_pub, 32);
    memcpy(out + 48, ed_pub, 32);
    return ARKP_BODY_LEN;
}

int arkp_make(uint8_t out[ARKP_REC_LEN], uint32_t node, uint32_t seq,
              const uint8_t ark_pub[32], const uint8_t ed_sk[64])
{
    if (!out || !ark_pub || !ed_sk) return ARKP_E_ARG;
    arkp_body(out, node, seq, ark_pub, ed_sk + 32);   /* sk = seed || public */
    if (!ed25519_sign(out + ARKP_BODY_LEN, out, ARKP_BODY_LEN, ed_sk)) return ARKP_E_ARG;
    return ARKP_REC_LEN;
}

static arkp_pin *find(arkp_pins *t, uint32_t node)
{
    for (int i = 0; i < t->n; i++) if (t->p[i].node == node) return &t->p[i];
    return NULL;
}

int arkp_accept(arkp_pins *t, uint32_t name_node, const uint8_t rec[ARKP_REC_LEN])
{
    if (!t || !rec || t->n < 0 || t->n > ARKP_PIN_MAX) return ARKP_E_ARG;
    if (get32(rec) != ARKP_MAGIC || get32(rec + 4) != ARKP_VERSION) return ARKP_E_FORM;
#ifndef ARKP_NC_NONODE
    if (get32(rec + 8) != name_node) return ARKP_E_NODE;
#endif
    const uint8_t *ed = rec + 48;
#ifndef ARKP_NC_NOSIG
    if (!ed25519_verify(rec + ARKP_BODY_LEN, rec, ARKP_BODY_LEN, ed)) return ARKP_E_SIG;
#endif
    uint32_t seq = get32(rec + 12);
    arkp_pin *p = find(t, name_node);
    if (p) {
        if (memcmp(p->ed_pub, ed, 32) != 0) {
#ifndef ARKP_NC_NOPIN
            return ARKP_E_OTHER;
#else
            memcpy(p->ed_pub, ed, 32);
            memcpy(p->ark_pub, rec + 16, 32);
            p->seq = seq;
            return ARKP_NEW;
#endif
        }
        if (seq <= p->seq) return ARKP_STALE;
        memcpy(p->ark_pub, rec + 16, 32);
        p->seq = seq;
        return ARKP_NEWER;
    }
    if (t->n >= ARKP_PIN_MAX) return ARKP_E_FULL;
    p = &t->p[t->n++];
    p->node = name_node;
    p->seq = seq;
    memcpy(p->ed_pub, ed, 32);
    memcpy(p->ark_pub, rec + 16, 32);
    return ARKP_NEW;
}

const uint8_t *arkp_ark_pub(const arkp_pins *t, uint32_t node)
{
    if (!t || t->n < 0 || t->n > ARKP_PIN_MAX) return NULL;
    for (int i = 0; i < t->n; i++) if (t->p[i].node == node) return t->p[i].ark_pub;
    return NULL;
}

int arkp_forget(arkp_pins *t, uint32_t node)
{
    if (!t || t->n < 0 || t->n > ARKP_PIN_MAX) return 0;
    for (int i = 0; i < t->n; i++)
        if (t->p[i].node == node) {
            t->p[i] = t->p[t->n - 1];
            memset(&t->p[t->n - 1], 0, sizeof t->p[0]);
            t->n--;
            return 1;
        }
    return 0;
}
