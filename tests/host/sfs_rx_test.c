/*
 * sfs_rx_test.c — what a peer may do through sfs_rx (arch/common/sfs.c is
 * included whole; the vfs and pmesh below are stand-ins that record calls).
 * Only /shared is synchronised: a packet naming any other file, a path without
 * its NUL, or a chunk longer than the packet must touch nothing.
 * Run: tests/host/run_net_rx_unit.sh
 */
#include "../../arch/common/sfs.c"
#include <stdio.h>
#include <string.h>

pk_node_t drpc_my_node = 0;
BOOL vfs_ready = TRUE;
static int created, unlinked, written;
static char last[128];
INT  vfs_open(const char *p) { (void)p; return -1; }
INT  vfs_create(const char *p) { created++; snprintf(last, sizeof last, "%.100s", p); return 3; }
INT  vfs_read(INT f, void *b, UW n) { (void)f; (void)b; (void)n; return 0; }
INT  vfs_write(INT f, const void *b, UW n) { (void)f; (void)b; written += (int)n; return (INT)n; }
void vfs_close(INT f) { (void)f; }
INT  vfs_unlink(const char *p) { unlinked++; snprintf(last, sizeof last, "%.100s", p); return 0; }
INT  vfs_mkdir(const char *p) { (void)p; return 0; }
INT  vfs_readdir(const char *p, VFS_DIRENT *e, INT n) { (void)p; (void)e; (void)n; return 0; }
UW   vfs_fsize(INT f) { (void)f; return 0; }
W    pmesh_send(pk_node_t d, UH p, const UB *b, UH n) { (void)d; (void)p; (void)b; (void)n; return 0; }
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
    created = unlinked = written = 0;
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
    check("a file in /shared is written", created == 1 && written == 4);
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
    printf("[sfs-rx] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
