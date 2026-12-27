/* tests/host/ark_post_test.c - K1 (research/ark-keys-recovery.md) with a liar in the fleet
 * (audit-337): the real ark_post.c and ark_cust.c on the bench of ark_back_test.c (its stubs,
 * its people, a process a stage). Node 0 is the owner, 1 and 3 its pinned peers.
 *   [ack]     "I keep it" in node 1's name: bare, node 3's own proven one, node 1's own with
 *             another version in it, and node 1's from before the owner's restart: the next
 *             signpost goes to node 1 all the same; its own answer ends the sending
 *   [resend]  a peer that never proves it: asked again at once and often, then once an hour
 *   [clock]   the clock 40 days ahead for one look, then right: sent again within the hour
 *   [devs]    nine versions of one device, and another device's one record: both are named
 *   [took]    a device just back has pinned nobody and can send no token: the one its old device
 *             left with node 1 proves the answer; where none was left it does not (the control)
 * Falsifiers (run_ark_post.sh nc): see there. Output "SUMMARY: <n> FAIL". */
#define main ark_back_main
#define ark_rec_index no_index
#include "ark_back_test.c"
#undef main
#undef ark_rec_index

static UW ix_n, ix_rec;
INT ark_rec_index(U1 id[32], UW *nrec, UW *n)
{
    if (!ix_n) return -1;
    memset(id, 0x5a, 32); id[0] = (U1)ix_n; id[1] = me.edp[0];
    *nrec = ix_rec; *n = ix_n; return 0;
}
static msg_t wire[256];
static int look(UW to)                         /* one look of the owner's task: signposts sent to `to` */
{
    int k = 0;
    nout = 0; ark_post_tick();
    for (int i = 0; i < nout; i++) k += out[i].to == to && get32(out[i].b) == ARKPOST_PUT;
    return k;
}
static int version(UW n) { ix_n = ix_rec = n; clock_off += 6; ark_post_wrote(); return look(1); }
/* what the last look sent to node `to`, taken there by w; its "I keep it" into a */
static int taken_by(UW to, const who *w, U1 a[ARKPOST_ACK_LEN])
{
    int n = nout, got_ = 0;
    memcpy(wire, out, sizeof wire);
    be(to, w); nout = 0;
    for (int i = 0; i < n; i++) if (wire[i].to == to) {
        UW mg = get32(wire[i].b);
        if (mg == ARKCUST_TOKEN) handle_token(0, wire[i].b);
        else if (mg == ARKPOST_PUT) ark_post_msg(0, wire[i].b, 0);
    }
    for (int i = 0; i < nout; i++) if (get32(out[i].b) == ARKPOST_ACK && out[i].len == ARKPOST_ACK_LEN) { memcpy(a, out[i].b, ARKPOST_ACK_LEN); got_ = 1; }
    be(0, &A);
    return got_;
}
static void owner_here(void) { pin(0, &A); pin(1, &BB); pin(3, &DD); alive_to = 3; be(0, &A); }

