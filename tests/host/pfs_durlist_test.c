/* pfs_durlist_test.c: pfs_dur_list (arch/linux/pfs_durable.c), the ids of the sealed
 * blocks that live in files, for the boot list (run_store_unit.sh, DURLIST). */
#include "../../arch/linux/pfs_durable.c"

static int fails;
static void check(const char *what, int ok) { printf("[store-unit] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }
static unsigned char all[1000][32], out[128][32]; static int nall;
static int cmp(const void *a, const void *b) { return memcmp(a, b, 32); }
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
    unsigned char at[32] = { 0 }; int more = 1, n, seen = 0, ok = 1, reads = 0;
    while (more && reads++ < 100) {
        n = pfs_dur_list(at, "AKS", skip7, out, 0, 128, &more);
        for (int i = 0; i < n; i++, seen++) if (seen >= nall || memcmp(out[i], all[seen], 32)) ok = 0;
        if (n == 0) break;
        memcpy(at, out[n - 1], 32);
    }
    check("durlist: every sealed block once, in order, 128 at a time", ok && seen == nall && !more && reads > 4);
    memset(at, 0, 32); memcpy(out[0], all[3], 32); memcpy(out[1], all[0], 32); memset(out[2], 0, 32); out[2][31] = 9;
    n = pfs_dur_list(at, "AKS", skip7, out, 3, 128, &more);              /* three from the table: two are files too */
    check("durlist: the caller's ids are merged, each once", more && out[0][31] == 9 && !memcmp(out[1], all[0], 32) && !memcmp(out[4], all[3], 32) && memcmp(out[5], all[3], 32));
    memset(at, 0, 32); memset(out[0], 0xfe, 32);
    n = pfs_dur_list(at, "AKS", skip7, out, 1, 128, &more);              /* or what lies between would never be asked for */
    check("durlist: a large id of the caller's goes with the rest when the list is cut", more && n < 128 && out[n - 1][0] != 0xfe && !memcmp(out[n - 1], all[n - 1], 32));
    memset(at, 0xff, 32); n = pfs_dur_list(at, "AKS", 0, out, 0, 128, &more);
    check("durlist: nothing after the last id", n == 0 && !more);
    return fails != 0;
}
