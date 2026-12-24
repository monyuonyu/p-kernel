/*
 *  syscall.c (x86)
 *  System call handler — INT 0x80 dispatcher
 *
 *  Syscalls:
 *    POSIX-compatible file I/O  (1, 3-10)
 *    T-Kernel native API        (0x100+)
 */

#include "kernel.h"
#include "task.h"
#include "p_syscall.h"
#include "netstack.h"
#include "net_ssy.h"
#include "fs_ssy.h"
#include "vfs.h"
#include "ai_kernel.h"
#include "paging.h"
#include "fpu.h"
#include "gdt_user.h"
#include "user_range.h"   /* ISO-USERPTR — user_range_ok() kernel-range guard */
#include "user_obj.h"     /* mailbox / msgbuf / pools: links in kernel memory */
#include "userspace.h"    /* user_exec */
#include "dproc.h"        /* dproc_exit_by_tid */
#include "rendezvous.h"   /* knl_get_tskid_rdvno */
#include "pk_nosw.h"
#include "kdds.h"
#include "edf.h"
#include "dtr.h"
#include "moe.h"
#include "world.h"     /* ring3-core Wave C: SYS_MIND_NOTE → world_note_firing */
#include "reflex.h"    /* ring3-core Wave C: SYS_MIND_NOTE → reflex_on_inference */
#include "drpc.h"      /* ring3-core Wave C: drpc_my_node for the reflex hook */
#include <syscall.h>       /* tk_cre_tsk, tk_sta_tsk, ... */
#include <subsystem.h>     /* SSYCB, knl_ssy_cleanup */

/* knl_svc_ientry: routes pk_para to the subsystem whose ID = fncd & 0xFF */
IMPORT ER knl_svc_ientry(void *pk_para, FN fncd);
#include <tmonitor.h>

/* idt_set_gate() lives in boot/x86/idt.c */
IMPORT void idt_set_gate(UB num, unsigned long long handler,
                          UH sel, UB flags);
#define KERNEL64_CS  0x18u

extern void syscall_isr(void);

IMPORT void sio_send_frame(const UB *buf, INT size);

/* File I/O: SYS_OPEN and SYS_CLOSE route through fs_ssy_call() so that
 * fs_ssy.c can track per-task FD ownership (cleanupfn closes leaked fds).
 * SYS_READ/WRITE/LSEEK/MKDIR/UNLINK/RENAME/READDIR go direct to VFS.
 * UDP/TCP state lives in net_ssy.c (ssid=1). */

/* ----------------------------------------------------------------- */
/* Async AI job pool (SYS_AI_SUBMIT / SYS_AI_WAIT)                  */
/* ----------------------------------------------------------------- */
#define USR_AI_MAX  4

typedef struct {
    UB   in_use;
    ID   proc;      /* main task of the program that submitted it    */
    ID   jid;       /* kernel AI job ID                              */
    ID   in_tid;    /* input  tensor (4-byte int8 FLAT)             */
    ID   out_tid;   /* output tensor (1-byte int8 = class)          */
} USR_AI_JOB;

static USR_AI_JOB usr_ai[USR_AI_MAX];

/* ----------------------------------------------------------------- */
/* stdin relay buffer (SYS_READ fd=0)                               */
/*                                                                   */
/* When a user ELF is executing, shell_task forwards each serial     */
/* character to stdin_feed().  SYS_READ(fd=0) waits on stdin_sem    */
/* and copies bytes out of the ring buffer.                          */
/* SYS_EXIT signals stdin_exit_sem to unblock the relay loop.       */
/* ----------------------------------------------------------------- */
#define STDIN_BUFSZ  256

static ID   stdin_sem;         /* count = bytes available in ring buffer */
static ID   stdin_exit_sem;    /* signalled once when user ELF calls SYS_EXIT */
static BOOL stdin_active;      /* TRUE while a user ELF is running         */
static ID   stdin_proc;        /* the program that has the console         */
static UB   stdin_rbuf[STDIN_BUFSZ];
static volatile UB stdin_wptr; /* next write index (wraps at 256)          */
static volatile UB stdin_rptr; /* next read  index (wraps at 256)          */

/* Called from shell.c before elf_exec() */
void stdin_activate(void)
{
    /* Drain any stale semaphore tokens */
    while (tk_wai_sem(stdin_sem,      1, TMO_POL) == E_OK) {}
    while (tk_wai_sem(stdin_exit_sem, 1, TMO_POL) == E_OK) {}
    stdin_wptr = 0;
    stdin_rptr = 0;
    stdin_proc = 0;
    stdin_active = TRUE;
}

/* Called from shell.c with the tid elf_exec() returned, before it waits (the
 * program has a lower priority than the shell, so it has not run yet) */
void stdin_attach(ID tid) { stdin_proc = tid; }

/* Called from shell.c on elf_exec() failure */
void stdin_deactivate(void) { stdin_active = FALSE; }

/* Called from shell.c relay loop to push one serial char into stdin */
void stdin_feed(UB c)
{
    if (!stdin_active) return;
    stdin_rbuf[stdin_wptr++] = c;   /* wptr wraps naturally (UB, 256) */
    tk_sig_sem(stdin_sem, 1);
}

/* Returns the exit semaphore ID so shell.c can poll it */
ID stdin_get_exit_sem(void) { return stdin_exit_sem; }

/* ----------------------------------------------------------------- */
/* ring3-core Wave B — user-process unwind (shared by SYS_EXIT and   */
/* the ring-3 fault reap)                                            */
/*                                                                   */
/* user_last_exit is the gate-1 class channel: core_moe.elf passes   */
/* the class it received from SYS_INFER back as its SYS_EXIT code,   */
/* so the value makes the full round trip                            */
/*   kernel moe_infer → ring3 EAX → user code → SYS_EXIT(arg0) →    */
/*   here → shell `ring3 test` (via user_last_exit_code()).          */
/* The shell verb therefore cannot be greened by a kernel-side       */
/* recording alone — the ring-3 task must really have run and        */
/* returned the value.                                               */
/* ----------------------------------------------------------------- */
ID          user_proc_of(ID tid);               /* defined below */
static void user_child_forget(ID tid);
static void user_kill_task(ID tid, BOOL del);

#define USER_EXIT_NONE   (-9999)   /* no user task has exited yet     */
#define USER_EXIT_FAULT  (-86)     /* task was reaped by a ring3 fault */

static W user_last_exit = USER_EXIT_NONE;

W user_last_exit_code(void) { return user_last_exit; }

/* Only of the program the shell waits for, not of a resident one */
static void user_note_exit(W code)
{
    if (user_proc_of(knl_ctxtsk->tskid) == stdin_proc) user_last_exit = code;
}

/* Context-independent teardown of a user process's kernel-side
 * resources: subsystem cleanup (sockets, fds), shell-relay unblock,
 * page-table destroy, FPU slot reset.
 *
 * Debt wave (RING3-B follow-up): this is the part of the old
 * user_proc_unwind() that does NOT need to run in the victim's own
 * context, factored out so the KILLER (dproc_kill_by_name) can call
 * it on a foreign task.  Contract: when called on a foreign tid the
 * victim must already be stopped (tk_ter_tsk'd) — on this UP kernel
 * the shell/killer outprioritises the launcher tasks, so the victim
 * is never mid-run here.
 *
 * The running task can be one of the victim's own (SYS_EXIT, a fault, a
 * child that ends the program): paging_proc_destroy() moves it to the
 * kernel CR3 before the tables and the memory are free for the next
 * exec.                                                              */
static void user_children_teardown(ID proc);
static void pipe_teardown(ID proc);
static void usr_ai_teardown(ID proc);

void user_proc_teardown(ID tid)
{
    /* First stop everything else that still runs the program's code */
    user_children_teardown(tid);
    pipe_teardown(tid);
    usr_ai_teardown(tid);
    user_obj_teardown(tid);
    /* Release subsystem resources (sockets, fds, etc.) */
    knl_ssy_cleanup(tid);
    /* KDDS-HANDLE-LEAK fix (wave-56): close any K-DDS topic handles the
     * dying task opened via SYS_TOPIC_OPEN (e.g. infer_d.elf's ai/req +
     * ai/rsp).  Without this, every kill/respawn of a ring3 daemon leaked
     * its handles; sustained `dproc churn` exhausted KDDS_HANDLE_MAX
     * ("cannot open ai/rsp") -> downstream #DE.  owner==0 kernel-internal
     * handles (dproc/dkva/world/...) are untouched: a real tid is >=1. */
#ifndef KDDS_LEAK_DISEASE_CONTROL    /* matched-control build: omit the cure */
    kdds_close_by_owner(tid);
#endif
    /* Free page tables and memory (no-op for a task without its own) */
    paging_proc_destroy(paging_get_task_cr3(tid));
    /* Drop the per-task FPU image: a reused tid starts clean */
    fpu_task_reset(tid);
    /* Unblock the shell relay loop — last: the shell outranks us and may
     * load the next program as soon as it is signalled.  Not for a resident
     * program that ends while another one has the console. */
    if (stdin_active && stdin_proc == tid) {
        stdin_active = FALSE;
        tk_sig_sem(stdin_exit_sem, 1);
    }
}

/* Common tail of SYS_EXIT: full teardown, then exit the task.
 * Runs in the VICTIM's own context (syscall or fault-reap path).
 * When a child task (SYS_TK_CRE_TSK) exits or faults here, the whole
 * program ends, its main task included.
 * The task is deleted, not just ended: a DORMANT task nobody deletes
 * keeps its TCB and kernel stack for ever.
 * NEVER returns (tk_exd_tsk dispatches the next task).              */
static void user_proc_unwind(void)
{
    ID cur  = knl_ctxtsk->tskid;
    ID proc = user_proc_of(cur);

    /* EXITED also for spawn / guard / init.rc programs: a row left RUNNING
     * keeps its slot and is started again when this node dies. */
    dproc_exit_by_tid(proc);
    if (proc != cur) user_kill_task(proc, FALSE);
    user_proc_teardown(proc);
    if (proc != cur) {
        tk_del_tsk(proc);
        user_child_forget(cur);
    }
    tk_exd_tsk();
}

/* Called from exception_handler (boot/x86/idt.c) when a fault came
 * from CS=USER_CS (ring 3): terminate the offending user task via the
 * exact SYS_EXIT unwind and return control to the scheduler.  The
 * kernel survives; the caller's (dead) exception frame is abandoned
 * with the task.  NEVER returns.
 *
 * Honest bound (ring3-core.md II.4): this slice's crash binary faults
 * in PURE USER CODE.  A fault *inside* a syscall (kernel lock held,
 * half-written p-fs block) is NOT handled here — that is a later
 * wave's problem (the existing fs_ssy cleanupfn path is the model). */
void user_fault_reap(void)
{
    user_note_exit(USER_EXIT_FAULT);
    user_proc_unwind();
    /* NOTREACHED */
}

/* TCP handle table has moved to net_ssy.c */

/* ----------------------------------------------------------------- */
/* Pipe table (SYS_PIPE)                                             */
/*                                                                   */
/* POSIX pipe fd numbering:                                          */
/*   read  end = PIPE_FD_BASE + 2*i                                  */
/*   write end = PIPE_FD_BASE + 2*i + 1                              */
/*                                                                   */
/* SYS_READ / SYS_WRITE check IS_PIPE_FD before routing to VFS.     */
/* ----------------------------------------------------------------- */
#define PIPE_MAX      4
#define PIPE_BUFSZ    256
#define PIPE_FD_BASE  32   /* fd 32..39: pipe fds */

