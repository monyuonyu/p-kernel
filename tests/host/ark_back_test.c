/* tests/host/ark_back_test.c - K2 (research/ark-keys-recovery.md) with a liar in the
 * fleet and with the power going: the real ark_cust.c (included), ark_peer.c and the pure
 * parts, on stubs for the kernel, the net and the disk. Both sides run here: be() makes
 * the process node 0 (the owner on its new device), 1 (a custodian) or 3. Every stage is
 * a new process on the same directories (a restart); CUT = the power goes after the n-th
 * file write. From audit-334's bench. One line per check id:
 *   [cut]      the power cut after every write of the peer's side of `ark key back`, then
 *              the owner asks again: the offer is stopped and the old device key is known
 *   [stranger] the owner's old number went to someone else: that person's heir is not
 *              touched, the owner is refused on that number
 *   [replay]   the same proof again, and from another number: nothing happens
 *   [pushout]  the heir, pinned here, comes back 40 times with new device keys: the owner's
 *              old key and its number link are still there
 *   [heirs]    back under number 6 the owner names D instead of E: number 0's deposit takes
 *              D's offer and no longer E's; a note with no newer version (the weekly check
 *              sends such, nobody is there) stops nobody's offer
 *   [proven]   the custodian's "I took it" is proven to the new device, which has the 64 hex
 *              and nothing else; it is final
 *   [lie]      "taken" without a proof, with another node's token, or an old proven answer
 *              again: not believed, node 1 is asked again later
 *   [first]    a forged challenge and a forged "taken" come before the custodian's: the
 *              custodian's challenge is answered all the same, and it takes the owner
 *   [bound]    unproven answers are not asked about for ever (each proof is a sign of life)
 *   [turn]     forty peers do not answer and the device asks one after the other by itself:
 *              the person who types `ark key back 1` is not told "busy"
 *   [token]    a token is kept only from the pinned device; someone else's does not replace it
 *   [wait]     back under number 6 the owner asks for a longer wait: number 0's deposit waits as
 *              long; a shorter one does not shorten it (audit-337)
 *   [mac]      a proven answer whose words were changed on the way (refused -> taken, 0 -> 1
 *              offers) is not proven
 *   [was]      the old device's note counts for the person who came back, not for someone
 *              else who holds that number later
 * Falsifiers (run_ark_back.sh nc): see there. Output "SUMMARY: <n> FAIL". */
#include "ark_cust.c"
#undef NULL
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

