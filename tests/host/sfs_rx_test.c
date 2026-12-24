/*
 * sfs_rx_test.c — what a peer may do through sfs_rx (arch/common/sfs.c is
 * included whole; the vfs and pmesh below are stand-ins that record calls).
 * Only /shared is synchronised: a packet naming any other file, a path without
 * its NUL, or a chunk longer than the packet must touch nothing. A file that
 * cannot be written whole must leave the old copy, and the boot sync must wait
 * for a peer.
 * Run: tests/host/run_net_rx_unit.sh
 */
#include "../../arch/common/sfs.c"
#include <stdio.h>
#include <string.h>

pk_node_t drpc_my_node = 0;
BOOL vfs_ready = TRUE;
static int created, unlinked, written;
static int short_by, ticks;
static char last[128], replaced[128];
INT  vfs_open(const char *p) { (void)p; return -1; }
INT  vfs_create(const char *p) { created++; snprintf(last, sizeof last, "%.100s", p); return 3; }
INT  vfs_read(INT f, void *b, UW n) { (void)f; (void)b; (void)n; return 0; }
INT  vfs_write(INT f, const void *b, UW n) { (void)f; (void)b; n -= (UW)short_by; written += (int)n; return (INT)n; }
void vfs_close(INT f) { (void)f; }
INT  vfs_unlink(const char *p) { unlinked++; snprintf(last, sizeof last, "%.100s", p); return 0; }
INT  vfs_rename(const char *o, const char *p) { (void)o; snprintf(replaced, sizeof replaced, "%.100s", p); return 0; }
INT  vfs_mkdir(const char *p) { (void)p; return 0; }
INT  vfs_readdir(const char *p, VFS_DIRENT *e, INT n) { (void)p; (void)e; (void)n; return 0; }
UW   vfs_fsize(INT f) { (void)f; return 0; }
/* peers 2 and 5 become ALIVE after five seconds */
static int req[8], early;
DNODE_TABLE_DEFINE
W    pmesh_send(pk_node_t d, UH p, const UB *b, UH n)
{
    (void)p; (void)n;
    if (dnode_state(d) != DNODE_ALIVE) { early++; return -1; }
    if (((const SFS_PKT *)b)->type == SFS_SYNC_REQ) req[d]++;
    return 0;
}
ER   tk_dly_tsk(RELTIM t) { 
    if ((ticks += (int)t) >= 5000) DROWW(2).state = DROWW(5).state = DNODE_ALIVE;
    return E_OK;
}
void tk_ext_tsk(void) {}
INT  pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }

static int fails;
static void check(const char *what, int ok)
{
    printf("[sfs-rx] %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}
static SFS_PKT p;
static void put(UB type, const char *path, UH clen, UH len)
{
    memset(&p, 0, sizeof p);
    p.magic = SFS_MAGIC; p.version = SFS_VERSION; p.type = type; p.src_node = 1;
    strncpy(p.path, path, SFS_PATH_MAX);
    p.total_size = 4; p.chunk_len = clen;
    sfs_rx(1, SFS_PORT, (const UB *)&p, len);
}
static void file(const char *path, UH len)     /* START + one 4-byte chunk */
{
    created = unlinked = written = 0; replaced[0] = 0;
    put(SFS_FILE_START, path, 0, (UH)sizeof p);
    put(SFS_FILE_CHUNK, path, 4, len);
}

int main(void)
{
    const UH full = (UH)sizeof p, hdr = (UH)(sizeof p - SFS_CHUNK_SIZE);
    char longp[SFS_PATH_MAX + 1];
    memset(longp, 'a', SFS_PATH_MAX); longp[SFS_PATH_MAX] = 0;
    memcpy(longp, "/shared/", 8);

    file("/shared/a.txt", full);
    check("a file in /shared is written", created == 1 && written == 4 && !strcmp(replaced, "/shared/a.txt"));
    file("/KL.BIN", full);
    check("a file outside /shared is not written", created == 0 && unlinked == 0);
    file("/shared/../KL.BIN", full);
    check("a path with .. is not written", created == 0 && unlinked == 0);
    file("/shared", full);
    check("/shared itself is not written", created == 0 && unlinked == 0);
    file(longp, full);
    check("a path without its NUL is not written", created == 0 && unlinked == 0);
    file("/shared/b.txt", (UH)(hdr + 3));
    check("a chunk longer than the packet is not written", created == 0);

    unlinked = 0; put(SFS_FILE_DELETE, "/INFER_D.ELF", 0, full);
    check("a file outside /shared is not deleted", unlinked == 0);
    unlinked = 0; put(SFS_FILE_DELETE, "/shared/a.txt", 0, full);
    check("a file in /shared is deleted", unlinked == 1);

    short_by = 1; UW err = sfs_stats.errors; file("/shared/c.txt", full); short_by = 0;
    check("a short write leaves the old file and counts an error",
          !replaced[0] && strcmp(last, "/shared/c.txt") && sfs_stats.errors == err + 1);
    created = 0;
    put(SFS_FILE_START, "/shared/d.txt", 0, full); put(SFS_FILE_DELETE, "/shared/d.txt", 0, full);
    put(SFS_FILE_CHUNK, "/shared/d.txt", 4, full);
    check("a file deleted while it arrives is not written", created == 0);
    sfs_boot_task(0, NULL);
    check("the boot sync waits for a peer and asks each one once",
          req[2] == 1 && req[5] == 1 && early == 0);
    printf("[sfs-rx] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
