/* pfs_durlist_test.c: pfs_dur_list (arch/linux/pfs_durable.c), the ids of the sealed
 * blocks that live in files, for the boot list (run_store_unit.sh, DURLIST). */
#include <dirent.h>
#include <stdlib.h>
/* The order readdir gives depends on the file system and its hash seed: ents[] holds the
 * directory once read, and each round after the first reads it in another order. */
static struct dirent ents[1000]; static int nent, pos;
static struct dirent *order_readdir(DIR *d)
{
    if (!nent) return readdir(d);
    return pos < nent ? &ents[pos++] : (struct dirent *)0;
}
#define readdir order_readdir
#include "../../arch/linux/pfs_durable.c"
#undef readdir
#define pfs_dur_list(...) (pos = 0, pfs_dur_list(__VA_ARGS__))
#define ROUNDS 100

static int fails, bad[4], first[4], got[4];
static void check(int k, int round, int n, int ok) { if (!ok && !bad[k]++) { first[k] = round; got[k] = n; } }
static void report(int k, const char *what)
{
    printf("[store-unit] %s %s", bad[k] ? "FAIL" : "PASS", what);
    if (bad[k]) printf(" (%d of %d orders, first order %d with n=%d)", bad[k], ROUNDS, first[k], got[k]);
    printf("\n"); fails += bad[k];
}
static unsigned char all[1000][32], out[128][32]; static int nall;
static int cmp(const void *a, const void *b) { return memcmp(a, b, 32); }
static int byname(const void *a, const void *b) { return strcmp(((const struct dirent *)a)->d_name, ((const struct dirent *)b)->d_name); }
static int skip7(const unsigned char id[32]) { return id[5] == 7; }
static void put(const unsigned char id[32], const char *head)
{
    char hex[65]; for (int i = 0; i < 32; i++) sprintf(hex + 2 * i, "%02x", id[i]);
    if (pfs_dur_write_lazy(hex, head, (unsigned)strlen(head))) fails++;
}
int main(void)
{
    unsigned r = 12345;
    for (int k = 0; k < 900; k++) {
        unsigned char id[32];
        for (int i = 0; i < 32; i++) { r ^= r << 13; r ^= r >> 17; r ^= r << 5; id[i] = (unsigned char)r; }
        put(id, k % 3 ? "AKSRxxxx" : k % 2 ? "weights!" : "AK");        /* 600 sealed, 150 others, 150 too short */
        if (k % 3 && !skip7(id)) memcpy(all[nall++], id, 32);
    }
    qsort(all, (size_t)nall, 32, cmp);
    for (int round = 0; round < ROUNDS; round++) {                     /* order 0: this directory's own */
        if (round == 1) {
            DIR *d = opendir(pfs_dur_dir()); struct dirent *e; int k = 0;
            while (d && k < 1000 && (e = readdir(d)) != 0) strcpy(ents[k++].d_name, e->d_name);
            if (d) closedir(d);
            if (k < 900) { printf("[store-unit] FAIL durlist: the directory has %d entries\n", k); return 1; }
            qsort(ents, (size_t)k, sizeof ents[0], byname);             /* the same orders on every machine */
            nent = k; srand(1);
        }
        for (int i = nent - 1; i > 0; i--) { int j = rand() % (i + 1); struct dirent e = ents[i]; ents[i] = ents[j]; ents[j] = e; }
        unsigned char at[32] = { 0 }; int more = 1, n = 0, seen = 0, ok = 1, reads = 0;
        while (more && reads++ < 100) {
            n = pfs_dur_list(at, "AKS", skip7, out, 0, 128, &more);
            for (int i = 0; i < n; i++, seen++) if (seen >= nall || memcmp(out[i], all[seen], 32)) ok = 0;
            if (n == 0) break;
            memcpy(at, out[n - 1], 32);
        }
        check(0, round, n, ok && seen == nall && !more && reads > 4);
        memset(at, 0, 32); memcpy(out[0], all[3], 32); memcpy(out[1], all[0], 32); memset(out[2], 0, 32); out[2][31] = 9;
        n = pfs_dur_list(at, "AKS", skip7, out, 3, 128, &more);              /* three from the table: two are files too */
        check(1, round, n, more && out[0][31] == 9 && !memcmp(out[1], all[0], 32) && !memcmp(out[4], all[3], 32) && memcmp(out[5], all[3], 32));
        memset(at, 0, 32); memset(out[0], 0xfe, 32);
        n = pfs_dur_list(at, "AKS", skip7, out, 1, 128, &more);              /* or what lies between would never be asked for */
        check(2, round, n, more && n > 0 && n <= 128 && !memcmp(out, all, 32u * (unsigned)n));
        memset(at, 0xff, 32); n = pfs_dur_list(at, "AKS", 0, out, 0, 128, &more);
        check(3, round, n, n == 0 && !more);
    }
    report(0, "durlist: every sealed block once, in order, 128 at a time");
    report(1, "durlist: the caller's ids are merged, each once");
    report(2, "durlist: a large id of the caller's goes with the rest when the list is cut");
    report(3, "durlist: nothing after the last id");
    return fails != 0;
}
