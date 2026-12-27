#!/usr/bin/env python3
# ark_liar.py <a scratch copy of the tree>: the liar's kernel for run_ark_liar_live.sh (audit-334).
# Only ever a copy: nothing of this is in the product. Each place it changes must be there
# exactly once, or it stops (the code moved: look again). By environment; unset = the plain kernel.
#   LIAR_TAKEN=1  every 100 ms, to node 0 in the name of nodes 1 and 2: a challenge of its own
#                 (the owner's public ark key, which it has pinned, is all that takes) and
#                 "I took your proof, one offer stopped"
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
   ("static void cust_task(INT stacd, void *exinf)\n", """extern char *getenv(const char *);
extern volatile UW liar_src;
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
   ("        (void)tk_wai_sem(work_sem, 1, ARK_TICK_MS);", "        (void)tk_wai_sem(work_sem, 1, getenv(\"LIAR_TAKEN\") ? 100 : ARK_TICK_MS);\n        if (getenv(\"LIAR_TAKEN\")) liar_taken();"))
print("the liar's kernel is in")
