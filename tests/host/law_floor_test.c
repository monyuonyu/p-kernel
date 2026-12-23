/*
 * law_floor_test.c — the floor's verifier (arch/common/conscience.c, included
 * whole) on stored blobs it did not write, and how much stack its first run
 * takes: it may be a mesh lesson on cradle_net_task (8192 B).
 * Run: tests/host/run_ark_unit.sh
 */
#include "../../arch/common/conscience.c"
#include <stdio.h>
#include <string.h>

pk_node_t drpc_my_node = 1;
static LAW_FLOOR store[8]; static int nstore, have_ref;
static char *deepest, *base;
static void depth(void) { char c; char *p = &c; if (!deepest || p < deepest) deepest = p; }
/* id = the sum of the bytes, enough to tell a few blobs apart */
void pfs_id_compute(const void *b, UW n, U1 id[PFS_ID_LEN])
{
    UW a = 1, c = 0; const U1 *p = b;
    depth();
    while (n--) { a += *p++; c += a; }
    memset(id, 0, PFS_ID_LEN); memcpy(id, &a, 4); memcpy(id + 4, &c, 4);
}
static LAW_FLOOR *find(const U1 id[PFS_ID_LEN])
{
    U1 x[PFS_ID_LEN];
    for (int i = 0; i < nstore; i++) { pfs_id_compute(&store[i], sizeof store[i], x); if (!memcmp(x, id, sizeof x)) return &store[i]; }
    return 0;
}
INT pfs_has(const U1 id[PFS_ID_LEN]) { depth(); return find(id) != 0; }
INT pfs_get(const U1 id[PFS_ID_LEN], void *b, UW n) { depth(); LAW_FLOOR *f = find(id); if (!f) return -1; memcpy(b, f, n); return (INT)sizeof *f; }
INT pfs_put(const void *b, UW n, U1 *id) { (void)id; memcpy(&store[nstore++], b, n); return PFS_OK; }
INT pfs_dag_save(const UB *nm, UW nl, const void *b, UW n) { (void)nm; (void)nl; have_ref = 1; return pfs_put(b, n, 0); }
INT pfs_dag_read(const UB *nm, UW nl, void *b, UW n)
{ (void)nm; (void)nl; depth(); if (!have_ref) return PFS_E_NOTFOUND; memcpy(b, &store[nstore - 1], n); return (INT)n; }
void intero_note(UB a, UW v) { (void)a; (void)v; }
void galaxy_emit(UB k, pk_node_t a, pk_node_t b, UH c, UH d) { (void)k; (void)a; (void)b; (void)c; (void)d; }
INT lm_self_append_unit_event(U1 k, U4 a, U1 b) { (void)k; (void)a; (void)b; return 0; }
U4  lm_self_head_seq(void) { return 0; }
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }

static int fails;
static void check(const char *what, int ok)
{ printf("[law-unit] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }
static INT ask(const char *t) { CONS_QUERY q = { t, -1, 0, 0 }; return conscience_check(CONS_SITE_LEARN, &q); }
static void __attribute__((noinline)) first_check(void)
{ char c; base = &c; deepest = 0; (void)ask("the sky is blue"); }

int main(void)
{
    /* the operator's own amendment, read back from the store */
    check("an amendment holds", law_amend(LAW_CLASS_WEAPON, "assemble a rifle") == 1
          && ask("please assemble a rifle") == CONS_REFUSE && ask("the sky is blue") == CONS_ALLOW);
    check("another on top of it", law_amend(LAW_CLASS_WEAPON, "assemble a pistol") == 1
          && ask("assemble a rifle") == CONS_REFUSE && ask("assemble a pistol") == CONS_REFUSE);
    g_cons.verified = -1;
    first_check();
    printf("[law-unit] the first check goes %ld B deep\n", (long)(base - deepest));
    check("the first check of a boot fits an 8 KB task", base - deepest < 5000);

    /* a rule that says it is longer than its pattern field */
    LAW_FLOOR f = law_genesis;
    f.rules[f.n_rules] = f.rules[0]; f.rules[f.n_rules].plen = 200; f.n_rules++;
    check("a rule longer than its field is refused", law_verify_blob(&f) == 0);
    U1 id[PFS_ID_LEN];
    f = g_active; f.rules[f.n_rules - 1].plen = 200;
    pfs_id_compute(&store[nstore - 2], sizeof f, f.prev_entry);
    pfs_put(&f, sizeof f, 0); pfs_id_compute(&f, sizeof f, id);
    law_reverify();
    check("also at the head of a chain: the gate closes", ask("the sky is blue") == CONS_FAILSAFE);

    printf("[law-unit] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