typedef struct {
    BOOL in_use;
    ID   proc;              /* main task of the program that made it */
    UW   gen;               /* new for every pipe: tells a reused slot */
    ID   sem_data;          /* count = bytes available to read */
    ID   sem_space;         /* count = free bytes in buffer    */
    UB   buf[PIPE_BUFSZ];
    volatile UB wptr;       /* next write index (wraps at 256) */
    volatile UB rptr;       /* next read  index (wraps at 256) */
    volatile UH count;      /* bytes in the buffer */
    BOOL write_end_open;    /* FALSE after write end closed (= EOF) */
    BOOL read_end_open;     /* FALSE after read end closed */
} PIPE_SLOT;

static PIPE_SLOT pipes[PIPE_MAX];
static UW        pipe_gen;

#define IS_PIPE_FD(fd)     ((fd) >= PIPE_FD_BASE && (fd) < PIPE_FD_BASE + PIPE_MAX*2)
#define PIPE_IDX(fd)       (((fd) - PIPE_FD_BASE) / 2)
#define IS_PIPE_WRITE(fd)  (((fd) - PIPE_FD_BASE) % 2 == 1)

/* Made by the caller's program? */
static BOOL pipe_mine(INT pi)
{
    return pipes[pi].in_use &&
           pipes[pi].proc == user_proc_of(knl_ctxtsk->tskid);
}

/* A token of sem_data / sem_space normally stands for one byte.  Closing
 * one end posts one extra token to wake a waiter on the other end; it
 * finds no byte (no space) behind it, passes the token on and gives up. */
static W pipe_write(INT pi, const UB *buf, W len)
{
    PIPE_SLOT *p = &pipes[pi];
    if (!pipe_mine(pi) || !p->write_end_open) return -1;
    UW gen = p->gen;
    W  n   = 0;
    while (n < len) {
        if (!p->read_end_open) break;
        if (tk_wai_sem(p->sem_space, 1, TMO_FEVR) != E_OK) break;
        if (!p->in_use || p->gen != gen) break;       /* pipe is gone */
        if (!p->read_end_open) { tk_sig_sem(p->sem_space, 1); break; }
        PK_NOSW_ENTER();
        p->buf[p->wptr++] = buf[n++];
        p->count++;
        PK_NOSW_LEAVE();
        tk_sig_sem(p->sem_data, 1);
    }
    return (n == 0 && len > 0) ? -1 : n;
}

static W pipe_read(INT pi, UB *buf, W len)
{
    PIPE_SLOT *p = &pipes[pi];
    if (!pipe_mine(pi) || !p->read_end_open) return -1;
    UW gen = p->gen;
    W  n   = 0;
    while (n < len) {
        if (tk_wai_sem(p->sem_data, 1, TMO_POL) != E_OK) {
            if (n > 0 || !p->write_end_open) break;   /* what we have / EOF */
            if (tk_wai_sem(p->sem_data, 1, TMO_FEVR) != E_OK) break;
        }
        if (!p->in_use || p->gen != gen) break;       /* pipe is gone */
        PK_NOSW_ENTER();
        BOOL got = p->count > 0;
        if (got) { buf[n++] = p->buf[p->rptr++]; p->count--; }
        PK_NOSW_LEAVE();
        if (!got) { tk_sig_sem(p->sem_data, 1); break; }  /* EOF token */
        tk_sig_sem(p->sem_space, 1);
    }
    return n;
}

/* Close one end (or both); the slot and its semaphores go with the last */
static W pipe_close(INT pi, BOOL wr_end, BOOL rd_end)
{
    PIPE_SLOT *p = &pipes[pi];
    if (!p->in_use) return -1;
    if (wr_end && !rd_end && !p->write_end_open) return -1;
    if (rd_end && !wr_end && !p->read_end_open)  return -1;
    PK_NOSW_ENTER();
    if (wr_end && p->write_end_open) {
        p->write_end_open = FALSE;
        tk_sig_sem(p->sem_data, 1);
    }
    if (rd_end && p->read_end_open) {
        p->read_end_open = FALSE;
        tk_sig_sem(p->sem_space, 1);
    }
    if (!p->write_end_open && !p->read_end_open) {
        tk_del_sem(p->sem_data);
        tk_del_sem(p->sem_space);
        p->in_use = FALSE;
    }
    PK_NOSW_LEAVE();
    return 0;
}

static void pipe_teardown(ID proc)
{
    for (INT i = 0; i < PIPE_MAX; i++)
        if (pipes[i].in_use && pipes[i].proc == proc)
            pipe_close(i, TRUE, TRUE);
}

/* The program is over: take back AI jobs nobody waited for */
static void usr_ai_free(INT slot)
{
    tk_del_ai_job(usr_ai[slot].jid);
    /* output first: the tensor pool takes data back from its end */
    tk_del_tensor(usr_ai[slot].out_tid);
    tk_del_tensor(usr_ai[slot].in_tid);
    usr_ai[slot].in_use = 0;
}

static void usr_ai_teardown(ID proc)
{
    for (INT i = 0; i < USR_AI_MAX; i++) {
        if (!usr_ai[i].in_use || usr_ai[i].proc != proc) continue;
        tk_wai_ai_job(usr_ai[i].jid, 1000);   /* the worker writes into them */
        usr_ai_free(i);
    }
}

/* ----------------------------------------------------------------- */
/* Tasks and handlers created by ring-3 programs                     */
/*                                                                   */
/* The function address comes from the program, so it is entered in   */
/* ring 3 only: every one gets a kernel task (own kernel stack) that  */
/* IRETs to it with a stack in the program's memory and the program's */
/* page tables.  Calling it straight from the kernel would run user   */
/* code in ring 0.                                                    */
/*                                                                   */
/* Cyclic / alarm handlers: the kernel handler only starts such a     */
/* task (priority USR_HDR_PRI, above the program's own tasks).  If    */
/* the previous run is not over yet, that activation is dropped.      */
/*                                                                   */
/* A slot lives as long as the task exists (tk_del_tsk, tk_exd_tsk or */
/* the end of the program), so an ended task can be started again.    */
/* ----------------------------------------------------------------- */
#define USR_TASK_MAX   USER_CSTACK_NUM
#define USR_HDR_PRI    1

enum { UC_FREE = 0, UC_TASK, UC_CYC, UC_ALM, UC_ORPHAN };

typedef struct {
    UB    kind;
    ID    tskid;        /* kernel task ID                             */
    ID    proc;         /* main task of the program                   */
    ID    hid;          /* UC_CYC / UC_ALM: kernel handler ID          */
    UW    entry;        /* ring-3 function                            */
    void *exinf;
} USR_TASK_CTX;

static USR_TASK_CTX usr_ctx[USR_TASK_MAX];

static USR_TASK_CTX *user_child(ID tid)
{
    for (INT i = 0; i < USR_TASK_MAX; i++)
        if (usr_ctx[i].kind != UC_FREE && usr_ctx[i].tskid == tid)
            return &usr_ctx[i];
    return NULL;
}

/* Main task of the program `tid` belongs to */
ID user_proc_of(ID tid)
{
    USR_TASK_CTX *c = user_child(tid);
    return c ? c->proc : tid;
}

/* Is this a task of the caller's program (TSK_SELF, its main task, a child)? */
static BOOL user_own_task(ID tid)
{
    return tid == TSK_SELF ||
           user_proc_of(tid) == user_proc_of(knl_ctxtsk->tskid);
}

/* A topic handle opened by the caller's program (the kernel's have owner 0) */
static BOOL user_own_topic(W h)
{
    return h >= 0 && h < KDDS_HANDLE_MAX && kdds_handles[h].open &&
           kdds_handles[h].owner > 0 && user_own_task(kdds_handles[h].owner);
}

/*
 * A system call on an ID the program gave: only on what the program itself
 * created.  IDs are small numbers, so without this a program could delete the
 * kernel's semaphores or suspend its tasks.  Refused IDs do not exist for the
 * caller (E_NOEXS).  Check and call are one no-switch region: another task of
 * the program must not delete the object (and the kernel reuse the ID) in
 * between; a call that waits lets the others run as usual.
 */
#define ON_OWN(ok, call)                                                    \
    ({ W r_ = (W)E_NOEXS;                                                   \
       PK_NOSW_ENTER();                                                     \
       if (ok) r_ = (W)(call);                                              \
       PK_NOSW_LEAVE();                                                     \
       r_; })
#define ON_OBJ(kind, id, call)  ON_OWN(user_obj_mine(kind, (ID)(id)), call)
#define ON_TASK(tid, call)      ON_OWN(user_own_task((ID)(tid)), call)

/* Create an object and record its owner in one piece */
#define NEW_OBJ(kind, call)                                                 \
    ({ PK_NOSW_ENTER();                                                     \
       W r_ = user_obj_own(kind, user_proc_of(knl_ctxtsk->tskid), call);    \
       PK_NOSW_LEAVE();                                                     \
       r_; })

/* The caller's own child, not a handler task */
static USR_TASK_CTX *user_own_child(ID tid)
{
    USR_TASK_CTX *c = user_child(tid);
    return (c && c->kind == UC_TASK &&
            c->proc == user_proc_of(knl_ctxtsk->tskid)) ? c : NULL;
}

/* Kernel side of a child task: build the call frame, go to ring 3 */
static void user_child_main(INT stacd, void *exinf)
{
    USR_TASK_CTX *c = (USR_TASK_CTX *)exinf;
    UW top = USER_CSTACK_BASE + ((UW)(c - usr_ctx) + 1) * USER_CSTACK_SIZE;

    /* A task function may simply return: it returns to these bytes */
    static const UB ret_stub[] = {
        0xB8, SYS_TK_EXT_TSK & 0xFF, SYS_TK_EXT_TSK >> 8, 0, 0, /* mov $nr,%eax */
        0xCD, 0x80,                                             /* int $0x80    */
        0xEB, 0xFE                                              /* jmp .        */
    };
    UB *stub = (UB *)(top - 16);
    for (UINT i = 0; i < sizeof(ret_stub); i++) stub[i] = ret_stub[i];

    UW *sp = (UW *)(top - 36);      /* 16-byte aligned call, as the ABI asks */
    sp[0] = (UW)stub;
    sp[1] = (UW)stacd;
    sp[2] = (UW)c->exinf;
    user_exec(c->entry, (UW)sp, USER_DS);   /* does not return */
}

/* What a task that ends leaves behind apart from its slot */
static void user_child_cleanup(ID tid)
{
    knl_ssy_cleanup(tid);           /* sockets, fds */
#ifndef KDDS_LEAK_DISEASE_CONTROL
    kdds_close_by_owner(tid);
#endif
}

static void user_child_forget(ID tid)
{
    USR_TASK_CTX *c = user_child(tid);
    user_child_cleanup(tid);
    paging_set_task_cr3(tid, 0);    /* borrowed from the main task */
    if (c) c->kind = UC_FREE;
}

/* Stop a task that is not the caller, and delete it if asked to */
static void user_kill_task(ID tid, BOOL del)
{
    for (INT i = 0; i < 100; i++) {
        ER er = tk_ter_tsk(tid);
        if (del) er = tk_del_tsk(tid);
        if (er != E_OBJ) return;
        T_RTSK r;
        if (!del && tk_ref_tsk(tid, &r) == E_OK && r.tskstat == TTS_DMT) return;
        tk_dly_tsk(10);     /* it holds a kernel object lock: let it finish */
    }
}

