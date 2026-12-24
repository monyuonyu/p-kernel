/*
 * x86_ide_test.c — arch/x86/ide.c against a model of the ATA registers
 * (IDE_COPY is ide.c without its port access, made by run_x86_fs.sh).
 */
#include "kernel.h"
static UB inb(UH p); static void outb(UH p, UB v); static UH inw(UH p); static void outw(UH p, UH v);
#include IDE_COPY
#include <stdio.h>
#include <string.h>

/* the drive: err_at = the sector whose write fails, df_flush = the flush fails */
static UB  mem[16][512], st = 0x50, cmd; static int left, lba, w, err_at = -1, df_flush, dead, slow, busy;
static UB inb(UH p)
{
    if (p != IDE_PRIMARY_BASE + IDE_REG_STATUS) return 0;
    if (busy > 0) { busy--; return 0x80; }
    return dead ? 0x80 : st;
}
static void outb(UH p, UB v)
{
    if (p == IDE_PRIMARY_BASE + IDE_REG_SECCOUNT) left = v;
    if (p == IDE_PRIMARY_BASE + IDE_REG_LBA0) lba = v;
    if (p != IDE_PRIMARY_BASE + IDE_REG_COMMAND) return;
    cmd = v; w = 0; st = 0x50; busy = slow;
    if (v == IDE_CMD_WRITE_PIO || v == IDE_CMD_READ_PIO) st = 0x58;
    if (v == IDE_CMD_FLUSH_CACHE && df_flush) st = 0x70;
}
static void step(void)
{
    if (++w < 256) return;
    w = 0; st = --left ? 0x58 : 0x50;
    if (cmd == IDE_CMD_WRITE_PIO && lba == err_at) st = 0x51;
    lba++;
}
static UH inw(UH p) { (void)p; UH v; memcpy(&v, mem[lba] + 2 * w, 2); step(); return v; }
static void outw(UH p, UH v) { (void)p; memcpy(mem[lba] + 2 * w, &v, 2); step(); }
INT blk_ssy_register(const BLK_OPS *o) { (void)o; return 0; }
INT tm_putstring(const UB *s) { (void)s; return 0; }

static int fails;
static void check(const char *n, int ok) { printf("[x86-ide] %s %s\n", ok ? "PASS" : "FAIL", n); fails += !ok; }
int main(void)
{
    static UB a[1024], b[1024]; memset(a, 0x5A, sizeof a);
    ide_present = TRUE;
    check("write and read back two sectors", ide_write(3, 2, a) == 0 && ide_read(3, 2, b) == 0 && !memcmp(a, b, 1024));
    err_at = 4; check("an error on the last sector is returned", ide_write(3, 2, a) < 0);
    err_at = -1; df_flush = 1; check("an error of the flush is returned", ide_write(3, 1, a) < 0);
    df_flush = 0; check("the next write works again", ide_write(3, 1, a) == 0);
    slow = 1000000; check("a drive that needs seconds is waited for", ide_write(3, 1, a) == 0); slow = 0;
    dead = 1; check("a drive that stays busy is an error", ide_write(3, 1, a) < 0);
    printf("[x86-ide] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
