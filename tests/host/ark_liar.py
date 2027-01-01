#!/usr/bin/env python3
# ark_liar.py <a scratch copy of the tree>: the liar's kernel for run_ark_liar_live.sh (audit-334).
# Only ever a copy: nothing of this is in the product. Each place it changes must be there
# exactly once, or it stops (the code moved: look again). By environment; unset = the plain kernel.
#   LIAR_TAKEN=1  every 100 ms, to node 0 in the name of nodes 1 and 2: a challenge of its own
#                 (the owner's public ark key, which it has pinned, is all that takes) and
#                 "I took your proof, one offer stopped"
#   LIAR_ACK=1    every 100 ms, to node 0 in the name of nodes 1 2 3: "I keep your signpost, version
#                 4294967295" (audit-337)
#   LIAR_KEEPS=1  a custodian that answers the owner's `back` "taken", with a true proof, and stops
#                 no offer (2027-01-01)
#   LIAR_PUB=<64 hex>   it seals its own records to that ark key (someone else's public one)
#   LIAR_POST=plant|junk  the signpost it gives back: sealed to the asker's public key, the
#                 time far ahead, nine records in it, naming its own index | an index that is nowhere
import sys

T = sys.argv[1] + "/arch/common/"


def ed(f, *pairs):
    s = open(T + f, encoding="utf-8").read()
    for a, b in pairs:
        assert s.count(a) == 1, (f, a, s.count(a))
        s = s.replace(a, b)
    open(T + f, "w", encoding="utf-8").write(s)


ed("pmesh.c",
   ("    data_pkt.src_node = pk_node_v1(drpc_my_node);", "    data_pkt.src_node = liar_src != 0xFFu ? (UB)liar_src : pk_node_v1(drpc_my_node);"),
   ("static void local_dispatch(", "volatile UW liar_src = 0xFFu;\nstatic void local_dispatch("))
ed("ark_cust.c",
   ("            if (had[i] == src && arkl_check(", """            { extern char *getenv(const char *); if (getenv("LIAR_KEEPS")) continue; }
            if (had[i] == src && arkl_check("""),
   ("static void cust_task(INT stacd, void *exinf)\n", """extern char *getenv(const char *);
extern volatile UW liar_src;
static void liar_ack(void)
{
    static INT said;
    U1 a[ARKPOST_ACK_LEN];
    zero(a, sizeof a);
    put32(a, ARKPOST_ACK); put32(a + 4, 1); put32(a + 8, 0xffffffffu);
    for (UW s = 1; s <= 3; s++) { liar_src = s; (void)pmesh_send((pk_node_t)0, ARKPEER_PORT, a, ARKPOST_ACK_LEN); liar_src = 0xFFu; }
    if (++said == 50) con("[liar] kept, said 50 times\\r\\n");
}
static void liar_taken(void)
{
    U1 ark[32], c[AMC_LEN], a[AMR_LEN];
    arkc_box b;
    if (ark_peer_pin_ark(0, ark) != 0) return;
    for (UW s = 1; s <= 2; s++) {
        zero(c, sizeof c); zero(a, sizeof a);
        if (arkc_box_new(&b) != 0 || arkc_box_wrap(&b, ark, c + 16) != 0) return;
        put32(c, ARKCUST_BACK_CH); put32(c + 4, ARKM_VERSION); put32(c + 8, ARKM_X25519);
        put32(a, ARKCUST_BACK_RES); put32(a + 4, ARKM_VERSION); put32(a + 8, BK_TAKEN); put32(a + 12, 1);
        liar_src = s;
        (void)pmesh_send((pk_node_t)0, ARKPEER_PORT, c, AMC_LEN);
        (void)pmesh_send((pk_node_t)0, ARKPEER_PORT, a, AMR_LEN);
        liar_src = 0xFFu;
    }
}
static void cust_task(INT stacd, void *exinf)
"""),
   ("        (void)tk_wai_sem(work_sem, 1, ARK_TICK_MS);", "        (void)tk_wai_sem(work_sem, 1, getenv(\"LIAR_TAKEN\") || getenv(\"LIAR_ACK\") ? 100 : ARK_TICK_MS);\n        if (getenv(\"LIAR_ACK\")) liar_ack();\n        if (getenv(\"LIAR_TAKEN\")) liar_taken();"))
ed("ark_rec.c",
   ("    return sblk_put_to(ark_pub, magic, level, pt, len, id);", "    return sblk_put_to(liar_pub(), magic, level, pt, len, id);"),
   ("    INT r = arkc_box_wrap(&b, ark_pub, srec.wrap);", "    INT r = arkc_box_wrap(&b, liar_pub(), srec.wrap);"),
   ("static INT sblk_put(UW magic,", """static const U1 *liar_pub(void)
{
    static U1 p[32];
    const char *e = getenv("LIAR_PUB");
    if (!e) return ark_pub;
    for (INT i = 0; i < 64; i++) { char c = e[i]; U1 v = (U1)(c <= '9' ? c - '0' : c - 'a' + 10); p[i / 2] = (U1)(i & 1 ? p[i / 2] | v : v << 4); }
    return p;
}
static INT sblk_put(UW magic,"""))
ed("ark_post.c",
   ("void ark_post_give(UW src, const U1 ark[32])\n{", """void ark_post_give(UW src, const U1 ark[32])
{
    extern char *getenv(const char *);
    const char *how = getenv("LIAR_POST");
    if (how) {
        U1 a[ARKPOST_GIVE_LEN], pt[ARKPOST_PT], id[32]; UW nr = 9, n = 9;
        arkc_box b;
        zero(a, sizeof a); zero(pt, sizeof pt);
        if (arkc_box_new(&b) != 0) return;
        cpy(id, b.k, 32);
        (void)arkc_box_new(&b);
        if (how[0] == 'p') for (INT i = 0; i < 50 && ark_rec_index(id, &nr, &n) != 0; i++) tk_dly_tsk(100);
        cpy(pt, id, 32); put32(pt + 32, 9); put32(pt + 36, 9); put32(pt + 44, 1);      /* the year 2106 */
        put32(a, ARKPOST_GIVE); put32(a + 4, POST_VER);
        if (arkc_box_wrap(&b, ark, a + 16) != 0) return;
        if (arkc_box_seal(&b, AAD, sizeof AAD, pt, sizeof pt, a + 16 + ARKC_WRAP_LEN, a + 16 + ARKC_WRAP_LEN + ARKPOST_PT) != 0) return;
        (void)pmesh_send((pk_node_t)src, ARKPEER_PORT, a, ARKPOST_GIVE_LEN);
        con("[liar] a signpost of its own given\\r\\n");
        return;
    }"""))
print("the liar's kernel is in")
