/*
 *  paging.h (x86)
 *  Per-process address-space isolation using IA-32e 2MB huge-page tables
 *
 *  Memory layout (2MB huge pages):
 *    PD[0]  0x000000–0x1FFFFF  legacy/BIOS + kernel image  U/S=0  kernel only
 *    PD[1]  0x200000–0x3FFFFF  (room for the image)        U/S=0  kernel only
 *    PD[2..7]   0x400000–0xFFFFFF    user region A         U/S=1  in proc CR3
 *    PD[8..31]  0x1000000–0x3FFFFFF  kernel .bss + heap    U/S=0  kernel only
 *    PD[32..61] 0x4000000–0x7BFFFFF  memory slots 1..5     U/S=0  kernel only
 *    PD[64..71] 0x8000000–0x8FFFFFF  user region B         U/S=1  in the CR3 of
 *                                     the one Linux-style program
 *
 *  The kernel's CR3 maps VA == PA.  In the CR3 of a program region A leads to
 *  a 12 MB slot of its own: slot 0 is the identity one (linker.ld keeps the
 *  kernel out of it), slots 1..5 lie above the kernel heap and are used when
 *  the memory map of the boot loader has that RAM.  So programs share
 *  addresses, never memory.  Region B exists once: one Linux-style program.
 *
 *  The dispatcher loads the CR3 of the task it enters (knl_user_restore_ctx).
 *  A user address therefore means the right memory only in a task of its own
 *  program: kernel code must not keep one for another task to follow.  The
 *  loader writes a program's memory through paging_proc_kaddr().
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
 *   A new address space for a user program: page tables, a zeroed memory slot
 *   for region A and, with linux_abi, region B (zeroed).
 *   Returns the physical address of the new PML4 (= process CR3), or 0 after
 *   printing why not; nothing has been written to user memory then.
 */
UW paging_proc_create(BOOL linux_abi);

/* Kernel address of a user address (region A or B) in that address space,
 * contiguous up to the end of the region. */
void *paging_proc_kaddr(UW cr3, UW va);

/* May the calling task use region B?  Its program is the Linux-style one,
 * or it is a kernel task (`ring3 iso`). */
BOOL paging_region_b_ok(void);

/*
 * paging_proc_destroy()
 *   Return the three page tables allocated by paging_proc_create() to
 *   the internal pool and free the memory.  Every task that still has this
 *   CR3 gets the kernel's, the running one at once.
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
