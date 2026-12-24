/*
 *  paging.h (x86)
 *  Per-process address-space isolation using IA-32e 2MB huge-page tables
 *
 *  Memory layout (2MB huge pages):
 *    PD[0]  0x000000–0x1FFFFF  legacy/BIOS + kernel image  U/S=0  kernel only
 *    PD[1]  0x200000–0x3FFFFF  (room for the image)        U/S=0  kernel only
 *    PD[2..7]   0x400000–0xFFFFFF    user region A         U/S=1  in proc CR3
 *    PD[8..31]  0x1000000–0x3FFFFFF  kernel .bss + heap    U/S=0  kernel only
 *    PD[64..71] 0x8000000–0x8FFFFFF  user region B         U/S=1  in proc CR3
 *
 *  VA == PA, so a user region must hold nothing of the kernel: linker.ld
 *  puts .bss (and with it the heap) above region A.
 *  User ELF is linked at 0x400000 (user.ld), its stack ends at
 *  USER_STACK_TOP (gdt_user.h).
 */
#pragma once
#include "kernel.h"

/* Maximum number of task IDs tracked */
#define PAGING_MAX_TASKS  129

/*
 * paging_init()
 *   Strip U/S from all PD entries in the boot page tables so ring-3
 *   cannot access kernel memory.  Call once from usermain() before any
 *   ring-3 task is created.  Saves the result as the "kernel CR3".
 */
void paging_init(void);

/*
 * paging_proc_create()
 *   Allocate a new set of page tables for a user process.
 *   Copies the kernel PD (all U/S=0) and grants U/S=1 for the two
 *   user regions so the user ELF code, heap and stack are accessible from
 *   ring-3.
 *   Returns the physical address of the new PML4 (= process CR3),
 *   or 0 on allocation failure.
 */
UW paging_proc_create(void);

/*
 * paging_proc_destroy()
 *   Return the three page tables allocated by paging_proc_create() to
 *   the internal pool.  The caller must have already switched back to
 *   the kernel CR3 before calling this.
 */
void paging_proc_destroy(UW cr3);

/* Per-task CR3 registry */
void paging_set_task_cr3(ID tid, UW cr3);
UW   paging_get_task_cr3(ID tid);   /* returns kernel_cr3 if tid unknown */

/* Returns the kernel CR3 established by paging_init() */
UW paging_get_kernel_cr3(void);

/*
 * paging_pool_used()
 *   Observability for the `dproc test` leak gate: number of page-table
 *   pool slots currently allocated.  3 per live user process.
 */
W paging_pool_used(void);

/* Per-task brk (heap end) — used by SYS_BRK (Linux syscall #45) */
void paging_set_task_brk(ID tid, UW brk);
UW   paging_get_task_brk(ID tid);

/* Reload CR3 — flushes the entire TLB */
static inline void paging_switch(UW cr3)
{
    asm volatile("movl %0, %%cr3" :: "r"(cr3) : "memory");
}
