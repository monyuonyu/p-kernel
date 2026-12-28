#!/usr/bin/env python3
# pfs_liar.py <a scratch copy of the tree>: the liar's kernel for `run_recovery_numbers.sh liar`
# (audit-339). Only ever a copy: nothing of this is in the product. Each place it changes must be
# there exactly once, or it stops (the code moved: look again). It is a peer like the others and
# holds the group key. With LIAR_LIST=1 in its environment, 50 times a second, to every node from
# number 5 on (the empty ones) and in the name of each of the others: "my list is empty, that was
# all", the answer to the first question of a boot list. It can not know the question's number: it
# guesses. It does not give its own list. Unset = the plain kernel.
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
ed("pfs_repl.c",
   ("#define PFSR_POLL_MS 50\n", "#define PFSR_POLL_MS 10\n"),
   ("/* --- the starting node's side --- */", r"""extern volatile UW liar_src;
extern char *getenv(const char *);
static void liar_tick(void)
{
    static PFSR_LIST_PKT p;
    static UW t, said, next;
    if (!getenv("LIAR_LIST") || (t++ & 1)) return;
    for (UW to = 5; to <= 8; to++) {
        if (dnode_state((pk_node_t)to) != DNODE_ALIVE) continue;
        for (UW s = 0; s <= 8; s++) {
            if (s == to) continue;
            pr_memset(&p, 0, (UW)sizeof p);
            p.magic = PFSR_LIST_MAGIC; p.last = 1; p.src_node = (pk_node8_t)s;
            p.nonce = said * 2654435761u;
            PK_NOSW_ENTER();
            liar_src = s; pmesh_send((pk_node_t)to, PFSR_PORT, (const UB *)&p, PFSR_LIST_HEAD); liar_src = 0xFFu;
            PK_NOSW_LEAVE();
            said++;
        }
    }
    if (said && said >= next) { next = said + 200; pr_puts("[liar] said "); pr_putdec(said); pr_puts("\r\n"); }
}

/* --- the starting node's side --- */"""),
   ("        ls_serve();\n        bl_tick(", "        liar_tick();\n        if (!getenv(\"LIAR_LIST\")) ls_serve();\n        bl_tick("))
print("liar in", T)