static ID user_child_create(UB kind, UW entry, void *exinf, INT pri)
{
    USR_TASK_CTX *c = NULL;
    ID proc = user_proc_of(knl_ctxtsk->tskid);

    if (!user_range_ok((const void *)entry, 1)) return (ID)-1;

    PK_NOSW_ENTER();
    for (INT i = 0; i < USR_TASK_MAX; i++) {
        if (usr_ctx[i].kind == UC_FREE) {
            c = &usr_ctx[i];
            c->kind  = kind;
            c->tskid = 0;           /* no task yet */
            c->hid   = 0;
            c->proc  = proc;
            break;
        }
    }
    PK_NOSW_LEAVE();
    if (!c) return (ID)-1;
    c->entry = entry;
    c->exinf = exinf;

    T_CTSK ctsk;
    ctsk.exinf   = c;
    ctsk.tskatr  = TA_HLNG | TA_RNG0;   /* starts ring0, IRETs to ring3 */
    ctsk.task    = user_child_main;
    ctsk.itskpri = (PRI)pri;
    ctsk.stksz   = 8192;                /* kernel stack, as in elf_exec */
    ctsk.bufptr  = NULL;
#if USE_OBJECT_NAME
    ctsk.dsname[0] = '\0';
#endif
    ID tid = tk_cre_tsk(&ctsk);
    if (tid < E_OK) { c->kind = UC_FREE; return tid; }
    paging_set_task_cr3(tid, paging_get_task_cr3(proc));
    paging_set_task_brk(tid, 0);
    c->tskid = tid;
    return tid;
}

/* Kernel cyclic / alarm handler: exinf = the task that runs the user's */
static void user_hdr_fire(void *exinf)
{
    tk_sta_tsk((ID)(UW)exinf, 0);   /* E_OBJ: the last run is not over */
}

/* Does the cyclic / alarm handler belong to the caller's program? */
static BOOL user_own_hdr(UB kind, ID hid)
{
    ID proc = user_proc_of(knl_ctxtsk->tskid);
    for (INT i = 0; i < USR_TASK_MAX; i++)
        if (usr_ctx[i].kind == kind && usr_ctx[i].hid == hid &&
            usr_ctx[i].proc == proc) return hid > 0;
    return FALSE;
}

/* Delete a handler of the caller's program */
static W user_hdr_delete(UB kind, ID hid)
{
    ID proc = user_proc_of(knl_ctxtsk->tskid);
    for (INT i = 0; i < USR_TASK_MAX; i++) {
        USR_TASK_CTX *c = &usr_ctx[i];
        if (c->kind != kind || c->hid != hid || c->proc != proc) continue;
        W r = (kind == UC_CYC) ? (W)tk_del_cyc(hid) : (W)tk_del_alm(hid);
        if (c->tskid == knl_ctxtsk->tskid) {
            c->kind = UC_ORPHAN;    /* a handler deleting itself ends later */
        } else {
            ID tid = c->tskid;
            user_kill_task(tid, TRUE);
            user_child_forget(tid);
        }
        return r;
    }
    return (W)E_NOEXS;
}

/* Stop and delete all children of a program except the running task */
static void user_children_teardown(ID proc)
{
    BOOL found;
    do {        /* a child still running can create another one */
        found = FALSE;
        for (INT i = 0; i < USR_TASK_MAX; i++) {
            USR_TASK_CTX *c = &usr_ctx[i];
            if (c->kind == UC_FREE || c->proc != proc) continue;
            if (c->kind == UC_CYC && c->hid > 0) tk_del_cyc(c->hid);
            if (c->kind == UC_ALM && c->hid > 0) tk_del_alm(c->hid);
            c->hid = 0;
            ID tid = c->tskid;
            if (tid == knl_ctxtsk->tskid) continue;
            if (tid > 0) {
                user_kill_task(tid, TRUE);
                user_child_forget(tid);
            }
            c->kind = UC_FREE;
            found = TRUE;
        }
    } while (found);
}

/* ----------------------------------------------------------------- */
/* syscall_init                                                       */
/* ----------------------------------------------------------------- */
void syscall_init(void)
{
    for (INT i = 0; i < USR_TASK_MAX; i++) usr_ctx[i].kind    = UC_FREE;
    for (INT i = 0; i < USR_AI_MAX;   i++) usr_ai[i].in_use   = 0;
    /* UDP/TCP state initialised by net_ssy_init() in usermain */

    /* stdin semaphores */
    {
        T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                      .isemcnt = 0, .maxsem = STDIN_BUFSZ };
        stdin_sem = tk_cre_sem(&cs);
        T_CSEM cs2 = { .exinf = NULL, .sematr = TA_TFIFO,
                       .isemcnt = 0, .maxsem = 1 };
        stdin_exit_sem = tk_cre_sem(&cs2);
    }
    stdin_active = FALSE;

    /* Pipe slots */
    for (INT i = 0; i < PIPE_MAX; i++) pipes[i].in_use = FALSE;

    idt_set_gate(0x80,
                 (unsigned long long)(UW)syscall_isr,
                 (UH)KERNEL64_CS,
                 0xEF);
    tm_putstring((UB *)"[syscall] int 0x80 registered (ring3 trap gate)\r\n");
}

/* ----------------------------------------------------------------- */
/* Serial helpers                                                     */
/* ----------------------------------------------------------------- */
static void serial_write(const char *buf, W len)
{
    for (W i = 0; i < len; i++)
        sio_send_frame((const UB *)&buf[i], 1);
}

static void sout_num(W n)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (n == 0) { buf[--i] = '0'; }
    else {
        if (n < 0) { tm_putstring((UB *)"-"); n = -n; }
        while (n > 0 && i > 0) { buf[--i] = (char)('0' + n%10); n /= 10; }
    }
    tm_putstring((UB *)(buf+i));
}

#define IS_STD_FD(fd)    ((fd) == 0 || (fd) == 1 || (fd) == 2)
#define TO_VFS_FD(fd)    ((fd) - 3)
#define TO_POSIX_FD(vfd) ((vfd) + 3)

/* Highest heap end of the program that owns this heap */
static UW user_brk_max(UW cur_brk)
{
    /* native: below the child stacks; Linux ELF: end of region B */
    return (cur_brk < USER_RA_HI) ? USER_CSTACK_BASE : USER_RB_HI;
}