/* ---- the stubs ------------------------------------------------------------- */
pk_node_t drpc_my_node = 1;
static char top[200];
static int writes, cut;
typedef struct { UW from, to; UH len; U1 b[1024]; } msg_t;
static msg_t out[256];
static int nout;
static struct { U1 id[32], blk[ARKD_BLK_LEN]; } blks[32];
static int nblk;
static void (*while_waiting)(void);            /* the shell waits (tk_dly_tsk): the net goes on */
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
static void path(char *p, const char *f) { snprintf(p, 400, "%s/n%u/%s", top, (unsigned)drpc_my_node, f); }
int pfs_dur_write(const char *f, const void *d, unsigned n)
{
    char p[400], q[420]; path(p, f); snprintf(q, sizeof q, "%s.t", p);
    FILE *o = fopen(q, "wb"); if (!o) return -1;
    fwrite(d, 1, n, o); fclose(o); rename(q, p);
    if (++writes == cut) _exit(77);
    return 0;
}
int pfs_dur_read(const char *f, void *b, unsigned n) { char p[400]; path(p, f); FILE *i = fopen(p, "rb"); if (!i) return -1; int r = (int)fread(b, 1, n, i); fclose(i); return r; }
int pfs_dur_exists(const char *f) { char p[400]; path(p, f); return access(p, F_OK) == 0; }
W pmesh_send(pk_node_t to, UH port, const UB *d, UH n)
{
    (void)port;
    if (nout < 256) { out[nout].from = drpc_my_node; out[nout].to = to; out[nout].len = n; memcpy(out[nout].b, d, n); nout++; }
    return 0;
}
W pmesh_bind(UH p, void (*f)(pk_node_t, UH, const UB *, UH)) { (void)p; (void)f; return 0; }
static UW alive_to = 1;
DNODE *dnode_row_rd(pk_node_t n) { static DNODE r; r.state = n <= alive_to ? DNODE_ALIVE : DNODE_DEAD; return &r; }
ID tk_cre_sem(CONST T_CSEM *c) { (void)c; return -1; }
ER tk_wai_sem(ID a, INT b, TMO c) { (void)a; (void)b; (void)c; return 0; }
ER tk_sig_sem(ID a, INT b) { (void)a; (void)b; return 0; }
ID tk_cre_tsk(CONST T_CTSK *c) { (void)c; return -1; }
ER tk_sta_tsk(ID a, INT b) { (void)a; (void)b; return 0; }
ER tk_dly_tsk(RELTIM t) { (void)t; if (while_waiting) while_waiting(); return 0; }
void ark_rec_tick(void) {}
void ark_rec_give_run(void) {}
INT ark_rec_index(U1 id[32], UW *a, UW *b) { (void)id; (void)a; (void)b; return -1; }
typedef struct { U1 ark[32], arkp[32], eds[64], edp[32]; } who;
static who me;
INT ark_rec_pub_try(U1 o[32]) { memcpy(o, me.arkp, 32); return 0; }
INT sign_node_key_ensure(void) { return 1; }
const U1 *sign_node_pubkey(void) { return me.edp; }
INT sign_artifact(const U1 *m, UW n, U1 s[64]) { return ed25519_sign(s, m, n, me.eds); }
INT sign_verify(const U1 *m, UW n, const U1 s[64], const U1 pk[32]) { return ed25519_verify(s, m, n, pk); }
INT pfs_has(const UB *id) { for (int i = 0; i < nblk; i++) if (!memcmp(blks[i].id, id, 32)) return 1; return 0; }
void pfs_repl_want(const UB *id) { (void)id; }
W pfs_get(const UB *id, void *b, UW n) { for (int i = 0; i < nblk; i++) if (!memcmp(blks[i].id, id, 32)) { memcpy(b, blks[i].blk, n); return (W)n; } return -1; }
W pfs_dag_read(const UB *a, UW b, void *c, UW d)       /* ark/heir: one heir set */
{
    (void)a; (void)b;
    if (d < 33) return -1;
    memset(c, 0x41, 33); ((U1 *)c)[0] = 1;
    return 33;
}
UW pfs_dag_foreach_ref(void (*f)(void *, const char *, UW, pk_node_t), void *c) { f(c, "ark/rec", 6, 0); f(c, "ark/heir", 6, 0); return 2; }

