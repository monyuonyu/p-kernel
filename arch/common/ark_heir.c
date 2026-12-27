/* ark_heir.c - see ark_heir.h (ark-handover.md §2, H2-H4).
 * Falsifiers (tests/host/run_ark_heir.sh nc, §5's six builds):
 *   -DARKH_NC_NO_WAIT         poll releases without waiting W
 *   -DARKH_NC_NO_NEWER        poll never drops for a newer version
 *   -DARKH_NC_NO_KEY          offer takes any key
 *   -DARKH_NC_BY_TIME         newness by arrival time: any version seen after
 *                             the offer arrived drops it (a resend too)
 *   -DARKH_NC_OFFER_VER       offer checks the key in the list it carries
 *   -DARKH_NC_HEIR_NOT_NEWER  a newer self/heir is not a sign of life
 * and two for the re-offer (audit-286):
 *   -DARKH_NC_REOFFER_LOCK    a new offer after a drop is a "resend" (locked out)
 *   -DARKH_NC_RESEND_RESETS   every resend restarts the wait */
#include "ark_heir.h"
#include <string.h>

#ifdef ARKH_NC_BY_TIME
static uint64_t g_last_seen_t;     /* the falsifier's "newest" = latest arrival */
#endif

void arkh_init(arkh_custody_t *c)
{
    if (c) memset(c, 0, sizeof *c);
#ifdef ARKH_NC_BY_TIME
    g_last_seen_t = 0;
#endif
}

static int __attribute__((unused)) key_in(const uint8_t (*list)[ARKH_KEY_LEN], int n, const uint8_t *key)
{
    for (int i = 0; i < n; i++)
        if (memcmp(list[i], key, ARKH_KEY_LEN) == 0) return 1;
    return 0;
}

static arkh_offer_t *find_offer(arkh_custody_t *c, const uint8_t *key)
{
    for (int i = 0; i < ARKH_OFFERS_MAX; i++)
        if (c->offers[i].used && memcmp(c->offers[i].key, key, ARKH_KEY_LEN) == 0)
            return &c->offers[i];
    return NULL;
}

#define ARKH_GONE 0xFFFFFFFFu             /* rec_at/heir_at of a dropped offer */

/* did the owner show a newer version since o arrived (§2, by numbers) */
static int newer_since(const arkh_custody_t *c, const arkh_offer_t *o)
{
    int newer = 0;
    (void)c; (void)o;
#ifndef ARKH_NC_NO_NEWER
    if (c->max_rec > o->rec_at) newer = 1;
#ifndef ARKH_NC_HEIR_NOT_NEWER
    if (c->max_heir > o->heir_at) newer = 1;
#endif
#endif
#ifdef ARKH_NC_BY_TIME
    newer = g_last_seen_t > o->t_recv;
#endif
    return newer;
}
/* dropped already (marked by a poll), or would be at the next poll */
static int offer_gone(const arkh_custody_t *c, const arkh_offer_t *o)
{
    return o->rec_at == ARKH_GONE || newer_since(c, o);
}

int arkh_see_heir(arkh_custody_t *c, uint32_t ver, const uint8_t (*heirs)[ARKH_KEY_LEN],
                  int n, uint64_t wait_s, uint64_t now)
{
    /* 4c-5: n = 0 is `ark heir clear` (every offer refused from here on) */
    if (!c || !heirs || n < 0 || n > ARKH_HEIRS_MAX || wait_s < ARKH_W_MIN) return ARKH_E_ARG;
#ifdef ARKH_NC_BY_TIME
    g_last_seen_t = now;
#else
    (void)now;
#endif
    if (ver <= c->max_heir) return ARKH_OLD;
    c->max_heir = ver;
    memcpy(c->heirs, heirs, (size_t)n * ARKH_KEY_LEN);
    c->n_heirs = n;
    c->wait_s = wait_s;
    return ARKH_NEWER;
}

