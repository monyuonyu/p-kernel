/*
 * arkfs_fault_test.c — ARK (arch/common/arkfs.c) on a RAM disk whose reads,
 * writes and flushes can be made to fail, and with stored payloads that imitate
 * ARK's own record headers. Each case ends with a remount: what the disk says is
 * what counts. Run: tests/host/run_ark_unit.sh
 */
#ifndef ARK_HOST_TEST
#define ARK_HOST_TEST
#endif
#include <stdio.h>
#include <string.h>
#include "arkfs.h"
#include "sha256.h"

extern U4 ark_dbg_id_sector(const U1 id[ARK_ID_LEN]);
extern U4 ark_dbg_livespan(void);

#define N 512u
static U1  m[N * ARK_SECTOR];
static int fail_lba = -1, fail_sync, lose_after = -1, writes;
static INT rd(void *c, U4 l, U4 n, void *b)
{ (void)c; if (l + n > N) return -1; memcpy(b, m + l * ARK_SECTOR, n * ARK_SECTOR); return 0; }
static INT wr(void *c, U4 l, U4 n, const void *b)
{
    (void)c;
    if (l + n > N || (int)l == fail_lba) return ARK_E_IO;
    if (lose_after >= 0 && writes++ >= lose_after) return 0;      /* power is gone */
    memcpy(m + l * ARK_SECTOR, b, n * ARK_SECTOR);
    return 0;
}
static INT sy(void *c) { (void)c; return fail_sync ? -1 : 0; }
static ARK_BDEV bd = { ARK_SECTOR, N, rd, wr, sy, 0 };

static int fails;
static void check(const char *what, int ok)
{ printf("[ark-fault] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }

static void fresh(U4 sectors)
{
    memset(m, 0, sizeof m);
    fail_lba = lose_after = -1; fail_sync = writes = 0;
    bd.total_sectors = sectors;
    ark_format(&bd); ark_mount(&bd);
}
static int wf(const char *p, const char *s) { return ark_write_file(p, s, (U4)strlen(s)); }
static int is(const char *p, const char *s)      /* file p reads exactly s */
{
    char b[128]; INT r = ark_read_file(p, b, sizeof b);
    return r == (INT)strlen(s) && !memcmp(b, s, (size_t)r);
}
static int gone(const char *p) { char b[8]; return ark_read_file(p, b, 8) == ARK_E_NOTFOUND; }

static U4 crc(const void *d, U4 n)
{
    const U1 *p = d; U4 c = ~0u;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88420u & -(c & 1)); }
    return ~c;
}
struct __attribute__((packed)) hdr
{ U1 mg[4]; U4 type, seq, epoch, len; U1 id[32]; U4 pc, hc; };
/* a well-formed "everything is deleted" commit at sector s of a block */
static void fake_commit(U1 *s, U4 epoch, U4 seq)
{
    struct hdr h; U1 *pl = s + ARK_SECTOR;
    memset(pl, 0, 44); memset(&h, 0, sizeof h);
    memcpy(h.mg, "ARKR", 4);
    h.type = 2; h.seq = seq; h.epoch = epoch; h.len = 44;
    sha256(pl, 44, h.id); h.pc = crc(pl, 44); h.hc = crc(&h, 56);
    memcpy(s, &h, sizeof h);
}