/* ---- the people ------------------------------------------------------------ */
static int fails;
static void check(const char *id, int ok, const char *what) { printf("  %s  [%s] %s\n", ok ? "PASS" : "FAIL", id, what); fails += !ok; }
static void mk(who *w, int a, int e)
{
    U1 s[32];
    for (int i = 0; i < 32; i++) { w->ark[i] = (U1)(a * 41 + i * 5 + 3); s[i] = (U1)(e * 29 + i * 7 + 1); }
    arkc_x25519_base(w->arkp, w->ark); ed25519_keypair_from_seed(s, w->edp, w->eds);
}
static who A, A2, BB, E, S, DD;                /* A2: A's ark key on a new device */
static void people(void) { mk(&A, 1, 1); mk(&A2, 1, 2); mk(&BB, 20, 20); mk(&E, 5, 5); mk(&S, 7, 7); mk(&DD, 8, 8); }
/* the process is node n from here on, with w's keys */
static void quiet(const char *s) { (void)s; }
static void be(UW n, const who *w)
{
    drpc_my_node = (pk_node_t)n; me = *w;
    U1 k0[33];
    if (pfs_dur_read("ark.key", k0, sizeof k0) != 32 || memcmp(k0, me.ark, 32)) { int c = cut, k = writes; cut = 0; pfs_dur_write("ark.key", me.ark, 32); writes = k; cut = c; }
}
/* pins: one table a process (ark_peer.c); all of these tests keep B's */
static void pin(UW n, const who *w) { U1 o[32]; ark_peer_move(n, w->arkp, w->edp, o); }
/* the owner w on number src deposits here (node 1): the heir key hs, the heir h */
static UW wait_days = 180;
static void deposit(const who *w, UW src, UW seq, UW v, const who *h, int hs)
{
    who c2, c3, H; mk(&c2, 90, 90); mk(&c3, 91, 91); mk(&H, hs, hs);
    arkd_peer p[3]; p[0].node = 1; memcpy(p[0].pub, BB.arkp, 32); p[1].node = 2; memcpy(p[1].pub, c2.arkp, 32); p[2].node = 3; memcpy(p[2].pub, c3.arkp, 32);
    static U1 bl[ARKR_N_MAX][ARKD_BLK_LEN]; arkd_deposit dep; U1 coef[ARKD_COEF_MAX];
    memset(coef, 0x33, sizeof coef);
    if (arkd_make(H.ark, p, 3, seq, coef, arkd_coef_len(p, 3), bl, &dep) != 3) { printf("  FAIL  [bench] arkd_make\n"); exit(2); }
    memset(blks[nblk].id, 0, 32); blks[nblk].id[0] = (U1)(nblk + 1); memcpy(blks[nblk].blk, bl[0], ARKD_BLK_LEN);
    arkl_note n; memset(&n, 0, sizeof n);
    n.owner = src; n.seq = seq; n.rec_ver = v; n.heir_ver = v; n.wait_s = (uint64_t)wait_days * 86400u; n.epoch = seq;
    memcpy(n.heir_pub, H.arkp, 32); n.n_heirs = 1; memcpy(n.heirs[0], h->arkp, 32);
    U1 m[APL_LEN]; put32(m, ARKCUST_MAGIC); memcpy(m + 4, blks[nblk].id, 32); memcpy(m + 36, w->edp, 32);
    if (arkl_make(m + 68, &n, w->eds) != ARKL_REC_LEN) { printf("  FAIL  [bench] arkl_make\n"); exit(2); }
    nblk++;
    handle(src, m);
}
static UW offer_(UW owner, const who *h)       /* the status answered */
{
    U1 m[APO_LEN]; put32(m, ARKCUST_OFFER_MAGIC); put32(m + 4, owner); memcpy(m + 8, h->arkp, 32);
    nout = 0; handle_offer(4, m); return nout ? get32(out[nout - 1].b + 8) : 99u;
}
static int offer_state(UW owner, const who *h) /* of the waiting offer, nothing asked */
{
    cust_load();
    for (UW i = 0; i < cf.n; i++) if (cf.e[i].keep.owner == owner) return arkh_poll(&cf.e[i].keep.h, h->arkp, now_s());
    return -99;
}
static U1 last_proof[AMP_LEN];
static int proof(const who *w, UW src, UW seq)  /* the owner's whole side, by hand; the peer's status */
{
    U1 q[AMQ_LEN]; memset(q, 0, sizeof q);
    put32(q, ARKCUST_BACK_ASK); put32(q + 4, ARKM_VERSION); memcpy(q + 8, w->arkp, 32); memcpy(q + 40, w->edp, 32);
    nout = 0; handle_back_ask(src, q);
    if (!nout || get32(out[nout - 1].b) != ARKCUST_BACK_CH) return nout ? (int)get32(out[nout - 1].b + 8) : -1;
    U1 wr[ARKC_WRAP_LEN], msg[ARKM_MSG_LEN]; memcpy(wr, out[nout - 1].b + 16, sizeof wr);
    put32(last_proof, ARKCUST_BACK_PR);
    if (arkm_prove(last_proof + 4, msg, wr, w->ark, src, 1, seq, w->edp) != ARKM_OK) return -2;
    ed25519_sign(last_proof + 4 + ARKM_PROOF_LEN - 64, msg, sizeof msg, w->eds);
    nout = 0; handle_back_proof(src, last_proof);
    for (int i = 0; i < nout; i++) if (get32(out[i].b) == ARKCUST_BACK_RES) return (int)get32(out[i].b + 8);
    return -3;
}
static int stage(void (*f)(void), int c)       /* a new process; 77 = the power went */
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) { cut = 0; people(); be(1, &BB); writes = 0; cut = c; fails = 0; f(); fflush(stdout); _exit(fails > 100 ? 100 : fails); }
    int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static void fresh(void)
{
    char c[500]; snprintf(c, sizeof c, "rm -rf %s; mkdir -p %s/n0 %s/n1 %s/n3 %s/n6", top, top, top, top, top);
    if (system(c)) exit(2);
}

