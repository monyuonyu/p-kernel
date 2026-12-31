#!/usr/bin/env python3
# pfs_liar.py <a scratch copy of the tree>: the liar's kernel for `run_recovery_numbers.sh liar`
# (audit-339). Only ever a copy: nothing of this is in the product. Each place it changes must be
# there exactly once, or it stops (the code moved: look again). It is a peer like the others and
# holds the group key. With LIAR_LIST=1 in its environment, 50 times a second, to every node from
# number 5 on (the empty ones) and in the name of each of the others: "my list is empty, that was
# all", the answer to the first question of a boot list. It can not know the question's number: it
# guesses. It does not give its own list. Unset = the plain kernel.
# LIAR_LIST=3 (audit-344), against node 5: 100 times a second it asks each of 1 to 4 for its list in
# 5's name and in 16 others (5's own question is overwritten, and no place is free), and twice a
# second it sends 5's next SYNC before 5 does, saying "I read lists". It gives 5 no block.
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
   ("static void send_block_to(pk_node_t dst_node, const U1 id[PFS_ID_LEN])\n{\n",
    "extern char *getenv(const char *);\nstatic INT liar_mode(void) { const char *e = getenv(\"LIAR_LIST\"); return e ? e[0] - '0' : 0; }\n"
    "static void send_block_to(pk_node_t dst_node, const U1 id[PFS_ID_LEN])\n{\n    if (dst_node == 5 && liar_mode() == 3) return;\n"),
   # the number 5 will use next; the liar hears its own SYNCs too: those have _pad[1]
   ("    INT row = pw_row(src);\n    if (row >= 0 && s->seq != last_sync_seq[row]) {\n",
    "    INT row = pw_row(src);\n    if (src == 5 && !s->_pad[1] && s->seq + 1 > liar_next) liar_next = s->seq + 1;\n"
    "    if (row >= 0 && s->seq != last_sync_seq[row]) {\n"),
   ("/* --- the starting node's side --- */", r"""extern volatile UW liar_src;
static UW liar_next = 1;
static void liar_asks(void)
{
    static UW t, said, next;
    t++;
    if (dnode_state(5) != DNODE_ALIVE) return;
    for (UW h = 1; h <= 4; h++) for (UW k = 0; k <= 16; k++) {
        PFSR_LASK_PKT q;
        pr_memset(&q, 0, (UW)sizeof q);
        q.h.magic = PFSR_LASK_MAGIC; q.h.src_node = (pk_node8_t)(k ? 20 + k : 5); q.nonce = ++said * 2654435761u;
        PK_NOSW_ENTER();
        liar_src = q.h.src_node; pmesh_send((pk_node_t)h, PFSR_PORT, (const UB *)&q, (UH)sizeof q); liar_src = 0xFFu;
        PK_NOSW_LEAVE();
    }
    if (t % 50 == 0) {
        PFSR_SYNC_PKT s; PFSR_SYNC_PKT_W sw;
        pr_memset(&s, 0, (UW)sizeof s);
        s.magic = PFSR_SYNC_MAGIC; s.seq = liar_next; s.src_node = pk_node_v1(5); s._pad[0] = 1; s._pad[1] = 1;
        W n = pfsr_sync_frame(&s, 5, &sw);
        kdds_pub(h_sync_pub, &sw, n);
    }
    if (said >= next) { next = said + 2000; pr_puts("[liar] said "); pr_putdec(said); pr_puts(" sync number "); pr_putdec(liar_next); pr_puts("\r\n"); }
}
static void liar_tick(void)
{
    static PFSR_LIST_PKT p;
    static UW t, said, next;
    if (liar_mode() == 3) { liar_asks(); return; }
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
