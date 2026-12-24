/*
 *  paging.c (x86)
 *  Per-process address-space isolation
 *
 *  The boot loader (start.S) builds a flat identity-mapped IA-32e page table:
 *    PML4[0] → PDPT[0] → PD[0..511]  each entry = n*2MB | 0x87 (P+RW+U/S+PS)
 *
 *  paging_init() strips the U/S bit from all PD entries so ring-3 cannot
 *  access kernel memory.  It saves the modified table as "kernel_cr3".
 *
 *  paging_proc_create() allocates a private PML4+PDPT+PD for each user
 *  process, copies the kernel PD (U/S=0 everywhere), then points region A
 *  at a memory slot of its own (and region B, for a Linux-style program, at
 *  its identity frames) with U/S=1.  Nothing of the kernel lies there.
 *
 *  Everywhere else VA=PA, so kernel pointers are physical addresses.
 *  See paging.h for the map.
 */

#include "paging.h"
#include "task.h"
#include "user_range.h"
#include <tmonitor.h>

/* 64-bit page table entry */
typedef unsigned long long PTE;

#define PTE_P   (1ULL << 0)   /* Present                  */
#define PTE_RW  (1ULL << 1)   /* Read/Write               */
#define PTE_US  (1ULL << 2)   /* User/Supervisor          */
#define PTE_PS  (1ULL << 7)   /* Page Size (2 MB huge)    */

#define PT_ENTRIES  512        /* entries per 4 KB table   */

/* ----------------------------------------------------------------- */
/* Page-table pool (3 tables per process, 8 processes)               */
/* ----------------------------------------------------------------- */

#define POOL_SIZE  24

static PTE  pt_pool[POOL_SIZE][PT_ENTRIES] __attribute__((aligned(4096)));
static BOOL pt_used[POOL_SIZE];

static PTE *pool_alloc(void)
{
    for (INT i = 0; i < POOL_SIZE; i++) {
        UINT im;
        DI(im);                 /* two loaders may be at it */
        BOOL mine = !pt_used[i];
        if (mine) pt_used[i] = TRUE;
        EI(im);
        if (mine) {
            for (INT j = 0; j < PT_ENTRIES; j++)
                pt_pool[i][j] = 0;
            return pt_pool[i];
        }
    }
    return NULL;
}

static void pool_free(PTE *pt)
{
    for (INT i = 0; i < POOL_SIZE; i++) {
        if (pt_pool[i] == pt) {
            pt_used[i] = FALSE;
            return;
        }
    }
}

/* ----------------------------------------------------------------- */
/* Pool observability — `dproc test` leak gate (debt wave)            */
/* Number of page-table pool slots currently in use.  Every live user */
/* process holds exactly 3 (PML4+PDPT+PD); after a full teardown the  */
/* count must return to its pre-exec baseline.                        */
/* ----------------------------------------------------------------- */

W paging_pool_used(void)
{
    W n = 0;
    for (INT i = 0; i < POOL_SIZE; i++)
        if (pt_used[i]) n++;
    return n;
}

/* ----------------------------------------------------------------- */
/* State                                                             */
/* ----------------------------------------------------------------- */

static UW kernel_cr3;
static UW task_cr3_table[PAGING_MAX_TASKS];
static UW task_brk_table[PAGING_MAX_TASKS];   /* per-task heap end (brk) */

/* ----------------------------------------------------------------- */
/* paging_init                                                       */
/* ----------------------------------------------------------------- */

void paging_init(void)
{
    INT i;

    /* Initialise pool and per-task table */
    for (i = 0; i < POOL_SIZE;         i++) pt_used[i]          = FALSE;
    for (i = 0; i < PAGING_MAX_TASKS;  i++) task_cr3_table[i]   = 0;
    for (i = 0; i < PAGING_MAX_TASKS;  i++) task_brk_table[i]   = 0;

    /* Read current CR3 (= &pml4_table, set by start.S) */
    UW cr3;
    asm volatile("movl %%cr3, %0" : "=r"(cr3));
    kernel_cr3 = cr3;

    /* Walk PML4[0] → PDPT[0] → PD and clear U/S from every present entry */
    PTE *pml4 = (PTE *)(UW)(cr3       & ~0xFFFUL);
    PTE *pdpt = (PTE *)(UW)((UW)(pml4[0]) & ~0xFFFUL);
    PTE *pd   = (PTE *)(UW)((UW)(pdpt[0]) & ~0xFFFUL);

    for (i = 0; i < PT_ENTRIES; i++) {
        if (pd[i] & PTE_P)
            pd[i] &= ~PTE_US;
    }

    /* Strip U/S from upper levels as well (defence in depth) */
    pml4[0] &= ~PTE_US;
    pdpt[0]  &= ~PTE_US;

    /* Flush TLB */
    asm volatile("movl %0, %%cr3" :: "r"(cr3) : "memory");

    tm_putstring((UB *)"[paging] kernel CR3 ready (ring-3 kernel access denied)\r\n");
}

/* ----------------------------------------------------------------- */
/* Memory of the programs                                            */
/* ----------------------------------------------------------------- */