/* ---- the peer's side ------------------------------------------------------- */
static void s_setup(void) { pin(0, &A); deposit(&A, 0, 6, 6, &E, 30); if (offer_(0, &E) != ST_WAIT) { printf("  FAIL  [bench] no wait\n"); exit(2); } }
static void s_back(void) { (void)proof(&A2, 0, 0); }
static void s_cut(void)
{
    static moved_file f; arkl_note nt; char what[120];
    (void)cust_load(); (void)moved_load(&f);
    int was = cf.n == 1 && note_was(&f, cf.e[0].note, 0, &nt);
    int off = offer_state(0, &E) == ARKH_DROPPED;
    snprintf(what, sizeof what, "asked again after the cut: offer stopped=%d, the old device key known=%d", off, was);
    if (!was || !off) check("cut", 0, what);
}
static void s_stranger(void)
{
    pin(0, &A); deposit(&A, 0, 6, 6, &E, 30);
    int ok = proof(&A2, 6, 0) == (int)BK_TAKEN;
    ark_peer_drop(0, quiet);
    int r0 = proof(&S, 0, 0);
    pin(0, &S); deposit(&S, 0, 50, 50, &DD, 31);
    int w = offer_(0, &DD) == ST_WAIT;
    deposit(&A2, 6, 1, 1, &E, 32);
    int st = offer_state(0, &DD), r2 = proof(&A2, 0, 0);
    char t[160]; snprintf(t, sizeof t, "nobody pinned: %d, its heir still waits: %d, the owner on that number: %d", r0, w && st == ARKH_WAIT, r2);
    check("stranger", ok && r0 == (int)BK_NONE && w && st == ARKH_WAIT && r2 == (int)BK_REFUSED, t);
}
static void s_replay(void)
{
    pin(0, &A); deposit(&A, 0, 6, 6, &E, 30);
    int ok = proof(&A2, 0, 0) == (int)BK_TAKEN;
    (void)offer_(0, &E); nout = 0; handle_back_proof(0, last_proof);
    ok = ok && nout == 0 && offer_state(0, &E) == ARKH_WAIT;
    nout = 0; handle_back_proof(9, last_proof);
    check("replay", ok && nout == 0, "the same proof again, or from another number: no answer, the new offer goes on");
}
static void s_pushout(void)
{
    char t[160];
    pin(0, &A); pin(4, &E); deposit(&A, 0, 6, 6, &E, 30);
    int ok = proof(&A2, 0, 0) == (int)BK_TAKEN;              /* a new key on the same number ... */
    ok = ok && proof(&A2, 6, 0) == (int)BK_TAKEN;            /* ... and then another number */
    for (int i = 0; i < 40; i++) { who x; mk(&x, 5, 100 + i); if (proof(&x, 4, 0) != (int)BK_TAKEN) ok = 0; }
    static moved_file f; arkl_note nt;
    (void)cust_load(); (void)moved_load(&f);
    int was = note_was(&f, cf.e[0].note, 0, &nt);
    int w = offer_(0, &E) == ST_WAIT;
    deposit(&A2, 6, 1, 1, &E, 32);
    int st = offer_state(0, &E);
    snprintf(t, sizeof t, "after 40 of the heir's own: the owner's old key known=%d, a note from 6 stops the offer on 0=%d", was, w && st == ARKH_DROPPED);
    check("pushout", ok && was && w && st == ARKH_DROPPED, t);
}
static void s_heirs(void)
{
    char t[200];
    pin(0, &A); deposit(&A, 0, 6, 6, &E, 30);
    int ok = proof(&A2, 6, 0) == (int)BK_TAKEN;
    deposit(&A2, 6, 1, 1, &DD, 33);
    UW e0 = offer_(0, &E), d0 = offer_(0, &DD), e6 = offer_(6, &E);
    deposit(&A2, 6, 2, 1, &DD, 34);                          /* the weekly check deposits again: seq only */
    int w = offer_state(0, &DD);
    clock_off += 181L * 86400L;
    UW r = offer_(0, &DD);
    snprintf(t, sizeof t, "D for E under 6: on number 0 E gets %u, D %u, an unattended note leaves %d, after the wait D %u; on 6 E %u", e0, d0, w, r, e6);
    check("heirs", ok && e0 == ST_REFUSED && e6 == ST_REFUSED && d0 == ST_WAIT && w == ARKH_WAIT && r == ST_RELEASE, t);
}
static void s_wait(void)
{
    char t[200]; UW r[2][3];
    int ok = 1;
    pin(0, &A);
    for (int i = 0; i < 2; i++) {                            /* 0: 365 days asked for, 1: 30 */
        wait_days = 180; deposit(&A, 0, 6 + 10 * i, 6 + 10 * i, &E, 30 + 2 * i);
        ok = ok && proof(&A2, 6, 0) == (int)BK_TAKEN;
        wait_days = i ? 30 : 365; deposit(&A2, 6, 1, 1, &E, 31 + 2 * i);
        static const int day[2][3] = { { 0, 181, 366 }, { 0, 31, 181 } };
        for (int k = 0, d = 0; k < 3; d = day[i][k++]) { clock_off += (day[i][k] - d) * 86400L; r[i][k] = offer_(0, &E); }
        pfs_dur_write(CUST_FILE, &(cust_file){ .magic = CUST_MAGIC }, sizeof(cust_file));
        pfs_dur_write(MOVED_FILE, &(moved_file){ .magic = MOVED_MAGIC }, sizeof(moved_file));
    }
    snprintf(t, sizeof t, "number 0's deposit, 180 days: with 365 asked for under 6, day 0 181 366: %u %u %u; with 30, day 0 31 181: %u %u %u",
             r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2]);
    check("wait", ok && r[0][0] == ST_WAIT && r[0][1] == ST_WAIT && r[0][2] == ST_RELEASE && r[1][0] == ST_WAIT && r[1][1] == ST_WAIT && r[1][2] == ST_RELEASE, t);
}
static void s_was(void)
{
    static moved_file f; arkl_note nt; char t[120];
    pin(0, &A); deposit(&A, 0, 6, 6, &E, 30);
    int ok = proof(&A2, 0, 0) == (int)BK_TAKEN;
    (void)cust_load(); (void)moved_load(&f);
    int a = note_was(&f, cf.e[0].note, 0, &nt);
    ark_peer_drop(0, quiet); pin(0, &S);
    int s = note_was(&f, cf.e[0].note, 0, &nt);
    snprintf(t, sizeof t, "the old device's note: the same person %d, someone else with that number %d", a, s);
    check("was", ok && a == 1 && s == 0, t);
}