/* ----------------------------------------------------------------- */
/* syscall_dispatch                                                   */
/* ----------------------------------------------------------------- */
W syscall_dispatch(W nr, W arg0, W arg1, W arg2)
{
    /* Linux set_robust_list (#258 = 0x102) conflicts with p-kernel
     * SYS_TK_EXT_TSK (0x102).  Stub here to prevent musl's libc init
     * from accidentally triggering tk_ext_tsk() and killing the task —
     * for the main task of a Linux ELF only (its heap starts in region B):
     * from everybody else 0x102 is the T-Kernel call. */
    if (nr == 258 && paging_get_task_brk(knl_ctxtsk->tskid) >= USER_RB_LO)
        return 0;

    switch (nr) {

    /* ------------------------------------------------------------- */
    /* POSIX file I/O                                                 */
    /* ------------------------------------------------------------- */

    case SYS_WRITE: {
        /* fd=1/2 → serial stdout; pipe fd → pipe buf; fd≥3 → VFS */
        const char *buf = (const char *)(UW)arg1;
        W len = arg2;
        if (len < 0 || len > 65536) return -1;
        /* ISO-USERPTR: the buffer is READ on the user's behalf — reject a
         * kernel-range source pointer (confused deputy). */
        if (!user_range_ok(buf, (UW)len)) return -1;
        if (IS_STD_FD(arg0)) { serial_write(buf, len); return len; }
        if (IS_PIPE_FD(arg0) && IS_PIPE_WRITE(arg0)) {
            return pipe_write(PIPE_IDX(arg0), (const UB *)buf, len);
        }
        if (!vfs_ready) return -1;
        if (!fs_fd_mine(TO_VFS_FD(arg0))) return -1;
        return vfs_write(TO_VFS_FD(arg0), buf, (UW)len);
    }

    case SYS_READ: {
        void *buf = (void *)(UW)arg1;
        W len = arg2;
        if (len < 0 || len > 65536) return -1;
        /* ISO-USERPTR: the kernel WRITES len bytes into buf — a kernel-range
         * destination would let a ring-3 caller scribble over kernel memory. */
        if (!user_range_ok(buf, (UW)len)) return -1;
        if (arg0 == 0) {
            if (!stdin_active || len == 0 ||
                stdin_proc != user_proc_of(knl_ctxtsk->tskid)) return -1;
            if (tk_wai_sem(stdin_sem, 1, TMO_FEVR) != E_OK) return -1;
            UB *dst = (UB *)buf;
            INT n = 0;
            dst[n++] = stdin_rbuf[stdin_rptr++];
            while (n < len && tk_wai_sem(stdin_sem, 1, TMO_POL) == E_OK)
                dst[n++] = stdin_rbuf[stdin_rptr++];
            return (W)n;
        }
        if (IS_PIPE_FD(arg0) && !IS_PIPE_WRITE(arg0)) {
            return pipe_read(PIPE_IDX(arg0), (UB *)buf, len);
        }
        if (IS_STD_FD(arg0)) return -1;
        if (!vfs_ready) return -1;
        if (!fs_fd_mine(TO_VFS_FD(arg0))) return -1;
        return vfs_read(TO_VFS_FD(arg0), buf, (UW)len);
    }

    case SYS_OPEN: {
        /* fd tracking via fs_ssy_call (records ownership for cleanupfn) */
        return fs_ssy_call(SYS_OPEN, arg0, arg1, 0);
    }

    case SYS_CLOSE: {
        if (IS_STD_FD(arg0)) return 0;
        if (IS_PIPE_FD(arg0)) {
            BOOL wr = IS_PIPE_WRITE(arg0);
            if (!pipe_mine(PIPE_IDX(arg0))) return -1;
            return pipe_close(PIPE_IDX(arg0), wr, !wr);
        }
        /* fd release via fs_ssy_call */
        return fs_ssy_call(SYS_CLOSE, arg0, 0, 0);
    }

    case SYS_LSEEK: {
        return fs_ssy_call(SYS_LSEEK, arg0, arg1, arg2);
    }

    case SYS_MKDIR: {
        const char *path = (const char *)(UW)arg0;
        if (!vfs_ready) return -1;
        if (!user_range_ok(path, 1)) return -1;   /* ISO-USERPTR */
        return vfs_mkdir(path);
    }

    case SYS_UNLINK: {
        const char *path = (const char *)(UW)arg0;
        if (!vfs_ready) return -1;
        if (!user_range_ok(path, 1)) return -1;   /* ISO-USERPTR */
        return vfs_unlink(path);
    }

    case SYS_RENAME: {
        const char *old = (const char *)(UW)arg0;
        const char *nw  = (const char *)(UW)arg1;
        if (!vfs_ready) return -1;
        if (!user_range_ok(old, 1) || !user_range_ok(nw, 1)) return -1; /* ISO-USERPTR */
        return vfs_rename(old, nw);
    }

    case SYS_READDIR: {
        if (!vfs_ready) return -1;
        return fs_ssy_call(SYS_READDIR, arg0, arg1, arg2);
    }

    /* ------------------------------------------------------------- */
    /* New POSIX interfaces                                           */
    /* ------------------------------------------------------------- */

    case SYS_GETPID: {
        /* Returns the current task ID as the process ID */
        return (W)knl_ctxtsk->tskid;
    }

    case SYS_CHDIR: {
        const char *path = (const char *)(UW)arg0;
        if (!vfs_ready) return -1;
        if (!user_range_ok(path, 1)) return -1;   /* ISO-USERPTR */
        return (W)vfs_chdir(path);
    }

    case SYS_GETCWD: {
        /* arg0=buf, arg1=len */
        char *buf = (char *)(UW)arg0;
        INT   len = (INT)arg1;
        if (!buf || len <= 0) return -1;
        if (!user_range_ok(buf, (UW)len)) return -1;   /* ISO-USERPTR (kernel writes) */
        vfs_getcwd(buf, len);
        return 0;
    }

    case SYS_STAT: {
        /* arg0=path, arg1=struct p_stat* */
        const char *path = (const char *)(UW)arg0;
        PK_STAT    *st   = (PK_STAT *)(UW)arg1;
        if (!st || !vfs_ready) return -1;
        /* ISO-USERPTR: path is read, st is written by the kernel. */
        if (!user_range_ok(path, 1) || !user_range_ok(st, sizeof(PK_STAT)))
            return -1;
        UW size; BOOL is_dir;
        if (vfs_stat_path(path, &size, &is_dir) < 0) return -1;
        st->st_mode  = is_dir ? S_IFDIR : S_IFREG;
        st->st_size  = is_dir ? 0       : size;
        st->st_ino   = 0;
        st->st_mtime = 0;
        return 0;
    }

    case SYS_FSTAT: {
        /* arg0=posix_fd, arg1=struct p_stat* */
        PK_STAT *st = (PK_STAT *)(UW)arg1;
        if (!st || IS_STD_FD(arg0)) return -1;
        if (!user_range_ok(st, sizeof(PK_STAT))) return -1;   /* ISO-USERPTR (kernel writes) */
        if (IS_PIPE_FD(arg0)) {
            /* pipes are always regular files for stat purposes */
            st->st_mode = S_IFREG; st->st_size = 0;
            st->st_ino = 0; st->st_mtime = 0;
            return 0;
        }
        if (!vfs_ready || !fs_fd_mine(TO_VFS_FD(arg0))) return -1;
        st->st_mode  = S_IFREG;
        st->st_size  = vfs_fsize(TO_VFS_FD(arg0));
        st->st_ino   = 0;
        st->st_mtime = 0;
        return 0;
    }

    case SYS_DUP: {
        /* arg0 = old posix fd  → returns new posix fd */
        if (IS_STD_FD(arg0)) return arg0;   /* dup(0/1/2) = itself */
        if (IS_PIPE_FD(arg0)) return -1;    /* pipe dup not supported */
        if (!vfs_ready) return -1;
        /* via fs_ssy_call: the new fd is owned and closed at exit as well */
        return fs_ssy_call(SYS_DUP, arg0, 0, 0);
    }

    case SYS_DUP2: {
        /* arg0=old fd, arg1=new fd  (only newfd≥3 supported) */
        if (arg1 < 3 || IS_PIPE_FD(arg1)) return -1;
        if (arg0 == arg1) return arg1;
        if (!vfs_ready) return -1;
        return fs_ssy_call(SYS_DUP2, arg0, arg1, 0);
    }

    case SYS_PIPE: {
        /* arg0 = int[2]* — filled with [read_fd, write_fd] */
        W *fds = (W *)(UW)arg0;
        if (!fds) return -1;
        if (!user_range_ok(fds, 2 * sizeof(W))) return -1;   /* ISO-USERPTR (kernel writes 2 ints) */
        /* Find a free pipe slot */
        for (INT i = 0; i < PIPE_MAX; i++) {
            if (!pipes[i].in_use) {
                pipes[i].in_use = TRUE;
                pipes[i].proc   = user_proc_of(knl_ctxtsk->tskid);
                pipes[i].gen    = ++pipe_gen;
                T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                              .isemcnt = 0, .maxsem = PIPE_BUFSZ };
                pipes[i].sem_data  = tk_cre_sem(&cs);
                T_CSEM cs2 = { .exinf = NULL, .sematr = TA_TFIFO,
                               .isemcnt = PIPE_BUFSZ, .maxsem = PIPE_BUFSZ };
                pipes[i].sem_space = tk_cre_sem(&cs2);
                if (pipes[i].sem_data < E_OK || pipes[i].sem_space < E_OK) {
                    if (pipes[i].sem_data  >= E_OK) tk_del_sem(pipes[i].sem_data);
                    if (pipes[i].sem_space >= E_OK) tk_del_sem(pipes[i].sem_space);
                    pipes[i].in_use = FALSE;
                    return -1;
                }
                pipes[i].wptr      = 0;
                pipes[i].rptr      = 0;
                pipes[i].count     = 0;
                pipes[i].write_end_open = TRUE;
                pipes[i].read_end_open  = TRUE;
                fds[0] = PIPE_FD_BASE + 2 * i;       /* read end  */
                fds[1] = PIPE_FD_BASE + 2 * i + 1;   /* write end */
                return 0;
            }
        }
        return -1;   /* no free pipe slot */
    }

    /* ------------------------------------------------------------- */
    /* Linux i386 syscall number aliases                             */
    /* These allow musl-compiled static binaries to run on p-kernel */
    /* ------------------------------------------------------------- */

    /* lseek: Linux=#19, p-kernel=7 */
    case 19: {
        return fs_ssy_call(SYS_LSEEK, arg0, arg1, arg2);
    }

    /* access: Linux=#33 — check if file is accessible */
    case 33: {
        if (!user_range_ok((const void *)(UW)arg0, 1)) return -1;  /* ISO-USERPTR */
        INT fd = vfs_open((const char *)(UW)arg0);
        if (fd < 0) return -2;   /* ENOENT */
        vfs_close(fd);
        return 0;
    }

    /* rename: Linux=#38, p-kernel=10 */
    case 38:
        if (!user_range_ok((const void *)(UW)arg0, 1) ||
            !user_range_ok((const void *)(UW)arg1, 1)) return -1;  /* ISO-USERPTR */
        return (W)vfs_rename((const char *)(UW)arg0,
                             (const char *)(UW)arg1);

    /* mkdir: Linux=#39, p-kernel=8 */
    case 39:
        if (!user_range_ok((const void *)(UW)arg0, 1)) return -1;  /* ISO-USERPTR */
        return (W)vfs_mkdir((const char *)(UW)arg0);

    /* rmdir: Linux=#40 — stub (not implemented) */
    case 40:
        return -1;

    /* munmap: Linux=#91 — ignore (we never unmap) */
    case 91:
        return 0;

    /* readlink: Linux=#85 — no symlinks */
    case 85:
        return -22;   /* EINVAL */

    /* ioctl: Linux=#54 — stub for terminal detection */
    case 54:
        return -25;   /* ENOTTY — not a terminal */

    /* mmap: Linux=#90 — return ENOMEM (force brk-only malloc) */
    case 90:
        return -12;   /* ENOMEM */

    /* mmap2: Linux=#192 — anonymous-only via brk extension */
    case 192: {
        /* We ignore flags and treat all mmap2 as anonymous MAP_PRIVATE */
        UW size  = ((UW)arg1 + 0xFFFUL) & ~0xFFFUL;   /* page-align */
        ID tid   = user_proc_of(knl_ctxtsk->tskid);
        UW cur   = (paging_get_task_brk(tid) + 0xFFFUL) & ~0xFFFUL;
        UW max   = user_brk_max(cur);
        /* `max - cur` and not `cur + size`: that sum wraps near 4 GB */
        if (size == 0 || cur > max || size > max - cur)
            return -12;   /* ENOMEM */
        UW next  = cur + size;
        paging_set_task_brk(tid, next);
        return (W)cur;   /* pointer to new mapping */
    }

    /* kstat64 helper macro — fill Linux stat64 struct from path or fd */
    /* fstat: Linux=#108 */
    case 108:
    /* fstat64: Linux=#197 */
    case 197: {
        typedef struct {
            unsigned long long st_dev; unsigned char _p0[4];
            unsigned long __ino; unsigned int st_mode; unsigned int st_nlink;
            unsigned int st_uid; unsigned int st_gid;
            unsigned long long st_rdev; unsigned char _p3[4];
            long long st_size; unsigned long st_blksize;
            unsigned long long st_blocks;
            unsigned long st_atime; unsigned long _an;
            unsigned long st_mtime; unsigned long _mn;
            unsigned long st_ctime; unsigned long _cn;
            unsigned long long st_ino;
        } kstat64;
        kstat64 *ks = (kstat64 *)(UW)arg1;
        if (!ks) return -14;
        if (!user_range_ok(ks, sizeof(kstat64))) return -14;  /* ISO-USERPTR (kernel writes) */
        INT posix_fd = (INT)arg0;
        UW sz = 0;
        unsigned int mode = 0100644; /* S_IFREG | 0644 */
        if (IS_STD_FD(posix_fd)) {
            mode = 020000 | 0666; /* S_IFCHR */
        } else if (!IS_PIPE_FD(posix_fd) && vfs_ready &&
                   fs_fd_mine(TO_VFS_FD(posix_fd))) {
            sz = (UW)vfs_fsize(TO_VFS_FD(posix_fd));
        }
        ks->st_dev = 1; ks->__ino = 1; ks->st_ino = 1;
        ks->st_mode = mode; ks->st_nlink = 1;
        ks->st_uid = 0; ks->st_gid = 0; ks->st_rdev = 0;
        ks->st_size = (long long)sz; ks->st_blksize = 512;
        ks->st_blocks = (unsigned long long)((sz + 511) / 512);
        ks->st_atime = ks->_an = ks->st_mtime = ks->_mn =
        ks->st_ctime = ks->_cn = 0;
        return 0;
    }

    /* lstat: Linux=#107 — same as stat (no symlinks) */
    case 107:
    /* stat64: Linux=#195, lstat64=#196 */
    case 195:
    case 196: {
        typedef struct {
            unsigned long long st_dev; unsigned char _p0[4];
            unsigned long __ino; unsigned int st_mode; unsigned int st_nlink;
            unsigned int st_uid; unsigned int st_gid;
            unsigned long long st_rdev; unsigned char _p3[4];
            long long st_size; unsigned long st_blksize;
            unsigned long long st_blocks;
            unsigned long st_atime; unsigned long _an;
            unsigned long st_mtime; unsigned long _mn;
            unsigned long st_ctime; unsigned long _cn;
            unsigned long long st_ino;
        } kstat64;
        kstat64 *ks = (kstat64 *)(UW)arg1;
        const char *path = (const char *)(UW)arg0;
        if (!ks || !path || !vfs_ready) return -2;
        /* ISO-USERPTR: path is read, ks is written by the kernel. */
        if (!user_range_ok(path, 1) || !user_range_ok(ks, sizeof(kstat64)))
            return -2;
        UW sz; BOOL is_dir;
        if (vfs_stat_path(path, &sz, &is_dir) < 0) return -2;
        ks->st_dev = 1; ks->__ino = 1; ks->st_ino = 1;
        ks->st_mode = is_dir ? (040000|0755) : (0100644);
        ks->st_nlink = 1; ks->st_uid = 0; ks->st_gid = 0; ks->st_rdev = 0;
        ks->st_size = is_dir ? 0 : (long long)sz;
        ks->st_blksize = 512;
        ks->st_blocks = is_dir ? 0 : (unsigned long long)((sz+511)/512);
        ks->st_atime = ks->_an = ks->st_mtime = ks->_mn =
        ks->st_ctime = ks->_cn = 0;
        return 0;
    }

    /* writev: Linux=#146 — scatter write over iovec array */
    case 146: {
        typedef struct { void *base; unsigned int len; } iovec_t;
        INT      posix_fd = (INT)arg0;
        iovec_t *iov      = (iovec_t *)(UW)arg1;
        INT      iovcnt   = (INT)arg2;
        W total = 0;
        /* ISO-USERPTR: the iovec ARRAY itself is read by the kernel. */
        if (iovcnt < 0 || iovcnt > 1024) return -1;
        if (iovcnt > 0 && !user_range_ok(iov, (UW)iovcnt * sizeof(iovec_t)))
            return -1;
        for (INT i = 0; i < iovcnt; i++) {
            iovec_t v = iov[i];         /* once: ring 3 can change it */
            if (!v.base || v.len == 0) continue;
            /* ISO-USERPTR: each scatter buffer is read on the user's behalf. */
            if (!user_range_ok(v.base, v.len))
                return total > 0 ? total : -1;
            W r;
            if (IS_STD_FD(posix_fd)) {
                sio_send_frame((const UB *)v.base, (INT)v.len);
                r = (W)v.len;
            } else if (IS_PIPE_FD(posix_fd) && IS_PIPE_WRITE(posix_fd)) {
                r = pipe_write(PIPE_IDX(posix_fd), (const UB *)v.base,
                               (W)v.len);
            } else {
                if (!vfs_ready || !fs_fd_mine(TO_VFS_FD(posix_fd)))
                    return total > 0 ? total : -1;
                r = (W)vfs_write(TO_VFS_FD(posix_fd), v.base, (UW)v.len);
            }
            if (r < 0) return total > 0 ? total : r;
            total += r;
        }
        return total;
    }

    /* poll: Linux=#168 — stub (no events, immediate timeout) */
    case 168:
        return 0;

    /* futex: Linux=#240 — stub for single-threaded programs */
    case 240:
        return 0;

    /* set_thread_area: Linux=#243 — wire musl TLS into GDT[8] */
    case 243:
        /* user_desc layout: [0]=entry_number [1]=base_addr [2]=limit [3]=flags
         * musl passes the TLS block address in base_addr, then loads GS with
         * (entry_number*8)|3.  We use GDT slot 8 (selector 0x43) which is
         * already set up; just update the base to musl's TLS block address. */
        if (arg0) {
            /* one TLS descriptor: it is the Linux-style program's */
            if (paging_get_task_brk(user_proc_of(knl_ctxtsk->tskid)) < USER_RB_LO)
                return -1;
            unsigned int *ud = (unsigned int *)(UW)arg0;
            /* ISO-USERPTR: ud[0] is written, ud[1] is read (user_desc). */
            if (!user_range_ok(ud, 2 * sizeof(unsigned int))) return -1;
            UW base = (UW)ud[1];
            if (base) gdt_set_user_tls(base);   /* update GDT[8] base */
            ud[0] = 8;   /* entry_number = 8 → GS = (8*8)|3 = 0x43 */
        }
        return 0;

    /* exit_group: Linux=#252 — same as SYS_EXIT */
    case 252:
        goto do_exit;

    /* set_robust_list: Linux=#258 handled before switch() above */

    /* getdents64: Linux=#220 — stub (return 0 = no entries) */
    case 220:
        return 0;

    /* fcntl64: Linux=#221 — stub basic operations */
    case 221:
        /* F_GETFL=3: return O_RDWR */
        if (arg1 == 3) return 2;
        /* F_SETFL=4: ignore */
        if (arg1 == 4) return 0;
        return -22;   /* EINVAL */

    /* NOTE: Linux unlink=#10 conflicts with p-kernel SYS_RENAME=#10.
     * musl's hello world doesn't call unlink, so this is acceptable. */

    /* ------------------------------------------------------------- */
    /* Linux-compatible brk (heap extension) — syscall #45          */
    /* Used by musl/libc malloc to grow the heap.                   */
    /* arg0 = requested new brk; 0 = query current brk.             */
    /* Returns new brk on success, current brk on failure.          */
    /* ------------------------------------------------------------- */
    case 45: {
        ID tid      = user_proc_of(knl_ctxtsk->tskid);
        UW cur_brk  = paging_get_task_brk(tid);
        UW new_brk  = (UW)arg0;

        if (new_brk == 0) {
            /* Query */
            return (W)cur_brk;
        }
        /* Clamp to safe range.
         * Native ELFs: heap up to the child stacks (USER_CSTACK_BASE).
         * Linux ELFs:  heap in 0x08050000–0x08FFFFFF (PD[64..71]). */
        if (new_brk < 0x400000UL || new_brk > user_brk_max(cur_brk)) {
            return (W)cur_brk;   /* refuse — return current brk */
        }
        paging_set_task_brk(tid, new_brk);
        return (W)new_brk;
    }

    do_exit:
    case SYS_EXIT: {
        /* arg0 = exit code */
        tm_putstring((UB *)"\r\n[proc] exited (code=");
        sout_num(arg0);
        tm_putstring((UB *)")\r\np-kernel> ");
        user_note_exit(arg0);    /* gate-1 class channel (see above) */
        user_proc_unwind();      /* never returns */
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: task management                              */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_TSK: {
        /* arg0 = PK_CRE_TSK* */
        PK_CRE_TSK *pk = (PK_CRE_TSK *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;  /* ISO-USERPTR */
        if (!pk->task) return -1;

        /* The stack is always USER_CSTACK_SIZE (pk->stksz only ever could
         * ask for less) and lies in the program's memory. */
        INT pri = (pk->pri > 0 && pk->pri < NUM_PRI) ? pk->pri : NUM_PRI/2;
        ID tid = user_child_create(UC_TASK, (UW)pk->task, pk->exinf, pri);
        if (tid < E_OK) return -1;

        /* Apply scheduling policy */
        TCB *tcb = get_tcb(tid);
        INT policy = (pk->policy == SCHED_RR) ? SCHED_RR : SCHED_FIFO;
        tcb->sched_policy = (UB)policy;
        if (policy == SCHED_RR) {
            INT ticks = (pk->slice_ms > 0)
                        ? (pk->slice_ms + 9) / 10   /* ms→ticks (10ms/tick) */
                        : DEFAULT_TIME_SLICE;
            if (ticks < 1)  ticks = 1;
            if (ticks > 255) ticks = 255;
            tcb->time_slice      = (UH)ticks;
            tcb->remaining_slice = (UH)ticks;
        }

        return (W)tid;
    }

    case SYS_TK_STA_TSK: {
        /* arg0=tid, arg1=stacd */
        return ON_OWN(user_own_child((ID)arg0) != NULL,
                      tk_sta_tsk((ID)arg0, (INT)arg1));
    }

    case SYS_TK_EXT_TSK: {
        ID cur = knl_ctxtsk->tskid;
        USR_TASK_CTX *c = user_child(cur);
        if (!c) {                       /* main task: the program ends */
            user_note_exit(0);
            user_proc_unwind();
        }
        user_child_cleanup(cur);
        if (c->kind == UC_ORPHAN) {     /* a handler that deleted itself */
            user_child_forget(cur);
            tk_exd_tsk();
        }
        tk_ext_tsk();                   /* DORMANT: tk_sta_tsk works again */
        return 0;
    }

    case SYS_TK_SLP_TSK: {
        /* arg0=timeout_ms (-1=forever) */
        return (W)tk_slp_tsk((TMO)arg0);
    }

    case SYS_TK_WUP_TSK: {
        /* arg0=tid */
        return ON_TASK(arg0, tk_wup_tsk((ID)arg0));
    }

    case SYS_TK_CHG_PRI: {
        /* arg0=tid, arg1=new_priority */
        return ON_TASK(arg0, tk_chg_pri((ID)arg0, (PRI)arg1));
    }

    case SYS_TK_CHG_SLT: {
        /* arg0=tid, arg1=slice_ms */
        ID tid = (ID)arg0;
        if (tid == TSK_SELF) tid = knl_ctxtsk->tskid;
        if (tid < 1 || tid > CFN_MAX_TSKID) return (W)E_ID;
        if (!user_own_task(tid)) return (W)E_NOEXS;
        INT ticks = ((INT)arg1 + 9) / 10;
        if (ticks < 1)   ticks = 1;
        if (ticks > 255) ticks = 255;
        TCB *tcb = get_tcb(tid);
        if (tcb->state == TS_NONEXIST) return (W)E_NOEXS;
        tcb->time_slice      = (UH)ticks;
        tcb->remaining_slice = (UH)ticks;
        return 0;
    }

    case SYS_TK_DEL_TSK: {
        /* arg0=tid — delete a DORMANT task and free its TCB slot.
         * Only the program's own children: their slot is kept here. */
        if (!user_own_child((ID)arg0)) return (W)E_NOEXS;
        W r = (W)tk_del_tsk((ID)arg0);
        if (r >= E_OK) user_child_forget((ID)arg0);
        return r;
    }

    case SYS_TK_REF_TSK: {
        /* arg0=tid, arg1=PK_REF_TSK* */
        ID tid = (ID)arg0;
        if (tid == TSK_SELF) tid = knl_ctxtsk->tskid;
        PK_REF_TSK *out = (PK_REF_TSK *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RTSK rtsk;
        W r = ON_TASK(tid, tk_ref_tsk(tid, &rtsk));
        if (r < 0) return r;
        TCB *tcb = get_tcb(tid);
        out->pri      = (INT)rtsk.tskpri;
        out->state    = (INT)rtsk.tskstat;
        out->policy   = (INT)tcb->sched_policy;
        out->slice_ms = (INT)tcb->time_slice * 10;
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: semaphore                                    */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_SEM: {
        /* arg0 = PK_CSEM* { exinf, isemcnt, maxsem }
         * Build a proper T_CSEM (has sematr field between exinf and isemcnt).
         * TA_WMUL (0x08) allows cnt > 1 in tk_wai_sem / tk_sig_sem. */
        struct { void *exinf; INT isemcnt; INT maxsem; } *upk =
            (void *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        T_CSEM pk;
        pk.exinf   = upk->exinf;
        pk.sematr  = TA_TFIFO;  /* 0: FIFO queue, cnt>1 allowed without TA_WMUL */
        pk.isemcnt = upk->isemcnt;
        pk.maxsem  = upk->maxsem;
        return NEW_OBJ(UO_SEM, tk_cre_sem(&pk));
    }

    case SYS_TK_DEL_SEM: {
        return ON_OBJ(UO_SEM, arg0, user_obj_drop(UO_SEM, (ID)arg0));
    }

    case SYS_TK_SIG_SEM: {
        /* arg0=semid, arg1=cnt */
        return ON_OBJ(UO_SEM, arg0, tk_sig_sem((ID)arg0, (INT)arg1));
    }

    case SYS_TK_WAI_SEM: {
        /* arg0=semid, arg1=cnt, arg2=timeout_ms */
        return ON_OBJ(UO_SEM, arg0,
                      tk_wai_sem((ID)arg0, (INT)arg1, (TMO)arg2));
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: event flag                                   */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_FLG: {
        /* arg0 = PK_CFLG* { exinf, iflgptn }
         * Build proper T_CFLG (has flgatr field between exinf and iflgptn). */
        struct { void *exinf; UINT iflgptn; } *upk =
            (void *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        T_CFLG pk;
        pk.exinf   = upk->exinf;
        pk.flgatr  = TA_TFIFO | TA_WMUL;
        pk.iflgptn = upk->iflgptn;
        return NEW_OBJ(UO_FLG, tk_cre_flg(&pk));
    }

    case SYS_TK_DEL_FLG: {
        return ON_OBJ(UO_FLG, arg0, user_obj_drop(UO_FLG, (ID)arg0));
    }

    case SYS_TK_SET_FLG: {
        /* arg0=flgid, arg1=setptn */
        return ON_OBJ(UO_FLG, arg0, tk_set_flg((ID)arg0, (UINT)arg1));
    }

    case SYS_TK_CLR_FLG: {
        /* arg0=flgid, arg1=clrptn */
        return ON_OBJ(UO_FLG, arg0, tk_clr_flg((ID)arg0, (UINT)arg1));
    }

    case SYS_TK_WAI_FLG: {
        /* arg0 = PK_WAI_FLG* */
        PK_WAI_FLG *pk = (PK_WAI_FLG *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;  /* ISO-USERPTR */
        UINT flgptn = 0;
        ID    flgid = pk->flgid;        /* once: ring 3 can change *pk */
        UINT *p_out = pk->p_flgptn;
        W r = ON_OBJ(UO_FLG, flgid, tk_wai_flg(flgid, pk->waiptn, pk->wfmode,
                                               &flgptn, pk->tmout));
        /* ISO-USERPTR: p_flgptn is a user out-pointer the kernel writes. */
        if (p_out) {
            if (!user_range_ok(p_out, sizeof(UINT))) return -1;
            *p_out = flgptn;
        }
        return r;
    }

    /* ------------------------------------------------------------- */
    /* Network syscalls (0x200-0x2FF) — delegated to net_ssy (ssid=1) */
    /* ------------------------------------------------------------- */

    case SYS_UDP_BIND:
    case SYS_UDP_SEND:
    case SYS_UDP_RECV:
    case SYS_UDP_JOIN_GROUP:
    case SYS_UDP_LEAVE_GROUP:
    case SYS_TCP_CONNECT:
    case SYS_TCP_WRITE:
    case SYS_TCP_READ:
    case SYS_TCP_CLOSE:
    case SYS_MOUNT:
    case SYS_UMOUNT: {
        NET_SVC_PKT pk = { nr, arg0, arg1, arg2 };
        return (W)knl_svc_ientry(&pk, (FN)(((UW)nr << 8) | NET_SSID));
    }

    /* ------------------------------------------------------------- */
    /* AI inference syscalls                                         */
    /* ------------------------------------------------------------- */

    case SYS_INFER: {
        /* arg0 = sensor_packed (SENSOR_PACK(t,h,p,l))
         *
         * ring3-core Wave B (II.1): the ring-3 path exercises the core
         * computation moe_infer() — the same entry the ring-0 oracle in
         * shell `ring3 test` calls — instead of the handwritten
         * mlp_forward.  The math still executes in ring-0 behind this
         * syscall for THIS slice; relocating the moe.c body into the
         * ring-3 ELF is the next slice (Wave C). */
        return (W)moe_infer(SENSOR_UNPACK_T(arg0),
                            SENSOR_UNPACK_H(arg0),
                            SENSOR_UNPACK_P(arg0),
                            SENSOR_UNPACK_L(arg0));
    }

    case SYS_DTR_WEIGHTS_GET: {
        /* ring3-core Wave C (III.2, CDN-6): copy the LIVE learned dtr
         * weights into a ring-3 buffer so the user-space mind computes
         * on the same weights the ring-0 oracle uses.
         *   arg0 = user float* buffer (synchronous deref — the
         *          established struct-passing pattern, cf. SYS_TOPIC_SUB)
         *   arg1 = buffer capacity in floats
         * Returns DTR_WEIGHT_FLOATS (635) on success, -1 on bad args.
         * A single 2,540-byte copy — microseconds.  This is a fetch-time
         * SNAPSHOT (staleness honesty: III.2); re-fetch per decision. */
        float *ubuf = (float *)(UW)arg0;
        if (!ubuf) return -1;
        if (arg1 < (W)DTR_WEIGHT_FLOATS) return -1;
        /* ISO-USERPTR: the kernel WRITES DTR_WEIGHT_FLOATS floats into ubuf.
         * Post-relocation (ring3-core III) this is THE pointer that crosses
         * the privilege boundary on the AI core path — a kernel-range ubuf
         * would let a ring-3 mind scribble the live weights snapshot over
         * kernel memory. */
        if (!user_range_ok(ubuf, (UW)DTR_WEIGHT_FLOATS * sizeof(float)))
            return -1;
        dtr_weights_get(ubuf);
        return (W)DTR_WEIGHT_FLOATS;
    }

    case SYS_MIND_NOTE: {
        /* ring3-core Wave C (CDN-7): a ring-3 moe_infer stays visible
         * to the world map and the reflex/defense layer — 可視化 is a
         * mechanism, not decoration.  The reflex ACTION table stays
         * ring-0; only the hook crosses the boundary.
         *   arg0 = op: 0 = world_note_firing, 1 = reflex_on_inference
         *   arg1 = cls | conf<<8 (cls in [0..255], conf in [0..100]) */
        UB cls  = (UB)((UW)arg1 & 0xFF);
        UB conf = (UB)(((UW)arg1 >> 8) & 0xFF);
        if (arg0 == 0) {
            world_note_firing(cls);
        } else if (arg0 == 1) {
            reflex_on_inference(cls, conf, drpc_my_node);
        } else {
            return -1;
        }
        return 0;
    }

    case SYS_AI_SUBMIT: {
        /* arg0 = sensor_packed — submits a job to the AI worker task */
        /* Find a free user AI slot */
        INT slot = -1;
        for (INT i = 0; i < USR_AI_MAX; i++) {
            if (!usr_ai[i].in_use) { slot = i; break; }
        }
        if (slot < 0) return -1;

        /* Create input tensor: shape [4], dtype int8 */
        UW shape_in[1] = { (UW)MLP_IN };
        ID in_tid = tk_cre_tensor(1, shape_in, TENSOR_DTYPE_I8,
                                  TENSOR_LAYOUT_FLAT);
        if (in_tid < E_OK) return -1;

        /* Write sensor data */
        B input[MLP_IN] = {
            SENSOR_UNPACK_T(arg0),
            SENSOR_UNPACK_H(arg0),
            SENSOR_UNPACK_P(arg0),
            SENSOR_UNPACK_L(arg0),
        };
        tk_tensor_write(in_tid, 0, input, MLP_IN);

        /* Create output tensor: shape [1], dtype int8 */
        UW shape_out[1] = { 1 };
        ID out_tid = tk_cre_tensor(1, shape_out, TENSOR_DTYPE_I8,
                                   TENSOR_LAYOUT_FLAT);
        if (out_tid < E_OK) {
            tk_del_tensor(in_tid);
            return -1;
        }

        /* Submit AI job */
        AI_JOB_SPEC spec;
        spec.op         = AI_OP_MLP_FWD;
        spec.model_id   = MODEL_SENSOR_CLS;
        spec.input_tid  = in_tid;
        spec.output_tid = out_tid;
        spec.param[0]   = 0;
        spec.param[1]   = 0;

        ID jid = tk_cre_ai_job(&spec);
        if (jid < E_OK) {
            tk_del_tensor(in_tid);
            tk_del_tensor(out_tid);
            return -1;
        }

        usr_ai[slot].jid     = jid;
        usr_ai[slot].in_tid  = in_tid;
        usr_ai[slot].out_tid = out_tid;
        usr_ai[slot].proc    = user_proc_of(knl_ctxtsk->tskid);
        usr_ai[slot].in_use  = 1;
        return slot;
    }

    case SYS_AI_WAIT: {
        /* arg0 = slot (returned by SYS_AI_SUBMIT), arg1 = timeout_ms */
        INT slot = (INT)arg0;
        if (slot < 0 || slot >= USR_AI_MAX) return -1;
        if (!usr_ai[slot].in_use ||
            usr_ai[slot].proc != user_proc_of(knl_ctxtsk->tskid)) return -1;

        ER er = tk_wai_ai_job(usr_ai[slot].jid, (TMO)arg1);

        W result = -1;
        if (er == E_OK) {
            /* Read class from output tensor */
            B cls = 0;
            tk_tensor_read(usr_ai[slot].out_tid, 0, &cls, 1);
            result = (W)(UB)cls;
        }

        /* Cleanup */
        usr_ai_free(slot);

        return (er == E_OK) ? result : (W)er;
    }

    /* ------------------------------------------------------------- */
    /* K-DDS トピック syscall                                        */
    /* ------------------------------------------------------------- */

    case SYS_TOPIC_OPEN: {
        /* arg0 = name (const char*), arg1 = qos */
        const char *name = (const char *)(UW)arg0;
        if (!name || !user_range_ok(name, 1)) return -1;  /* ISO-USERPTR */
        W h = kdds_open(name, arg1);
        /* KDDS-HANDLE-LEAK fix (wave-56): tag the handle with the calling
         * (ring3 daemon) task so a kill/teardown reclaims it.  Kernel-
         * internal kdds_open() callers never go through here, so their
         * handles stay owner==0 and are never swept. */
        if (h >= 0) kdds_set_owner(h, knl_ctxtsk->tskid);
        return h;
    }

    case SYS_TOPIC_PUB: {
        /* arg0 = handle, arg1 = data ptr, arg2 = len */
        const void *data = (const void *)(UW)arg1;
        if (!data || !user_range_ok(data, (UW)arg2)) return -1;  /* ISO-USERPTR (read) */
        if (!user_own_topic(arg0)) return (W)E_NOEXS;
        return kdds_pub(arg0, data, arg2);
    }

    case SYS_TOPIC_SUB: {
        /* arg0 = PK_TOPIC_SUB* */
        PK_TOPIC_SUB *pk = (PK_TOPIC_SUB *)(UW)arg0;
        if (!pk || !user_range_ok(pk, sizeof(*pk))) return -1;  /* ISO-USERPTR */
        PK_TOPIC_SUB k = *pk;           /* once: ring 3 can change *pk */
        void *buf = (void *)(UW)k.buf_ptr;
        /* ISO-USERPTR: kdds_sub WRITES up to buflen bytes into buf. */
        if (!buf || !user_range_ok(buf, (UW)k.buflen)) return -1;
        if (!user_own_topic(k.handle)) return (W)E_NOEXS;
        return kdds_sub(k.handle, buf, k.buflen, k.timeout_ms);
    }

    case SYS_TOPIC_CLOSE: {
        /* arg0 = handle */
        if (!user_own_topic(arg0)) return (W)E_NOEXS;
        kdds_close(arg0);
        return 0;
    }

    case SYS_INFER_SLA: {
        /* arg0 = sensor_packed, arg1 = deadline_ms */
        return edf_infer(arg0, arg1);
    }

    /* ------------------------------------------------------------- */
    /* 分散 Transformer 推論 syscall (Phase 12)                      */
    /* ------------------------------------------------------------- */

    case SYS_DTR_SUBMIT: {
        /* arg0 = sensor_packed (SENSOR_PACK(t,h,p,l))
         * dtr_infer() を呼んで Transformer 推論を実行する。
         * 単一ノード(0xFF)は全ステージをローカル実行。
         * 分散ノード (0/1) は縮退レベルに応じて Pipeline/Tensor Parallel。
         * 最大 DTR_INFER_TMO ms ブロックして class [0,1,2] または -1 を返す。 */
        B input[4] = {
            SENSOR_UNPACK_T(arg0),
            SENSOR_UNPACK_H(arg0),
            SENSOR_UNPACK_P(arg0),
            SENSOR_UNPACK_L(arg0),
        };
        return (W)dtr_infer(input);
    }

    case SYS_DTR_WAIT: {
        /* 将来の非同期実装用 — 現バージョンでは SYS_DTR_SUBMIT が同期のため不要 */
        return -1;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: mutex                                       */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_MTX: {
        /* arg0 = PK_CRE_MTX* */
        PK_CRE_MTX *upk = (PK_CRE_MTX *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        T_CMTX pk;
        pk.exinf   = NULL;
        pk.mtxatr  = (ATR)upk->mtxatr;
        pk.ceilpri = (PRI)upk->ceilpri;
        return NEW_OBJ(UO_MTX, tk_cre_mtx(&pk));
    }

    case SYS_TK_DEL_MTX:
        return ON_OBJ(UO_MTX, arg0, user_obj_drop(UO_MTX, (ID)arg0));

    case SYS_TK_LOC_MTX:
        /* arg0=mtxid, arg1=tmout_ms */
        return ON_OBJ(UO_MTX, arg0, tk_loc_mtx((ID)arg0, (TMO)arg1));

    case SYS_TK_UNL_MTX:
        return ON_OBJ(UO_MTX, arg0, tk_unl_mtx((ID)arg0));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: mailbox                                      */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_MBX: {
        /* arg0 = mbxatr (TA_TFIFO=0, TA_TPRI=1, TA_MPRI=2) */
        return user_obj_cre_mbx(user_proc_of(knl_ctxtsk->tskid), (ATR)arg0);
    }

    case SYS_TK_DEL_MBX:
        return ON_OBJ(UO_MBX, arg0, user_obj_del_mbx((ID)arg0));

    case SYS_TK_SND_MBX:
        /* arg0=mbxid, arg1=T_MSG* */
        /* ISO-USERPTR: checked there; nothing is linked into user memory. */
        return ON_OBJ(UO_MBX, arg0,
                      user_obj_snd_mbx((ID)arg0, (void *)(UW)arg1));

    case SYS_TK_RCV_MBX: {
        /* arg0=mbxid, arg1=T_MSG** (out), arg2=tmout_ms */
        void *msg = NULL;
        /* ISO-USERPTR: arg1 is a user out-pointer the kernel writes. */
        if (!user_range_ok((void *)(UW)arg1, sizeof(T_MSG *))) return -1;
        W er = ON_OBJ(UO_MBX, arg0,
                      user_obj_rcv_mbx((ID)arg0, &msg, (TMO)arg2));
        if (er < E_OK) return er;
        *(void **)(UW)arg1 = msg;
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: message buffer                               */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_MBF: {
        /* arg0 = PK_CRE_MBF* */
        PK_CRE_MBF *upk = (PK_CRE_MBF *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        return user_obj_cre_mbf(user_proc_of(knl_ctxtsk->tskid),
                                (ATR)upk->mbfatr, (W)upk->bufsz,
                                (W)upk->maxmsz, (void *)(UW)upk->buf_ptr);
    }

    case SYS_TK_DEL_MBF:
        return ON_OBJ(UO_MBF, arg0, user_obj_del_mbf((ID)arg0));

    case SYS_TK_SND_MBF: {
        /* arg0 = PK_SND_MBF* (mbfid, msg_ptr, msgsz, tmout) */
        PK_SND_MBF *upk = (PK_SND_MBF *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        /* ISO-USERPTR: msg_ptr is a user buffer read by the kernel. */
        PK_SND_MBF k = *upk;            /* once: ring 3 can change *upk */
        if (!user_range_ok((void *)(UW)k.msg_ptr, (UW)k.msgsz)) return -1;
        return ON_OBJ(UO_MBF, k.mbfid,
                      tk_snd_mbf((ID)k.mbfid, (void *)(UW)k.msg_ptr,
                                 (INT)k.msgsz, (TMO)k.tmout));
    }

    case SYS_TK_RCV_MBF:
        /* arg0=mbfid, arg1=buf_ptr, arg2=tmout_ms — returns received size.
         * ISO-USERPTR: buf_ptr must have room for the largest message. */
        return ON_OBJ(UO_MBF, arg0,
                      user_obj_rcv_mbf((ID)arg0, (void *)(UW)arg1, (TMO)arg2));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: variable memory pool                         */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_MPL: {
        /* arg0 = PK_CRE_MPL* */
        PK_CRE_MPL *upk = (PK_CRE_MPL *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        return user_obj_cre_mpl(user_proc_of(knl_ctxtsk->tskid),
                                (ATR)upk->mplatr, (W)upk->mplsz,
                                (void *)(UW)upk->buf_ptr);
    }

    case SYS_TK_DEL_MPL:
        return ON_OBJ(UO_MPL, arg0, user_obj_del_mpl((ID)arg0));

    case SYS_TK_GET_MPL:
        /* arg0=mplid, arg1=blksz, arg2=tmout_ms — returns block ptr or err */
        return ON_OBJ(UO_MPL, arg0,
                      user_obj_get_mpl((ID)arg0, (W)arg1, (TMO)arg2));

    case SYS_TK_REL_MPL:
        /* arg0=mplid, arg1=blk_ptr (a block GET_MPL handed back) */
        return ON_OBJ(UO_MPL, arg0,
                      user_obj_rel_mpl((ID)arg0, (void *)(UW)arg1));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: fixed memory pool                            */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_MPF: {
        /* arg0 = PK_CRE_MPF* */
        PK_CRE_MPF *upk = (PK_CRE_MPF *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        return user_obj_cre_mpf(user_proc_of(knl_ctxtsk->tskid),
                                (ATR)upk->mpfatr, (W)upk->mpfcnt,
                                (W)upk->blfsz, (void *)(UW)upk->buf_ptr);
    }

    case SYS_TK_DEL_MPF:
        return ON_OBJ(UO_MPF, arg0, user_obj_del_mpf((ID)arg0));

    case SYS_TK_GET_MPF:
        /* arg0=mpfid, arg1=tmout_ms — returns block ptr or err */
        return ON_OBJ(UO_MPF, arg0, user_obj_get_mpf((ID)arg0, (TMO)arg1));

    case SYS_TK_REL_MPF:
        /* arg0=mpfid, arg1=blf_ptr (a block GET_MPF handed back) */
        return ON_OBJ(UO_MPF, arg0,
                      user_obj_rel_mpf((ID)arg0, (void *)(UW)arg1));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: cyclic handler                               */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_CYC: {
        /* arg0 = PK_CRE_CYC* */
        PK_CRE_CYC *upk = (PK_CRE_CYC *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        if (!upk->cychdr) return -1;
        ID tid = user_child_create(UC_CYC, (UW)upk->cychdr, NULL, USR_HDR_PRI);
        if (tid < E_OK) return -1;
        T_CCYC pk;
        pk.exinf   = (void *)(UW)tid;
        pk.cycatr  = (ATR)upk->cycatr | TA_HLNG;
        pk.cychdr  = (FP)user_hdr_fire;
        pk.cyctim  = (RELTIM)upk->cyctim_ms;
        pk.cycphs  = (RELTIM)upk->cycphs_ms;
        ID hid = tk_cre_cyc(&pk);
        USR_TASK_CTX *c = user_child(tid);
        if (hid < E_OK) {
            user_kill_task(tid, TRUE);
            user_child_forget(tid);
        } else if (c) {
            c->hid = hid;
        }
        return (W)hid;
    }

    case SYS_TK_DEL_CYC:
        return user_hdr_delete(UC_CYC, (ID)arg0);

    case SYS_TK_STA_CYC:
        return ON_OWN(user_own_hdr(UC_CYC, (ID)arg0), tk_sta_cyc((ID)arg0));

    case SYS_TK_STP_CYC:
        return ON_OWN(user_own_hdr(UC_CYC, (ID)arg0), tk_stp_cyc((ID)arg0));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: alarm handler                                */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_ALM: {
        /* arg0 = PK_CRE_ALM* */
        PK_CRE_ALM *upk = (PK_CRE_ALM *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        if (!upk->almhdr) return -1;
        ID tid = user_child_create(UC_ALM, (UW)upk->almhdr, NULL, USR_HDR_PRI);
        if (tid < E_OK) return -1;
        T_CALM pk;
        pk.exinf  = (void *)(UW)tid;
        pk.almatr = (ATR)upk->almatr | TA_HLNG;
        pk.almhdr = (FP)user_hdr_fire;
        ID hid = tk_cre_alm(&pk);
        USR_TASK_CTX *c = user_child(tid);
        if (hid < E_OK) {
            user_kill_task(tid, TRUE);
            user_child_forget(tid);
        } else if (c) {
            c->hid = hid;
        }
        return (W)hid;
    }

    case SYS_TK_DEL_ALM:
        return user_hdr_delete(UC_ALM, (ID)arg0);

    case SYS_TK_STA_ALM:
        /* arg0=almid, arg1=almtim_ms */
        return ON_OWN(user_own_hdr(UC_ALM, (ID)arg0),
                      tk_sta_alm((ID)arg0, (RELTIM)arg1));

    case SYS_TK_STP_ALM:
        return ON_OWN(user_own_hdr(UC_ALM, (ID)arg0), tk_stp_alm((ID)arg0));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: task supplement                              */
    /* ------------------------------------------------------------- */

    case SYS_TK_TER_TSK:
    {
        /* own children only, as SYS_TK_DEL_TSK */
        if (!user_own_child((ID)arg0)) return (W)E_NOEXS;
        W r = (W)tk_ter_tsk((ID)arg0);
        if (r >= E_OK) user_child_cleanup((ID)arg0);
        return r;
    }

    case SYS_TK_SUS_TSK:
        return ON_TASK(arg0, tk_sus_tsk((ID)arg0));

    case SYS_TK_RSM_TSK:
        return ON_TASK(arg0, tk_rsm_tsk((ID)arg0));

    case SYS_TK_FRSM_TSK:
        return ON_TASK(arg0, tk_frsm_tsk((ID)arg0));

    case SYS_TK_REL_WAI:
        return ON_TASK(arg0, tk_rel_wai((ID)arg0));

    case SYS_TK_GET_TID:
        return (W)tk_get_tid();

    case SYS_TK_CAN_WUP:
        return ON_TASK(arg0, tk_can_wup((ID)arg0));

    /* ------------------------------------------------------------- */
    /* T-Kernel native: ref APIs                                     */
    /* ------------------------------------------------------------- */

    case SYS_TK_REF_SEM: {
        PK_REF_SEM *out = (PK_REF_SEM *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RSEM rsem;
        W er = ON_OBJ(UO_SEM, arg0, tk_ref_sem((ID)arg0, &rsem));
        if (er < E_OK) return er;
        out->wtsk   = (W)rsem.wtsk;
        out->semcnt = (W)rsem.semcnt;
        return 0;
    }

    case SYS_TK_REF_FLG: {
        PK_REF_FLG *out = (PK_REF_FLG *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RFLG rflg;
        W er = ON_OBJ(UO_FLG, arg0, tk_ref_flg((ID)arg0, &rflg));
        if (er < E_OK) return er;
        out->wtsk   = (W)rflg.wtsk;
        out->flgptn = (UW)rflg.flgptn;
        return 0;
    }

    case SYS_TK_REF_MTX: {
        PK_REF_MTX *out = (PK_REF_MTX *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RMTX rmtx;
        W er = ON_OBJ(UO_MTX, arg0, tk_ref_mtx((ID)arg0, &rmtx));
        if (er < E_OK) return er;
        out->htsk = (W)rmtx.htsk;
        out->wtsk = (W)rmtx.wtsk;
        return 0;
    }

    case SYS_TK_REF_MBX: {
        PK_REF_MBX *out = (PK_REF_MBX *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RMBX rmbx;
        W er = ON_OBJ(UO_MBX, arg0, tk_ref_mbx((ID)arg0, &rmbx));
        if (er < E_OK) return er;
        out->wtsk = (W)rmbx.wtsk;
        return 0;
    }

    case SYS_TK_REF_MBF: {
        PK_REF_MBF *out = (PK_REF_MBF *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RMBF rmbf;
        W er = ON_OBJ(UO_MBF, arg0, tk_ref_mbf((ID)arg0, &rmbf));
        if (er < E_OK) return er;
        out->wtsk    = (W)rmbf.wtsk;
        out->stsk    = (W)rmbf.stsk;
        out->msgsz   = (W)rmbf.msgsz;
        out->frbufsz = (W)rmbf.frbufsz;
        out->maxmsz  = (W)rmbf.maxmsz;
        return 0;
    }

    case SYS_TK_REF_MPL: {
        PK_REF_MPL *out = (PK_REF_MPL *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RMPL rmpl;
        W er = ON_OBJ(UO_MPL, arg0, tk_ref_mpl((ID)arg0, &rmpl));
        if (er < E_OK) return er;
        out->wtsk  = (W)rmpl.wtsk;
        out->frsz  = (W)rmpl.frsz;
        out->maxsz = (W)rmpl.maxsz;
        return 0;
    }

    case SYS_TK_REF_MPF: {
        PK_REF_MPF *out = (PK_REF_MPF *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RMPF rmpf;
        W er = ON_OBJ(UO_MPF, arg0, tk_ref_mpf((ID)arg0, &rmpf));
        if (er < E_OK) return er;
        out->wtsk   = (W)rmpf.wtsk;
        out->frbcnt = (W)rmpf.frbcnt;
        return 0;
    }

    case SYS_TK_REF_CYC: {
        PK_REF_CYC *out = (PK_REF_CYC *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RCYC rcyc;
        W er = ON_OWN(user_own_hdr(UC_CYC, (ID)arg0), tk_ref_cyc((ID)arg0, &rcyc));
        if (er < E_OK) return er;
        out->lfttim_ms = (W)rcyc.lfttim;
        out->cycstat   = (UW)rcyc.cycstat;
        return 0;
    }

    case SYS_TK_REF_ALM: {
        PK_REF_ALM *out = (PK_REF_ALM *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RALM ralm;
        W er = ON_OWN(user_own_hdr(UC_ALM, (ID)arg0), tk_ref_alm((ID)arg0, &ralm));
        if (er < E_OK) return er;
        out->lfttim_ms = (W)ralm.lfttim;
        out->almstat   = (UW)ralm.almstat;
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: time                                         */
    /* ------------------------------------------------------------- */

    case SYS_TK_GET_TIM: {
        /* arg0 = PK_SYSTIM* */
        PK_SYSTIM *out = (PK_SYSTIM *)(UW)arg0;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        SYSTIM tim;
        ER er = tk_get_tim(&tim);
        if (er < E_OK) return (W)er;
        out->hi = (W)tim.hi;
        out->lo = (UW)tim.lo;
        return 0;
    }

    case SYS_TK_DLY_TSK:
        /* arg0 = delay_ms */
        return (W)tk_dly_tsk((RELTIM)arg0);

    /* ------------------------------------------------------------- */
    /* T-Kernel native: rendezvous port                              */
    /* ------------------------------------------------------------- */

    case SYS_TK_CRE_POR: {
        /* arg0 = PK_CPOR* */
        PK_CPOR *upk = (PK_CPOR *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        T_CPOR pk;
        pk.exinf   = NULL;
        pk.poratr  = (ATR)upk->poratr;
        pk.maxcmsz = (INT)upk->maxcmsz;
        pk.maxrmsz = (INT)upk->maxrmsz;
        return NEW_OBJ(UO_POR, tk_cre_por(&pk));
    }

    case SYS_TK_DEL_POR:
        return ON_OBJ(UO_POR, arg0, user_obj_drop(UO_POR, (ID)arg0));

    case SYS_TK_CAL_POR: {
        /* arg0 = PK_CAL_POR* */
        PK_CAL_POR *upk = (PK_CAL_POR *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        PK_CAL_POR k = *upk;            /* once: ring 3 can change *upk */
        /* ISO-USERPTR: msg_ptr is a user call-message buffer; the reply (up
         * to the port's maxrmsz) is written back into it. */
        T_RPOR rpor;
        W er = ON_OBJ(UO_POR, k.porid, tk_ref_por((ID)k.porid, &rpor));
        if (er < E_OK) return er;
        UW need = ((UW)k.cmsgsz > (UW)rpor.maxrmsz)
                  ? (UW)k.cmsgsz : (UW)rpor.maxrmsz;
        if (!user_range_ok((void *)(UW)k.msg_ptr, need)) return -1;
        return ON_OBJ(UO_POR, k.porid,
                      tk_cal_por((ID)k.porid, (UINT)k.calptn,
                                 (void *)(UW)k.msg_ptr,
                                 (INT)k.cmsgsz, (TMO)k.tmout));
    }

    case SYS_TK_ACP_POR: {
        /* arg0 = PK_ACP_POR* */
        PK_ACP_POR *upk = (PK_ACP_POR *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        PK_ACP_POR k = *upk;            /* once: ring 3 can change *upk */
        /* ISO-USERPTR: msg_ptr receives the accepted call message (kernel
         * writes up to the port's maxcmsz). */
        T_RPOR rpor;
        W er = ON_OBJ(UO_POR, k.porid, tk_ref_por((ID)k.porid, &rpor));
        if (er < E_OK) return er;
        if (!user_range_ok((void *)(UW)k.msg_ptr, (UW)rpor.maxcmsz)) return -1;
        RNO rdvno = 0;
        W r = ON_OBJ(UO_POR, k.porid,
                     tk_acp_por((ID)k.porid, (UINT)k.acpptn,
                                &rdvno, (void *)(UW)k.msg_ptr,
                                (TMO)k.tmout));
        if (k.p_rdvno) {
            if (!user_range_ok((void *)(UW)k.p_rdvno, sizeof(RNO))) return -1;
            *(RNO *)(UW)k.p_rdvno = rdvno;
        }
        return r;
    }

    case SYS_TK_FWD_POR: {
        /* arg0 = PK_FWD_POR* */
        PK_FWD_POR *upk = (PK_FWD_POR *)(UW)arg0;
        if (!upk || !user_range_ok(upk, sizeof(*upk))) return -1;  /* ISO-USERPTR */
        PK_FWD_POR k = *upk;            /* once: ring 3 can change *upk */
        /* ISO-USERPTR: msg_ptr is a user call-message buffer (read). */
        if (!user_range_ok((void *)(UW)k.msg_ptr, (UW)k.cmsgsz)) return -1;
        /* the number names the calling task: it must be one of ours too */
        if (!user_own_task(knl_get_tskid_rdvno((RNO)k.rdvno))) return (W)E_OBJ;
        return ON_OBJ(UO_POR, k.porid,
                      tk_fwd_por((ID)k.porid, (UINT)k.calptn, (RNO)k.rdvno,
                                 (void *)(UW)k.msg_ptr, (INT)k.cmsgsz));
    }

    case SYS_TK_RPL_RDV:
        /* arg0=rdvno, arg1=msg_ptr, arg2=rmsgsz */
        /* ISO-USERPTR: msg_ptr is a user reply buffer (read). */
        if (!user_range_ok((void *)(UW)arg1, (UW)arg2)) return -1;
        if (!user_own_task(knl_get_tskid_rdvno((RNO)arg0))) return (W)E_OBJ;
        return (W)tk_rpl_rdv((RNO)arg0, (void *)(UW)arg1, (INT)arg2);

    /* ------------------------------------------------------------- */
    /* T-Kernel native: system info                                  */
    /* ------------------------------------------------------------- */

    case SYS_TK_REF_VER: {
        /* arg0 = PK_RVER* */
        PK_RVER *out = (PK_RVER *)(UW)arg0;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RVER rver;
        ER er = tk_ref_ver(&rver);
        if (er < E_OK) return (W)er;
        out->maker = rver.maker;
        out->prid  = rver.prid;
        out->spver = rver.spver;
        out->prver = rver.prver;
        for (INT i = 0; i < 4; i++) out->prno[i] = rver.prno[i];
        return 0;
    }

    case SYS_TK_REF_SYS: {
        /* arg0 = PK_RSYS* */
        PK_RSYS *out = (PK_RSYS *)(UW)arg0;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RSYS rsys;
        ER er = tk_ref_sys(&rsys);
        if (er < E_OK) return (W)er;
        out->sysstat    = (UW)rsys.sysstat;
        out->runtskid   = (W)rsys.runtskid;
        out->schedtskid = (W)rsys.schedtskid;
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: rendezvous port ref                          */
    /* ------------------------------------------------------------- */

    case SYS_TK_REF_POR: {
        /* arg0=porid, arg1=PK_RPOR* */
        PK_RPOR *out = (PK_RPOR *)(UW)arg1;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        T_RPOR rpor;
        W er = ON_OBJ(UO_POR, arg0, tk_ref_por((ID)arg0, &rpor));
        if (er < E_OK) return er;
        out->wtsk    = (W)rpor.wtsk;
        out->atsk    = (W)rpor.atsk;
        out->maxcmsz = (W)rpor.maxcmsz;
        out->maxrmsz = (W)rpor.maxrmsz;
        return 0;
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: time supplement                              */
    /* ------------------------------------------------------------- */

    case SYS_TK_GET_OTM: {
        /* arg0 = PK_SYSTIM* — operational time (monotonic uptime) */
        PK_SYSTIM *out = (PK_SYSTIM *)(UW)arg0;
        if (!out || !user_range_ok(out, sizeof(*out))) return -1;  /* ISO-USERPTR */
        SYSTIM tim;
        ER er = tk_get_otm(&tim);
        if (er < E_OK) return (W)er;
        out->hi = (W)tim.hi;
        out->lo = (UW)tim.lo;
        return 0;
    }

    case SYS_TK_SET_TIM: {
        /* arg0 = PK_SYSTIM* */
        PK_SYSTIM *in = (PK_SYSTIM *)(UW)arg0;
        if (!in || !user_range_ok(in, sizeof(*in))) return -1;  /* ISO-USERPTR */
        SYSTIM tim;
        tim.hi = (W)in->hi;
        tim.lo = (UW)in->lo;
        return (W)tk_set_tim(&tim);
    }

    /* ------------------------------------------------------------- */
    /* T-Kernel native: task dispatch control                        */
    /* ------------------------------------------------------------- */

    case SYS_TK_EXD_TSK: {
        ID cur = knl_ctxtsk->tskid;
        if (!user_child(cur)) {         /* main task: the program ends */
            user_note_exit(0);
            user_proc_unwind();
        }
        user_child_forget(cur);
        tk_exd_tsk();
        return 0;
    }

    case SYS_TK_DIS_DSP:
        return (W)tk_dis_dsp();

    case SYS_TK_ENA_DSP:
        return (W)tk_ena_dsp();

    case SYS_TK_ROT_RDQ:
        /* arg0 = priority (0 = current task priority) */
        return (W)tk_rot_rdq((PRI)arg0);

    /* System control (0x400+) */
    case SYS_REBOOT:
        /* ACPI フルリセット — 呼び出し元には返らない */
        __asm__ volatile(
            "movw $0xCF9, %%dx\n\t"
            "movb $0x06, %%al\n\t"
            "outb %%al, %%dx\n\t"
            :: : "eax", "edx"
        );
        for (;;) __asm__("hlt");
        return 0;   /* 到達しない */

    default:
        return -1;  /* ENOSYS */
    }
}