#define RA_SIZE     (USER_RA_HI - USER_RA_LO)       /* 12 MB = 6 huge pages */
#define RB_SIZE     (USER_RB_HI - USER_RB_LO)
#define SLOT_NUM    6
#define SLOT1_BASE  0x04000000UL        /* = X86_SYSTEMAREA_END, 2 MB aligned */
_Static_assert(X86_SYSTEMAREA_END <= SLOT1_BASE, "kernel heap in the user slots");
_Static_assert(SLOT1_BASE + (SLOT_NUM - 1) * RA_SIZE <= USER_RB_LO, "slots reach region B");

IMPORT int memory_usable(unsigned int base, unsigned int length);   /* boot/x86/memory.c */

static UW slot_cr3[SLOT_NUM];           /* program in the slot, 0 = free */
static UW region_b_cr3;                 /* the Linux-style program, 0 = none */
#define CR3_TAKEN   1UL                 /* reserved, tables not ready yet */

static UW slot_base(INT i)
{
    return i == 0 ? USER_RA_LO : SLOT1_BASE + (UW)(i - 1) * RA_SIZE;
}

/* Take a slot; -1 = none.  Without a memory map only the identity slot. */
static INT slot_take(void)
{
    for (INT i = 0; i < SLOT_NUM; i++) {
        if (i > 0 && memory_usable(slot_base(i), RA_SIZE) != 1) continue;
        UINT im;
        DI(im);
        BOOL mine = slot_cr3[i] == 0;
        if (mine) slot_cr3[i] = CR3_TAKEN;
        EI(im);
        if (mine) return i;
    }
    return -1;
}

static void mem_zero(UW base, UW size)
{
    void *p = (void *)base;
    UW    n = size / 4;
    asm volatile("cld; rep stosl" : "+D"(p), "+c"(n) : "a"(0) : "memory");
}

static INT slot_of(UW cr3)
{
    for (INT i = 0; i < SLOT_NUM; i++) if (slot_cr3[i] == cr3) return i;
    return -1;
}

/* ----------------------------------------------------------------- */
/* paging_proc_create                                                */
/* ----------------------------------------------------------------- */

UW paging_proc_create(BOOL linux_abi)
{
    if (linux_abi) {
        if (memory_usable(USER_RB_LO, RB_SIZE) == 0) {
            tm_putstring((UB *)"[paging] no memory at 0x08000000-0x08FFFFFF (Linux ELF)\r\n");
            return 0;
        }
        UINT im;
        DI(im);
        BOOL mine = region_b_cr3 == 0;
        if (mine) region_b_cr3 = CR3_TAKEN;
        EI(im);
        if (!mine) {
            tm_putstring((UB *)"[paging] another Linux ELF is running, only one fits\r\n");
            return 0;
        }
    }
    INT slot = slot_take();
    if (slot < 0) {
        tm_putstring((UB *)"[paging] no free memory slot: too many programs running\r\n");
        if (linux_abi) region_b_cr3 = 0;
        return 0;
    }

    PTE *proc_pml4 = pool_alloc();
    PTE *proc_pdpt = pool_alloc();
    PTE *proc_pd   = pool_alloc();

    if (!proc_pml4 || !proc_pdpt || !proc_pd) {
        tm_putstring((UB *)"[paging] page table pool exhausted\r\n");
        if (proc_pml4) pool_free(proc_pml4);
        if (proc_pdpt) pool_free(proc_pdpt);
        if (proc_pd)   pool_free(proc_pd);
        slot_cr3[slot] = 0;
        if (linux_abi) region_b_cr3 = 0;
        return 0;
    }

    /* Copy kernel PD (all U/S=0) into the new process PD */
    {
        PTE *kpml4 = (PTE *)(UW)(kernel_cr3       & ~0xFFFUL);
        PTE *kpdpt = (PTE *)(UW)((UW)(kpml4[0])   & ~0xFFFUL);
        PTE *kpd   = (PTE *)(UW)((UW)(kpdpt[0])   & ~0xFFFUL);
        for (INT i = 0; i < PT_ENTRIES; i++)
            proc_pd[i] = kpd[i];
    }

    /* Region A: native ELFs (user.ld at 0x400000), and the stacks of all
     * programs, the Linux-style ones too */
    for (UW off = 0; off < RA_SIZE; off += 0x200000UL)
        proc_pd[(USER_RA_LO + off) >> 21] = (PTE)(slot_base(slot) + off)
                                            | PTE_P | PTE_RW | PTE_US | PTE_PS;

    /* Region B: Linux standard load address (0x08048000), text/data/heap */
    if (linux_abi)
        for (UW va = USER_RB_LO; va < USER_RB_HI; va += 0x200000UL)
            proc_pd[va >> 21] = (PTE)va | PTE_P | PTE_RW | PTE_US | PTE_PS;

    /* Wire up PDPT and PML4 with U/S=1 so the MMU can walk them */
    proc_pdpt[0] = (PTE)(UW)proc_pd   | PTE_P | PTE_RW | PTE_US;
    proc_pml4[0] = (PTE)(UW)proc_pdpt | PTE_P | PTE_RW | PTE_US;

    /* Nothing of the program that had the memory before */
    mem_zero(slot_base(slot), RA_SIZE);
    if (linux_abi) mem_zero(USER_RB_LO, RB_SIZE);

    UW cr3 = (UW)proc_pml4;     /* page tables lie where VA = PA */
    slot_cr3[slot] = cr3;
    if (linux_abi) region_b_cr3 = cr3;
    return cr3;
}