static void s_before(void)                     /* the run before the restart: node 1's answer kept aside */
{
    U1 a[ARKPOST_ACK_LEN];
    owner_here(); (void)version(1);
    if (!taken_by(1, &BB, a)) exit(9);
    ark_post_msg(1, a, 0);
    pfs_dur_write("kept.ack", a, sizeof a);
}
static void s_ack(void)
{
    char t[220]; U1 a[ARKPOST_ACK_LEN], b[ARKPOST_ACK_LEN];
    int bad = 0;
    owner_here();
    int sent = version(1);
    (void)pfs_dur_read("kept.ack", a, sizeof a);             /* node 1 has lost its disk since */
    ark_post_msg(1, a, 0); clock_off += 4000; bad |= (look(1) == 0) << 4;
    memset(a, 0, sizeof a); put32(a, ARKPOST_ACK); put32(a + 4, 1); put32(a + 8, 0xffffffffu);
    ark_post_msg(1, a, 0); bad |= (version(2) == 0) << 1;
    int d = taken_by(3, &DD, a);
    ark_post_msg(1, a, 0); clock_off += 4000; bad |= (look(1) == 0) << 2;
    int h = taken_by(1, &BB, b);
    memcpy(a, b, sizeof a); put32(a + 8, 0xffffffffu);
    ark_post_msg(1, a, 0); bad |= (version(3) == 0) << 3;
    /* honest: from here on nothing more of this version */
    h = h && taken_by(1, &BB, b);
    ark_post_msg(1, b, 0);
    int more = 0; for (int i = 0; i < 50; i++) { clock_off += 4000; more += look(1); }
    int next = version(4);
    snprintf(t, sizeof t, "believed (bits: 1 bare, 2 node 3's, 3 another version, 4 from before the restart)=%x; after its own: %d more, the next version %d", bad, more, next);
    check("ack", sent == 1 && d && h && !bad && more == 0 && next == 1, t);
}
static void s_resend(void)
{
    char t[160]; int first = 0, day = 0;
    owner_here(); (void)version(1);
    /* a look costs a sealing if it sends: far past the bound is enough */
    for (int i = 0; i < 180 && first < 40; i++) { clock_off += 20; first += look(1); }
    for (int i = 0; i < 144 && first < 40; i++) { clock_off += 600; day += look(1); }
    snprintf(t, sizeof t, "no proof ever comes: sent again %d times in the first hour, %d in the next day", first, day);
    check("resend", first >= 6 && first <= 12 && day >= 20 && day <= 26, t);
}
static void s_clock(void)
{
    char t[120]; int k = 0;
    owner_here(); ix_n = ix_rec = 1; clock_off += 40L * 86400L;
    int s = look(1); clock_off -= 40L * 86400L;
    for (int i = 0; i < 60 && !k; i++) { clock_off += 60; k += look(1); }
    snprintf(t, sizeof t, "sent with the clock 40 days ahead: %d, in the hour after it was put right: %d", s, k);
    check("clock", s == 1 && k >= 1, t);
}
static void hand(const who *w, UW nrec, UW n)  /* a signpost the device w made, given back to A2 */
{
    static U1 g[ARKPOST_GIVE_LEN]; int ok = 0;
    be(0, w); ix_rec = nrec; ix_n = n; clock_off += 6; ark_post_wrote(); (void)look(1);
    for (int i = 0; i < nout && !ok; i++) if (get32(out[i].b) == ARKPOST_PUT) {
        memset(g, 0, 16); put32(g, ARKPOST_GIVE); put32(g + 4, 1); memcpy(g + 16, out[i].b + 16, ARKPOST_BLOB); ok = 1;
    }
    be(0, &A2);
    if (!ok) { printf("  FAIL  [bench] no signpost\n"); exit(2); }
    ark_post_msg(1, g, 1);
}
static void s_devs(void)
{
    char t[160]; U1 id[32]; UW nr, best = 0; int c = 0, other = 0;
    owner_here();
    who O; mk(&O, 1, 3); hand(&O, 1, 11);                                        /* another device of the owner, one record */
    for (UW v = 2; v <= 10; v++) hand(&A, v, v);             /* as nine peers last saw the old one */
    hand(&A, 5, 5);                                          /* and an old one once more */
    for (UW i = 0; ark_post_heard(i, id, &nr); i++) { c++; if (i == 0) best = nr; other += nr == 1; }
    snprintf(t, sizeof t, "heard of %d, the best has %u records, the other device's is named %d", c, (unsigned)best, other);
    check("devs", c == 2 && best == 10 && other == 1, t);
}
static void s_took(void)
{
    char t[160]; U1 a[ARKPOST_ACK_LEN]; int more[2], got_[2], sent[2];
    for (int left = 0; left < 2; left++) {
        if (left) {                                          /* the old device had sent it with a note */
            pin(0, &A); pin(1, &BB); be(0, &A); nout = 0; (void)tok_send(1);
            static msg_t m; m = out[0]; be(1, &BB); handle_token(0, m.b);
            ark_peer_drop(1, quiet);
        }
        pin(0, &A2); be(0, &A2); bk_loaded = 1; bkf.took[1] = 1;
        sent[left] = version(1 + (UW)left);
        got_[left] = taken_by(1, &BB, a); be(0, &A2);
        ark_post_msg(1, a, 0);
        more[left] = 0; for (int i = 0; i < 5; i++) { clock_off += 4000; more[left] += look(1); }
    }
    snprintf(t, sizeof t, "sent again after the answer: without a token %d, with the old device's %d", more[0], more[1]);
    check("took", sent[0] == 1 && sent[1] == 1 && got_[0] && got_[1] && more[0] == 5 && more[1] == 0, t);
}
int main(void)
{
    static void (*const f[])(void) = { s_resend, s_clock, s_devs, s_took };
    int bad = 0;
    snprintf(top, sizeof top, "/tmp/arkpo.%d", (int)getpid());
    fresh(); if (stage(s_before, 0)) { printf("  FAIL  [bench] no answer\n"); bad++; }
    bad += stage(s_ack, 0) != 0;
    for (int i = 0; i < 4; i++) { fresh(); bad += stage(f[i], 0) != 0; }
    char c[300]; snprintf(c, sizeof c, "rm -rf %s", top); if (system(c)) bad++;
    printf("SUMMARY: %d FAIL\n", bad);
    return bad != 0;
}
