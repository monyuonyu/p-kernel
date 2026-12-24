/*
 *  gdt_user.h (x86)
 *  GDT ring-3 extension: user-mode code/data segments + 64-bit TSS
 *
 *  Selectors (after gdt_init_userspace()):
 *    0x20  — 32-bit user code  (DPL=3)  → CS  for ring3 tasks
 *    0x28  — 32-bit user data  (DPL=3)  → DS/ES/FS/GS/SS for ring3 tasks
 *    0x30  — 64-bit TSS        (DPL=0)  → loaded with ltr (16-byte descr.)
 *
 *  RPL-qualified selectors (with | 3):
 *    USER_CS = 0x23
 *    USER_DS = 0x2B
 *
 *  User-space memory map (addresses; the memory behind them is each
 *  program's own, see paging.h):
 *    USER_CODE_BASE  0x00400000  ELF segments loaded here  (4 MB)
 *    [heap]          0x00500000+ brk grows upward from end of BSS
 *    USER_STACK_TOP  0x01000000  user stack top           (16 MB)
 *    USER_STACK_SIZE 0x00020000  128 KB stack
 *    USER_CSTACK_BASE            16 x 4 KB below it: stacks of child tasks
 *
 *  PD[2..7] (0x400000–0xFFFFFF, 12 MB) are all U/S=1 for ring-3,
 *  giving ~10 MB of heap space between BSS end and stack.
 */
#pragma once
#include "kernel.h"

#define USER_CS     0x23    /* ring3 code selector  (0x20 | RPL3) */
#define USER_DS     0x2B    /* ring3 data selector  (0x28 | RPL3) */
#define KERN_CS     0x08    /* ring0 32-bit compat code selector   */
#define KERN_DS     0x10    /* ring0 data selector                 */
#define TSS_SEL     0x30    /* 64-bit TSS selector                 */

/* User-space process memory map */
#define USER_CODE_BASE  0x00400000UL    /* ELF loads here  (4 MB)  */
#define USER_STACK_TOP  0x01000000UL    /* stack top      (16 MB)  */
#define USER_STACK_SIZE 0x00020000UL    /* 128 KB user stack       */

/* Stacks of the tasks and handlers a program creates (syscall.c), one slot
 * each.  They sit below the main task's stack, which keeps 128 KB. */
#define USER_CSTACK_NUM   16
#define USER_CSTACK_SIZE  0x1000UL
#define USER_CSTACK_BASE  (USER_STACK_TOP - USER_STACK_SIZE \
                           - USER_CSTACK_NUM * USER_CSTACK_SIZE)

/*
 * Set up ring-3 GDT entries and 64-bit TSS.
 * Call once from usermain() before any ring-3 task is created.
 */
void gdt_init_userspace(void);

/*
 * Update TSS.RSP0 (ring-0 stack pointer used on ring3→ring0 switch).
 * Must be called before each IRET to ring-3 so that subsequent INT/trap
 * from user code finds a valid kernel stack.
 */
void gdt_set_kernel_stack(UW esp0);

/* Set GDT[8] base for user TLS (Linux musl programs).
 * After this, GS=0x43 makes gs:0 read from base. */
void gdt_set_user_tls(UW base);
#define USER_TLS_SEL  0x43u   /* GDT[8] | RPL3 */