void *paging_proc_kaddr(UW cr3, UW va)
{
    if (va >= USER_RA_LO && va < USER_RA_HI) {
        INT slot = slot_of(cr3);
        return slot < 0 ? NULL : (void *)(slot_base(slot) + (va - USER_RA_LO));
    }
    if (va >= USER_RB_LO && va < USER_RB_HI && region_b_cr3 == cr3)
        return (void *)va;
    return NULL;
}

BOOL paging_region_b_ok(void)
{
    UW cr3 = paging_get_task_cr3(knl_ctxtsk->tskid);
    return cr3 == kernel_cr3 || cr3 == region_b_cr3;
}

/* ----------------------------------------------------------------- */
/* paging_proc_destroy                                               */
/* ----------------------------------------------------------------- */

void paging_proc_destroy(UW cr3)
{
    if (!cr3 || cr3 == kernel_cr3) return;

    /* First nobody may load it any more: the dispatcher takes the CR3 from
     * the table, and the running task can be one of the program's. */
    for (INT i = 0; i < PAGING_MAX_TASKS; i++)
        if (task_cr3_table[i] == cr3) task_cr3_table[i] = 0;
    UW now;
    asm volatile("movl %%cr3, %0" : "=r"(now));
    if (now == cr3) paging_switch(kernel_cr3);

    PTE *proc_pml4 = (PTE *)(UW)(cr3                  & ~0xFFFUL);
    PTE *proc_pdpt = (PTE *)(UW)((UW)(proc_pml4[0])   & ~0xFFFUL);
    PTE *proc_pd   = (PTE *)(UW)((UW)(proc_pdpt[0])   & ~0xFFFUL);

    INT slot = slot_of(cr3);
    if (slot >= 0) slot_cr3[slot] = 0;
    if (region_b_cr3 == cr3) region_b_cr3 = 0;

    pool_free(proc_pd);
    pool_free(proc_pdpt);
    pool_free(proc_pml4);
}

/* ----------------------------------------------------------------- */
/* Dispatcher hooks — dispatch.S, interrupts disabled                */
/* ----------------------------------------------------------------- */

/* FS and GS of a program: the kernel does not touch them, so they stay in the
 * registers and have to be switched with it.  GS is the TLS selector in a
 * Linux-style program and USER_DS in the others. */
static UH user_fs[PAGING_MAX_TASKS];
static UH user_gs[PAGING_MAX_TASKS];

void knl_user_save_ctx(TCB *tcb)
{
    ID tid = tcb->tskid;
    if (tid < 1 || tid >= PAGING_MAX_TASKS || !task_cr3_table[tid]) return;
    asm volatile("movw %%fs, %0" : "=m"(user_fs[tid]));
    asm volatile("movw %%gs, %0" : "=m"(user_gs[tid]));
}

void knl_user_restore_ctx(TCB *tcb)
{
    if (!kernel_cr3) return;            /* before paging_init() */
    ID tid  = tcb->tskid;
    UW next = paging_get_task_cr3(tid), now;
    asm volatile("movl %%cr3, %0" : "=r"(now));
    if (next != now) paging_switch(next);
    if (next != kernel_cr3) {
        asm volatile("movw %0, %%fs" :: "m"(user_fs[tid]));
        asm volatile("movw %0, %%gs" :: "m"(user_gs[tid]));
    }
}

/* ----------------------------------------------------------------- */
/* Per-task CR3 registry                                             */
/* ----------------------------------------------------------------- */

void paging_set_task_cr3(ID tid, UW cr3)
{
    if (tid >= 1 && tid < PAGING_MAX_TASKS) {
        user_fs[tid] = user_gs[tid] = 0;    /* user_exec() loads them */
        task_cr3_table[tid] = cr3;
    }
}

UW paging_get_task_cr3(ID tid)
{
    if (tid >= 1 && tid < PAGING_MAX_TASKS && task_cr3_table[tid])
        return task_cr3_table[tid];
    return kernel_cr3;
}

UW paging_get_kernel_cr3(void) { return kernel_cr3; }

/* ----------------------------------------------------------------- */
/* Per-task brk (heap end) registry — used by SYS_BRK (Linux #45)  */
/* ----------------------------------------------------------------- */

void paging_set_task_brk(ID tid, UW brk)
{
    if (tid >= 1 && tid < PAGING_MAX_TASKS)
        task_brk_table[tid] = brk;
}

UW paging_get_task_brk(ID tid)
{
    if (tid >= 1 && tid < PAGING_MAX_TASKS)
        return task_brk_table[tid];
    return 0;
}
