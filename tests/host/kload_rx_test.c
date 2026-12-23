/*
 * [kload-rx] arch/common/kloader_task.c: an image with a lost chunk must not
 * reach /KL.BIN (UDP has no resend; the last chunk used to mean "complete").
 */
#include "../../arch/common/kloader_task.c"
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

static int created, rebooted;
static UB  file[8192];
static UW  flen;
static jmp_buf off;          /* arch_reboot() does not return */
UB _kernel_end[1];
pk_node_t drpc_my_node = 0;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
INT  vfs_create(const char *p) { (void)p; created++; flen = 0; return 0; }
INT  vfs_open(const char *p) { (void)p; return -1; }
INT  vfs_write(INT fd, const void *b, UW n) { (void)fd; memcpy(file + flen, b, n); flen += n; return (INT)n; }
void vfs_close(INT fd) { (void)fd; }
INT  vfs_unlink(const char *p) { (void)p; return 0; }
void arch_reboot(void) { rebooted++; longjmp(off, 1); }
ER   tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }
INT  udp_send(UW i, UH s, UH d, const UB *b, UH n) { (void)i; (void)s; (void)d; (void)b; (void)n; return 0; }
INT  udp_bind(UH p, void (*f)(UW, UH, const UB *, UH)) { (void)p; (void)f; return 0; }
W    pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
INT  pmesh_send(pk_node_t d, UH p, const UB *b, UH n) { (void)d; (void)p; (void)b; (void)n; return 0; }

static void send(UB type, UW total, UW idx, UH clen)
{
    KLOAD_PKT p;
    memset(&p, 0, sizeof(p));
    p.magic = KLOAD_MAGIC; p.version = KLOAD_VERSION; p.type = type;
    p.total_size = total; p.chunk_idx = idx; p.chunk_len = clen;
    memset(p.data, 'a' + (int)idx, sizeof(p.data));
    if (!setjmp(off)) kloader_rx(1, KLOAD_PORT, (const UB *)&p, (UH)sizeof(p));
}

static int fails;
static void check(const char *what, int ok)
{
    printf("[kload-rx] %s %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

int main(void)
{
    kloader_task_init();
    kloader_set_rx_open(1);
    send(KLOAD_START, 2500, 0, 0);
    send(KLOAD_CHUNK, 2500, 0, 1024);
    send(KLOAD_CHUNK, 2500, 2, 452);        /* chunk 1 was lost */
    send(KLOAD_CHUNK, 2500, 2, 452);        /* a repeat is not a new chunk */
    check("a lost chunk: nothing written, no reboot", !created && !rebooted);
    send(KLOAD_CHUNK, 2500, 1, 1000);       /* wrong length for a middle chunk */
    check("a short middle chunk does not fill the hole", !created && !rebooted);
    send(KLOAD_CHUNK, 2500, 1, 1024);
    check("complete: written once and rebooted", created == 1 && rebooted == 1 && flen == 2500 &&
          file[0] == 'a' && file[1024] == 'b' && file[2499] == 'c');
    created = 0;
    send(KLOAD_START, KLOAD_BUF_MAX + 1u, 0, 0);
    send(KLOAD_CHUNK, KLOAD_BUF_MAX + 1u, 0, 1024);
    check("an image larger than the buffer is refused at the start", !kload_active && !created);
    kloader_task_init();
    check("both doors are shut after init", !kloader_rx_is_open() && !kloader_auto_push_on());
    return fails != 0;
}