int main(void)
{
    static U1 a[ARK_BLOCK_MAX], b[ARK_BLOCK_MAX];
    U1 id[ARK_ID_LEN], id2[ARK_ID_LEN], root[ARK_ID_LEN], root2[ARK_ID_LEN];
    char s[32];
    int r, r2, r3, ok;

    /* F6: a stored block whose payload is four commits for the next epochs */
    fresh(N);
    wf("/user", "important");
    for (U4 k = 0; k < 4; k++) fake_commit(a + k * 1024, 2 + k, 9);
    ark_block_put(a, sizeof a, id); ark_checkpoint();
    ok = 1;
    for (int c = 0; c < 6; c++) {
        for (int k = 0; k < 20; k++) { sprintf(s, "churn%d", k); wf("/user2", s); }
        r = ark_compact();
        if (r != ARK_OK || !is("/user", "important")) { ok = 0; printf("  round %d: %d\n", c, r); break; }
    }
    check("a block full of commit headers does not replace the log after a compaction", ok);
    check("and that block still reads back",
          ark_block_get(id, b, sizeof b) == (INT)sizeof a && !memcmp(a, b, sizeof a));

    /* the same for this very epoch: an uncommitted block, then shorter records */
    fresh(N);
    wf("/user", "important");
    memset(a, 0, sizeof a);
    for (U4 k = 0; k < 4; k++) fake_commit(a + k * 1024, 1, 9999);
    ark_block_put(a, sizeof a, id);                       /* no commit: power cut */
    ark_mount(&bd);
    ark_checkpoint();                                     /* over its first sectors only */
    ark_mount(&bd);
    check("nor does what a power cut left of it", is("/user", "important"));

    /* F7: store a rotted block again */
    fresh(N);
    memset(a, 'q', 600);
    ark_block_put(a, 600, id); ark_checkpoint();
    m[ark_dbg_id_sector(id) * ARK_SECTOR + 5] ^= 1;
    ok = ark_block_get(id, b, sizeof b) == ARK_E_CORRUPT;
    r = ark_block_put(a, 600, 0); ark_checkpoint();
    check("a rotted block put again reads back", ok && r == ARK_OK && ark_block_get(id, b, sizeof b) == 600);
    ark_mount(&bd);
    check("also after a remount", ark_block_get(id, b, sizeof b) == 600 && !memcmp(a, b, 600));
    r = (int)ark_dbg_livespan(); ark_block_put(a, 600, 0);
    check("an intact one is still stored once", (int)ark_dbg_livespan() == r && ark_block_count() == 1);

    /* F8: the superblock switch of a compaction fails half way */
    static const struct { int lba; const char *what; } sw[2] = {
        { (int)N - 1, "replica superblock write fails in a compaction: nothing is lost" },
        { 0,          "primary superblock write fails in a compaction: nothing is lost" } };
    for (int i = 0; i < 2; i++) {
        fresh(N);
        wf("/keep", "precious"); wf("/two", "2222");
        fail_lba = sw[i].lba; ark_compact(); fail_lba = -1;
        r = wf("/after", "xyz");
        ark_mount(&bd);
        check(sw[i].what, r == ARK_OK && is("/keep", "precious") && is("/two", "2222") && is("/after", "xyz"));
    }

    /* F9: format when both superblocks are lost */
    fresh(N);
    for (int i = 0; i < 12; i++) { sprintf(s, "old-%d", i); wf("/old", s); }
    memset(m, 0, ARK_SECTOR); memset(m + (N - 1) * ARK_SECTOR, 0, ARK_SECTOR);
    ark_format(&bd); ark_mount(&bd);
    r = wf("/new", "fresh");
    ark_mount(&bd);
    check("a format over an old log without superblocks does not bring it back",
          r == ARK_OK && is("/new", "fresh") && gone("/old"));

    /* F10: a full disk; what was refused must not show, now or later. The size
     * decides which record no longer fits (the block, the node or the commit). */
    int over = 1, other = 1, after = 1, tree = 1;
    for (U4 T = 50; T < 64; T++) {
        INT dir; int i, last = 0;
        fresh(T);
        for (i = 0, r = ARK_OK; r == ARK_OK; i++) { sprintf(s, "v%05d", last = i); r = wf("/f", s); }
        sprintf(s, "v%05d", last - 1);
        if (r != ARK_E_FULL || !is("/f", s)) over = 0;
        for (i = 0; i < 40 && ark_checkpoint() == ARK_OK; i++) { }
        r = wf("/g", "x");
        if (r == ARK_OK || !gone("/g") || ark_mkdir("/d") == ARK_OK
            || ark_stat("/d", 0, &dir, 0) != ARK_E_NOTFOUND) other = 0;
        if (ark_unlink("/f") != ARK_OK && !is("/f", s)) other = 0;
        else if (gone("/f")) s[0] = 0;               /* the smaller commit still fitted */
        ark_mount(&bd);
        if (!gone("/g") || (s[0] ? !is("/f", s) : !gone("/f"))) after = 0;
        fresh(T);
        for (i = 0, r = ARK_OK; r == ARK_OK; i++) { ark_mtree_root(root); sprintf(s, "%d", i); r = ark_mtree_put("/m", s, (U4)strlen(s)); }
        ark_mtree_root(root2);
        if (r != ARK_E_FULL || memcmp(root, root2, sizeof root)) tree = 0;
    }
    check("a refused overwrite leaves the old content", over);
    check("a refused create, mkdir and unlink change nothing", other);
    check("the same after a remount", after);
    check("a refused dir-tree put keeps the root", tree);

    /* F11: a failed flush is a failed write */
    fresh(N);
    wf("/f", "good");
    fail_sync = 1;
    r = wf("/f", "maybe"); r2 = ark_checkpoint(); r3 = ark_compact();
    INT r4 = ark_format(&bd);
    fail_sync = 0;
    check("a failed flush fails write, checkpoint, compaction and format", r < 0 && r2 < 0 && r3 < 0 && r4 < 0);
    fresh(N);
    wf("/f", "good");
    fail_sync = 1; r = wf("/f", "maybe"); fail_sync = 0;
    ok = is("/f", "good"); wf("/g", "x"); ark_mount(&bd);
    check("the refused content does not come back with the next commit", ok && is("/f", "good") && is("/g", "x"));

    /* F12: a deleted and re-created file falls back to its own past */
    fresh(N);
    wf("/x", "FIRST-LIFE"); ark_unlink("/x"); wf("/x", "second-v1"); wf("/x", "second-v2");
    sha256("second-v2", 9, id2);
    m[ark_dbg_id_sector(id2) * ARK_SECTOR] ^= 1;
    check("the fallback of a re-created file is not the deleted file", is("/x", "second-v1"));

    /* every write of a compaction and of a write after it cut: old or new state */
    ok = 1;
    for (int cut = 0; ; cut++) {
        fresh(N);
        wf("/a", "A1"); wf("/a", "A2"); ark_block_put(a, 600, id); ark_checkpoint();
        writes = 0; lose_after = cut;
        ark_compact(); wf("/b", "B1");
        int done = writes <= cut;
        lose_after = -1;
        if (ark_mount(&bd) != ARK_OK || !is("/a", "A2") || ark_block_get(id, b, sizeof b) != 600
            || !(gone("/b") || is("/b", "B1")) || wf("/c", "C1") != ARK_OK) { ok = 0; printf("  cut %d\n", cut); }
        ark_mount(&bd);
        if (!is("/c", "C1") || !is("/a", "A2")) { ok = 0; printf("  cut %d (after)\n", cut); }
        if (done) break;
    }
    check("power cut at every write of a compaction and the write after it", ok);

    /* the note (p-fs's name table): the newest wins, older ones take no room */
    char nb[64];
#define NOTE_IS(t) (ark_note_get(nb, sizeof nb) == (INT)strlen(t) && !memcmp(nb, t, strlen(t)))
    fresh(N);
    ok = ark_note_get(nb, sizeof nb) == ARK_E_NOTFOUND;
    wf("/f", "file"); ark_note_put("one", 3); ark_note_put("two!", 4); ark_block_put(a, 600, id); ark_checkpoint();
    ark_mount(&bd);
    check("a note: none in a new image, the newest after a remount", ok && NOTE_IS("two!") && is("/f", "file"));
    ark_compact(); r = (int)ark_dbg_livespan();
    ok = NOTE_IS("two!") && is("/f", "file") && ark_block_get(id, b, sizeof b) == 600;
    for (int i = 0; i < 300 && ok; i++) {
        sprintf(s, "n%05d", i);
        r3 = ark_note_put(s, 6);
        if (r3 == ARK_E_FULL && ark_compact() == ARK_OK) r3 = ark_note_put(s, 6);
        if (r3 != ARK_OK) ok = 0;
        if (ark_dbg_livespan() > N / 3) ark_compact();       /* as pfs_ark.c does */
    }
    if (ark_compact() != ARK_OK) ok = 0;
    r2 = (int)ark_dbg_livespan();
    ark_mount(&bd);
    check("300 notes with compactions: the last one is there, nothing piles up",
          ok && r2 == r && NOTE_IS("n00299") && ark_block_count() == 2 && is("/f", "file"));
    fresh(N);
    ark_note_put("older", 5); r = (int)ark_dbg_livespan(); ark_note_put("newer", 5);
    m[(1 + r + 1) * ARK_SECTOR + 45] ^= 1;        /* the newest one rots in its commit */
    ark_mount(&bd);
    ok = NOTE_IS("newer");                        /* the commit's second copy */
    m[(1 + r + 3) * ARK_SECTOR + 45] ^= 1;
    ark_mount(&bd);
    check("a rotted note is read from the second copy, then the one before", ok && NOTE_IS("older"));
    fresh(N);
    fail_sync = 1; ark_note_put("no", 2); fail_sync = 0;
    ok = ark_note_get(nb, sizeof nb) == ARK_E_NOTFOUND;
    memset(a, 'n', sizeof a);
    ok = ok && ark_note_put(a, ARK_NOTE_MAX + 1) == ARK_E_TOOBIG && ark_note_put(a, ARK_NOTE_MAX) == ARK_OK;
    for (int i = 0; i < ARK_MAX_FILES; i++) { 
        sprintf(s, "/f%d", i); r = wf(s, s);
        if (r == ARK_E_FULL) { ark_compact(); r = wf(s, s); }
        if (ark_dbg_livespan() > N / 3) ark_compact();
    }
    ark_mount(&bd);
    check("the biggest note stays; the one file more that has no room beside it is refused",
          ok && r == ARK_E_FULL && is("/f30", "/f30") && gone("/f31")
          && ark_note_get(b, sizeof b) == ARK_NOTE_MAX && !memcmp(a, b, ARK_NOTE_MAX));
    ok = 1;
    for (U4 T = 20; T < 28; T++) {                /* a full disk */
        int i = 0;
        fresh(T);
        do { sprintf(s, "v%05d", i++); r = ark_note_put(s, 6); } while (r == ARK_OK);
        ark_mount(&bd);
        sprintf(s, "v%05d", i - 2);
        if (r != ARK_E_FULL || !NOTE_IS(s)) ok = 0;
    }
    check("a full disk refuses a note and keeps the last good one", ok);
    ok = 1;
    for (int cut = 0; ; cut++) {
        fresh(N);
        wf("/a", "A1"); ark_note_put("old", 3);
        writes = 0; lose_after = cut;
        ark_compact(); ark_note_put("new", 3);
        int done = writes <= cut;
        lose_after = -1;
        if (ark_mount(&bd) != ARK_OK || !is("/a", "A1") || !(NOTE_IS("old") || NOTE_IS("new"))) { ok = 0; printf("  cut %d\n", cut); }
        if (done) { if (!NOTE_IS("new")) ok = 0; break; }
    }
    check("power cut at every write of a compaction and a note: the old or the new one", ok);

    printf("[ark-fault] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