int arkh_see_rec(arkh_custody_t *c, uint32_t ver, uint64_t now)
{
    if (!c) return ARKH_E_ARG;
#ifdef ARKH_NC_BY_TIME
    g_last_seen_t = now;
#else
    (void)now;
#endif
    if (ver <= c->max_rec) return ARKH_OLD;
    c->max_rec = ver;
    return ARKH_NEWER;
}

int arkh_offer(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint32_t points_ver,
               const uint8_t (*claimed)[ARKH_KEY_LEN], int n_claimed, uint64_t now)
{
    if (!c || !key) return ARKH_E_ARG;
    (void)points_ver;                     /* never trusted: the latest self/heir decides */
#if defined(ARKH_NC_OFFER_VER)
    if (!claimed || !key_in(claimed, n_claimed, key)) return ARKH_DROP;
#elif defined(ARKH_NC_NO_KEY)
    (void)claimed; (void)n_claimed;
#else
    (void)claimed; (void)n_claimed;
    if (!key_in((const uint8_t (*)[ARKH_KEY_LEN])c->heirs, c->n_heirs, key)) return ARKH_DROP;
#endif
    if (c->wait_s < ARKH_W_MIN) return ARKH_DROP;  /* no self/heir known yet */
    arkh_offer_t *o = find_offer(c, key);
#if defined(ARKH_NC_REOFFER_LOCK)
    (void)offer_gone;
    if (o) return ARKH_KEPT;              /* falsifier: dbbb0a1b's lock-out */
#elif defined(ARKH_NC_RESEND_RESETS)
    (void)offer_gone;                     /* falsifier: every resend restarts the clock */
#else
    if (o && !offer_gone(c, o)) return ARKH_KEPT;  /* a resend: the first arrival's clock counts */
#endif
    /* a dropped offer is gone (§2): this one is new and waits W from now, in the
     * same row (audit-286: the old row's marker locked the heir out for good) */
    if (!o)
        for (int i = 0; i < ARKH_OFFERS_MAX; i++)
            if (!c->offers[i].used) { o = &c->offers[i]; break; }
    /* all rows taken: one of a key that is no longer an heir (its offer is refused above).
     * There is one: fewer heirs (ARKH_HEIRS_MAX) than rows, and this key has no row */
    if (!o)
        for (int i = 0; i < ARKH_OFFERS_MAX; i++)
            if (!key_in((const uint8_t (*)[ARKH_KEY_LEN])c->heirs, c->n_heirs, c->offers[i].key)) { o = &c->offers[i]; break; }
    if (!o) return ARKH_DROP;
    memcpy(o->key, key, ARKH_KEY_LEN);
    o->t_recv = now;
    o->rec_at = c->max_rec;
    o->heir_at = c->max_heir;
    o->used = 1;
    return ARKH_KEPT;
}

int arkh_poll(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint64_t now)
{
    if (!c || !key) return ARKH_E_ARG;
    arkh_offer_t *o = find_offer(c, key);
    if (!o) return ARKH_NONE;
    if (newer_since(c, o)) {
        o->rec_at = ARKH_GONE;          /* dropped: the row stays as a marker until a new offer */
        o->heir_at = ARKH_GONE;
        return ARKH_DROPPED;
    }
    if (o->rec_at == ARKH_GONE) return ARKH_DROPPED;
#ifndef ARKH_NC_NO_WAIT
    if (now < o->t_recv || now - o->t_recv < c->wait_s) return ARKH_WAIT;
#else
    (void)now;
#endif
    return ARKH_RELEASE;
}

/* K2: see ark_heir.h. -DARKH_NC_ALIVE_KEEPS: the offers stay (run_ark_move.sh nc) */
int arkh_alive(arkh_custody_t *c)
{
    int n = 0;
    if (!c) return 0;
#ifndef ARKH_NC_ALIVE_KEEPS
    for (int i = 0; i < ARKH_OFFERS_MAX; i++) {
        arkh_offer_t *o = &c->offers[i];
        if (!o->used) continue;
        if (!offer_gone(c, o)) n++;
        o->rec_at = ARKH_GONE;
        o->heir_at = ARKH_GONE;
    }
#endif
    return n;
}