/* ---- the owner's side, with the custodian's real code behind the net -------- */
static int lie, b_on = 1, proofs_to_b, forged_first;
static U1 kept_res[AMR_LEN]; static int have_res;
static void lies(UW st)                        /* to node 0 in node 1's name; node 3 has its own token */
{
    U1 a[AMR_LEN]; memset(a, 0, sizeof a);
    put32(a, ARKCUST_BACK_RES); put32(a + 4, ARKM_VERSION); put32(a + 8, st); put32(a + 12, 1);
#ifdef ARKCUST_TOKEN
    if (lie == 2) { U1 t[32]; tok_make(t, A.ark, 3); res_mac(a + 16, t, bk_nonce, A2.edp, 1, st, 1); }
#endif
    if (lie == 3 && have_res) memcpy(a, kept_res, sizeof a);
    handle_back_res(1, a);
}
static void forged_challenge(void)
{
    U1 c[AMC_LEN]; arkc_box b; memset(c, 0, sizeof c);
    if (arkc_box_new(&b) != 0 || arkc_box_wrap(&b, A.arkp, c + 16) != 0) return;
    put32(c, ARKCUST_BACK_CH); put32(c + 4, ARKM_VERSION); put32(c + 8, ARKM_X25519);
    handle_back_ch(1, c);
}
static void net(void)                          /* everything on the wire, delivered */
{
    static msg_t m; static int busy;
    if (busy) return;
    busy = 1;
    if (lie) {
        if (forged_first) forged_challenge();
        lies(BK_TAKEN);
    }
    for (int i = 0; i < nout; i++) {
        m = out[i];
        UW mg = get32(m.b);
        if (m.from == 0 && m.to == 1 && b_on) {
            be(1, &BB);
            if (mg == ARKCUST_BACK_ASK) handle_back_ask(0, m.b);
            else if (mg == ARKCUST_BACK_PR) { proofs_to_b++; handle_back_proof(0, m.b); }
#ifdef ARKCUST_TOKEN
            else if (mg == ARKCUST_TOKEN) handle_token(0, m.b);
#endif
            be(0, &A2);
        } else if (m.from == 1 && m.to == 0) {
            if (mg == ARKCUST_BACK_CH) handle_back_ch(1, m.b);
            else if (mg == ARKCUST_BACK_RES) { memcpy(kept_res, m.b, m.len < sizeof kept_res ? m.len : sizeof kept_res); have_res = 1; if (!lie) handle_back_res(1, m.b); }
        }
    }
    nout = 0; busy = 0;
}
static char said[4096];
static void hear(const char *s) { strncat(said, s, sizeof said - strlen(said) - 1); }
/* node 1 holds the owner's deposit; the old device had sent its token along */
static void s_deposited(void)
{
    s_setup();
    pin(1, &BB);
#ifdef ARKCUST_TOKEN
    be(0, &A); nout = 0; (void)tok_send(1);
    static msg_t m; m = out[0]; be(1, &BB);
    if (nout == 1) handle_token(0, m.b);
#endif
}
static UB told(void) { return bkf.told[1]; }
static void owner_back(void) { be(0, &A2); nout = 0; said[0] = 0; while_waiting = net; ark_cust_back(PK_NODE_NONE, hear); while_waiting = 0; }
static void owner_ready(void) { work_sem = 1; }
static void s_proven(void)
{
    owner_ready(); owner_back();
    int k = strstr(said, "node 1: knows you here now, offers stopped=1") != 0;
    be(1, &BB);
    int st = offer_state(0, &E);
#ifdef ARKCUST_TOKEN
    int has = 1;
#else
    int has = 0;
#endif
    check("proven", has && k && told() != 0 && st == ARKH_DROPPED, "the custodian's answer proves itself to a device with the 64 hex only");
}
static void s_lie(void)
{
    char t[200]; int bad = 0;
    owner_ready(); owner_back();                             /* a proven answer to keep, then the lies */
    int had = have_res;
    b_on = 0;
    for (lie = 1; lie <= 3; lie++) {
        owner_back();
        if (strstr(said, "node 1: knows") || told() != 0) bad |= 1 << lie;
    }
    b_on = 1; lie = 0;
    /* later, by itself */
    clock_off += 2 * 86400L; nout = 0; back_auto();
    int again = 0; for (int i = 0; i < nout; i++) again += out[i].to == 1 && get32(out[i].b) == ARKCUST_BACK_ASK;
    snprintf(t, sizeof t, "believed (bits: 1 bare, 2 node 3's token, 3 an old answer)=%x, asked again later=%d", bad, again);
    check("lie", had && !bad && again == 1, t);
}
static int heard_as(UW st, UW dr, UW st2, UW dr2)  /* node 1's own answer st dr, arriving as st2 dr2 */
{
    U1 a[AMR_LEN], t[32]; memset(a, 0, sizeof a);
    (void)back_open(1);
    put32(a, ARKCUST_BACK_RES); put32(a + 4, ARKM_VERSION); put32(a + 8, st2); put32(a + 12, dr2);
    tok_make(t, A.ark, 1); res_mac(a + 16, t, bk_nonce, A2.edp, 1, st, dr);
    handle_back_res(1, a);
    return bk_proven;
}
static void s_mac(void)
{
    char t[120];
    be(0, &A2);
    int same_ = heard_as(BK_REFUSED, 0, BK_REFUSED, 0), st = heard_as(BK_REFUSED, 0, BK_TAKEN, 0), dr = heard_as(BK_TAKEN, 0, BK_TAKEN, 1);
    snprintf(t, sizeof t, "proven: as it was sent %d, refused -> taken %d, 0 -> 1 offers %d", same_, st, dr);
    check("mac", same_ == 1 && st == 0 && dr == 0, t);
}
static void s_first(void)
{
    char t[160];
    owner_ready(); lie = 1; forged_first = 1; owner_back();
    lie = 0; be(1, &BB);
    int st = offer_state(0, &E);
    snprintf(t, sizeof t, "the custodian got %d proofs, offer stopped=%d", proofs_to_b > 0, st == ARKH_DROPPED);
    check("first", proofs_to_b > 0 && st == ARKH_DROPPED, t);
}
static void s_bound(void)
{
    char t[160]; int asks = 0, late = 0;
    owner_ready(); lie = 1; b_on = 0; owner_back();
    for (int d = 0; d < 24 * 60; d++) {                      /* 60 days, looked at every hour */
        clock_off += 3600; nout = 0; back_auto();
        int a = 0; for (int i = 0; i < nout; i++) a += out[i].to == 1 && get32(out[i].b) == ARKCUST_BACK_ASK;
        if (a) { asks++; if (d > 24 * 32) late++; lies(BK_TAKEN); clock_off += BACK_WAIT_S + 1; back_auto(); }
    }
    snprintf(t, sizeof t, "asked again %d times in 60 days, %d of them after day 32", asks, late);
    check("bound", asks >= 20 && asks <= 80 && late == 0, t);
}
static int ticks;
static void task_too(void) { if (++ticks % 10 == 0) { clock_off += 1; back_auto(); } }     /* 0.1 s a wait */
static void s_turn(void)
{
    char t[200];
    owner_ready(); b_on = 0; owner_back();                   /* on; nobody answers from here */
    alive_to = 40; back_auto();
    int held = bk_auto;
    said[0] = 0; while_waiting = task_too; ark_cust_back(1, hear); while_waiting = 0;
    snprintf(t, sizeof t, "the task had the lock=%d, the person was told: %.60s", held, said);
    for (char *p = t; *p; p++) if (*p == '\r' || *p == '\n') *p = ' ';
    check("turn", held && !strstr(said, "busy") && strstr(said, "node 1: no answer"), t);
}
static void s_token(void)
{
#ifdef ARKCUST_TOKEN
    U1 want[32], got_[32]; static msg_t m;
    tok_make(want, A.ark, 1);
    pin(0, &A); pin(1, &BB);
    be(0, &S); nout = 0; (void)tok_send(1); m = out[0]; int made = nout == 1; be(1, &BB);
    handle_token(0, m.b); int s0 = tok_find(A.arkp, got_) == 0;          /* S in A's name */
    be(0, &A); nout = 0; (void)tok_send(1); m = out[0]; be(1, &BB);
    handle_token(7, m.b); int s1 = tok_find(A.arkp, got_) == 0;          /* from a number not pinned */
    handle_token(0, m.b); int s2 = tok_find(A.arkp, got_) == 0 && !memcmp(got_, want, 32);
    be(0, &S); nout = 0; (void)tok_send(1); m = out[0]; be(1, &BB);
    handle_token(0, m.b); int s3 = tok_find(A.arkp, got_) == 0 && !memcmp(got_, want, 32);
    check("token", made && !s0 && !s1 && s2 && s3, "kept from the pinned device only; someone else's does not replace it");
#else
    check("token", 0, "there is none");
#endif
}
int main(void)
{
    snprintf(top, sizeof top, "/tmp/arkbk.%d", (int)getpid());
    int bad = 0, reached = 1, cuts = 0, red = 0;
    for (int c = 1; c < 20 && reached; c++) {
        fresh(); if (stage(s_setup, 0)) { printf("  FAIL  [bench] setup\nSUMMARY: 1 FAIL\n"); return 1; }
        reached = stage(s_back, c) == 77; cuts += reached;
        (void)stage(s_back, 0);
        red += stage(s_cut, 0) != 0;
    }
    if (!red) printf("  PASS  [cut] the power cut after each of %d writes, asked again: stopped, the old key known\n", cuts);
    bad += red != 0 || cuts < 2;
    static void (*const peer[])(void) = { s_stranger, s_replay, s_pushout, s_heirs, s_token, s_wait, s_was };
    static void (*const own[])(void) = { s_proven, s_lie, s_first, s_bound, s_turn, s_mac };
    for (int i = 0; i < 7; i++) { fresh(); bad += stage(peer[i], 0) != 0; }
    for (int i = 0; i < 6; i++) { fresh(); if (stage(s_deposited, 0)) bad++; bad += stage(own[i], 0) != 0; }
    char c[300]; snprintf(c, sizeof c, "rm -rf %s", top); if (system(c)) bad++;
    printf("SUMMARY: %d FAIL\n", bad);
    return bad != 0;
}
