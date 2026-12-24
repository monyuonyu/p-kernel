/*
 *  user_obj.c (x86)
 *  T-Kernel objects of ring-3 programs: who owns them, and mailboxes,
 *  message buffers and memory pools with their bookkeeping in kernel
 *  memory (see user_obj.h)
 */

#include "kernel.h"
#include "task.h"
#include "user_obj.h"
#include "user_range.h"
#include "pk_nosw.h"   /* look-up + call in one piece: ring-3 tasks may race */
#include <syscall.h>

IMPORT void *knl_Imalloc(W size);
IMPORT void  knl_Ifree(void *ptr);
IMPORT ID    user_proc_of(ID tid);     /* syscall.c */

typedef struct {
    UB   kind;
    ID   id;        /* kernel object ID                               */
    ID   proc;      /* main task of the program that created it       */
    UW   gen;       /* new for every object: tells a reused slot      */
    ATR  atr;
    W    maxmsz;    /* message buffer: largest message                */
    W    unit;      /* pools: smallest distance between two blocks    */
    UW   size;      /* pools: size of the area                        */
    UB  *kbuf;      /* pools: kernel area the object manages          */
    UB  *live;      /* pools: 1 bit per unit = block handed out       */
    UB  *ubuf;      /* pools: the user's buffer                       */
} UOBJ;

#define UOBJ_MAX   32
static UOBJ uobj[UOBJ_MAX];
static UW   uobj_gen;

/* One node per message lying in a mailbox */
typedef struct {
    T_MSG_PRI hdr;      /* linked by the kernel (MUST be first) */
    void     *umsg;
    UW        gen;      /* mailbox it belongs to, 0 = free node */
} MBX_NODE;

#define MBX_NODE_MAX  128
static MBX_NODE mbx_node[MBX_NODE_MAX];

/* ----------------------------------------------------------------- */
/* Table                                                             */
/* ----------------------------------------------------------------- */

static UOBJ *uo_alloc(ID proc)
{
    UOBJ *o = NULL;
    UINT  im;
    DI(im);
    for (INT i = 0; i < UOBJ_MAX; i++) {
        if (uobj[i].kind == UO_FREE) {
            o = &uobj[i];
            o->kind = UO_BUSY;
            o->proc = proc;
            if (++uobj_gen == 0) uobj_gen = 1;
            o->gen  = uobj_gen;
            o->kbuf = NULL;
            break;
        }
    }
    EI(im);
    return o;
}

static UOBJ *uo_find(UB kind, ID id)
{
    for (INT i = 0; i < UOBJ_MAX; i++)
        if (uobj[i].kind == kind && uobj[i].id == id) return &uobj[i];
    return NULL;
}

/* Record the created object, or give the slot back when creation failed */
static W uo_done(UOBJ *o, UB kind, ID id)
{
    if (id < E_OK) {
        if (o->kbuf) knl_Ifree(o->kbuf);
        o->kind = UO_FREE;
        return (W)id;
    }
    o->id   = id;
    o->kind = kind;
    return (W)id;
}

static W uo_delete(UOBJ *o)
{
    UB   kind;
    UINT im;
    ER   er = E_NOEXS;

    DI(im);                 /* only one caller gets to delete it */
    kind = o->kind;
    if (kind > UO_BUSY) o->kind = UO_BUSY;
    EI(im);

    switch (kind) {
    case UO_MBX:
        er = tk_del_mbx(o->id);
        for (INT i = 0; i < MBX_NODE_MAX; i++)
            if (mbx_node[i].gen == o->gen) mbx_node[i].gen = 0;
        break;
    case UO_MBF: er = tk_del_mbf(o->id); break;
    case UO_MPL: er = tk_del_mpl(o->id); break;
    case UO_MPF: er = tk_del_mpf(o->id); break;
    default:     return (W)er;
    }
    if (o->kbuf) { knl_Ifree(o->kbuf); o->kbuf = NULL; }
    o->kind = UO_FREE;
    return (W)er;
}

static W uo_del(UB kind, ID id)
{
    UOBJ *o = uo_find(kind, id);
    return o ? uo_delete(o) : (W)E_NOEXS;
}

W user_obj_del_mbx(ID id) { return uo_del(UO_MBX, id); }
W user_obj_del_mbf(ID id) { return uo_del(UO_MBF, id); }
W user_obj_del_mpl(ID id) { return uo_del(UO_MPL, id); }
W user_obj_del_mpf(ID id) { return uo_del(UO_MPF, id); }

/* ----------------------------------------------------------------- */
/* Owners of semaphores, event flags, mutexes and ports               */
/* ----------------------------------------------------------------- */

/* Main task of the program that created the object, 0 = the kernel's */
static ID sem_proc[CFN_MAX_SEMID + 1];
static ID flg_proc[CFN_MAX_FLGID + 1];
static ID mtx_proc[CFN_MAX_MTXID + 1];
static ID por_proc[CFN_MAX_PORID + 1];

static ID *own_slot(UB kind, ID id)
{
    static const struct { ID *proc; ID max; } tab[] = {
        { sem_proc, CFN_MAX_SEMID }, { flg_proc, CFN_MAX_FLGID },
        { mtx_proc, CFN_MAX_MTXID }, { por_proc, CFN_MAX_PORID },
    };
    if (kind < UO_SEM || kind > UO_POR) return NULL;
    if (id < 1 || id > tab[kind - UO_SEM].max) return NULL;
    return &tab[kind - UO_SEM].proc[id];
}

W user_obj_own(UB kind, ID proc, ID id)
{
    ID *p = own_slot(kind, id);
    if (p) *p = proc;           /* id is an error code otherwise */
    return (W)id;
}

BOOL user_obj_mine(UB kind, ID id)
{
    ID me = user_proc_of(knl_ctxtsk->tskid);
    if (kind >= UO_SEM) {
        ID *p = own_slot(kind, id);
        return p != NULL && *p == me;
    }
    UOBJ *o = uo_find(kind, id);
    return o != NULL && o->proc == me;
}

W user_obj_drop(UB kind, ID id)
{
    ID *p = own_slot(kind, id);
    if (!p) return (W)E_NOEXS;
    *p = 0;                     /* first: the ID is free again right after */
    switch (kind) {
    case UO_SEM: return (W)tk_del_sem(id);
    case UO_FLG: return (W)tk_del_flg(id);
    case UO_MTX: return (W)tk_del_mtx(id);
    default:     return (W)tk_del_por(id);
    }
}

void user_obj_teardown(ID proc)
{
    for (INT i = 0; i < UOBJ_MAX; i++)
        if (uobj[i].kind > UO_BUSY && uobj[i].proc == proc)
            uo_delete(&uobj[i]);
    for (UB kind = UO_SEM; kind <= UO_POR; kind++) {
        ID *p;
        for (ID id = 1; (p = own_slot(kind, id)) != NULL; id++)
            if (*p == proc) user_obj_drop(kind, id);
    }
}

/* ----------------------------------------------------------------- */
/* Mailbox                                                           */
/* ----------------------------------------------------------------- */

W user_obj_cre_mbx(ID proc, ATR atr)
{
    UOBJ *o = uo_alloc(proc);
    if (!o) return (W)E_LIMIT;
    T_CMBX pk;
    pk.exinf  = NULL;
    pk.mbxatr = atr;
    o->atr    = atr;
    return uo_done(o, UO_MBX, tk_cre_mbx(&pk));
}

static W uo_snd_mbx(ID id, void *umsg)
{
    UOBJ *o = uo_find(UO_MBX, id);
    if (!o) return (W)E_NOEXS;
    /* TA_MPRI reads the priority word behind the header */
    BOOL pri = (o->atr & TA_MPRI) != 0;
    if (!user_range_ok(umsg, pri ? sizeof(T_MSG_PRI) : sizeof(T_MSG)))
        return -1;

    MBX_NODE *n = NULL;
    UINT im;
    DI(im);
    for (INT i = 0; i < MBX_NODE_MAX; i++)
        if (mbx_node[i].gen == 0) { n = &mbx_node[i]; n->gen = o->gen; break; }
    EI(im);
    if (!n) return (W)E_NOMEM;

    n->umsg       = umsg;
    n->hdr.msgpri = pri ? ((T_MSG_PRI *)umsg)->msgpri : 1;
    ER er = tk_snd_mbx(id, (T_MSG *)n);
    if (er < E_OK) n->gen = 0;
    return (W)er;
}

W user_obj_snd_mbx(ID id, void *umsg)
{
    PK_NOSW_ENTER();
    W r = uo_snd_mbx(id, umsg);
    PK_NOSW_LEAVE();
    return r;
}

W user_obj_rcv_mbx(ID id, void **p_umsg, TMO tmout)
{
    UOBJ *o = uo_find(UO_MBX, id);
    if (!o) return (W)E_NOEXS;
    UW     gen = o->gen;
    T_MSG *msg = NULL;
    ER er = tk_rcv_mbx(id, &msg, tmout);
    if (er < E_OK) return (W)er;

    MBX_NODE *n = (MBX_NODE *)msg;
    UINT im;
    DI(im);
    /* the mailbox may have been deleted (and the node reused) before this
     * task got the CPU back */
    if (n->gen == gen) { *p_umsg = n->umsg; n->gen = 0; }
    else               er = E_DLT;
    EI(im);
    return (W)er;
}

/* ----------------------------------------------------------------- */
/* Message buffer                                                    */
/* ----------------------------------------------------------------- */

W user_obj_cre_mbf(ID proc, ATR atr, W bufsz, W maxmsz, void *ubuf)
{
    /* The caller's buffer is not used; it still has to be the caller's,
     * and that also bounds how much kernel memory it can ask for. */
    if (bufsz < 0 || (bufsz > 0 && !user_range_ok(ubuf, (UW)bufsz))) return -1;
    UOBJ *o = uo_alloc(proc);
    if (!o) return (W)E_LIMIT;
    T_CMBF pk;
    pk.exinf  = NULL;
    pk.mbfatr = atr & ~(ATR)TA_USERBUF;
    pk.bufsz  = (SZ)bufsz;
    pk.maxmsz = (INT)maxmsz;
    pk.bufptr = NULL;
    o->maxmsz = maxmsz;
    return uo_done(o, UO_MBF, tk_cre_mbf(&pk));
}

W user_obj_rcv_mbf(ID id, void *ubuf, TMO tmout)
{
    UOBJ *o = uo_find(UO_MBF, id);
    if (!o) return (W)E_NOEXS;
    if (!user_range_ok(ubuf, (UW)o->maxmsz)) return -1;
    return (W)tk_rcv_mbf(id, ubuf, tmout);
}

/* ----------------------------------------------------------------- */
/* Memory pools                                                      */
/* ----------------------------------------------------------------- */

/* Kernel area of the pool + the bitmap of blocks handed out behind it */
static UOBJ *uo_alloc_pool(ID proc, UW size, W unit, void *ubuf)
{
    UW nbit = size / (UW)unit;
    UW nb   = (nbit + 7) / 8;
    UOBJ *o = uo_alloc(proc);
    if (!o) return NULL;
    o->kbuf = (UB *)knl_Imalloc((W)(size + nb));
    if (!o->kbuf) { o->kind = UO_FREE; return NULL; }
    o->live = o->kbuf + size;
    for (UW i = 0; i < nb; i++) o->live[i] = 0;
    o->size = size;
    o->unit = unit;
    o->ubuf = (UB *)ubuf;
    return o;
}

static W uo_blk_out(UOBJ *o, UW gen, ER er, void *blk)
{
    W    r;
    UINT im;
    if (er < E_OK) return (W)er;
    DI(im);
    if (o->gen == gen && o->kind > UO_BUSY) {
        UW off = (UW)((UB *)blk - o->kbuf);
        UW n   = off / (UW)o->unit;
        o->live[n / 8] |= (UB)(1u << (n % 8));
        r = (W)(UW)(o->ubuf + off);
    } else {
        r = (W)E_DLT;       /* pool deleted before this task ran again */
    }
    EI(im);
    return r;
}

/* The kernel address of a block now given back, NULL if `ublk` is not one */
static void *uo_blk_in(UOBJ *o, void *ublk)
{
    void *k = NULL;
    UINT  im;
    UW    off = (UW)((UB *)ublk - o->ubuf);
    if (off >= o->size || off % (UW)o->unit) return NULL;
    UW n = off / (UW)o->unit;
    DI(im);
    if (o->live[n / 8] & (1u << (n % 8))) {
        o->live[n / 8] &= (UB)~(1u << (n % 8));
        k = o->kbuf + off;
    }
    EI(im);
    return k;
}

W user_obj_cre_mpl(ID proc, ATR atr, W mplsz, void *ubuf)
{
    if (mplsz <= 0 || !user_range_ok(ubuf, (UW)mplsz)) return -1;
    UOBJ *o = uo_alloc_pool(proc, (UW)mplsz, (W)sizeof(QUEUE), ubuf);
    if (!o) return (W)E_NOMEM;
    T_CMPL pk;
    pk.exinf  = NULL;
    pk.mplatr = atr | TA_USERBUF;
    pk.mplsz  = (SZ)mplsz;
    pk.bufptr = o->kbuf;
    return uo_done(o, UO_MPL, tk_cre_mpl(&pk));
}

W user_obj_cre_mpf(ID proc, ATR atr, W mpfcnt, W blfsz, void *ubuf)
{
    if (mpfcnt <= 0 || blfsz <= 0) return -1;
    if ((UW)mpfcnt > (USER_RB_HI - USER_RB_LO) / (UW)blfsz) return -1;
    UW size = (UW)mpfcnt * (UW)blfsz;
    if (!user_range_ok(ubuf, size)) return -1;
    UOBJ *o = uo_alloc_pool(proc, size, blfsz, ubuf);
    if (!o) return (W)E_NOMEM;
    T_CMPF pk;
    pk.exinf  = NULL;
    pk.mpfatr = atr | TA_USERBUF;
    pk.mpfcnt = (SZ)mpfcnt;
    pk.blfsz  = (SZ)blfsz;
    pk.bufptr = o->kbuf;
    return uo_done(o, UO_MPF, tk_cre_mpf(&pk));
}

W user_obj_get_mpl(ID id, W blksz, TMO tmout)
{
    UOBJ *o = uo_find(UO_MPL, id);
    if (!o) return (W)E_NOEXS;
    UW    gen = o->gen;
    void *blk = NULL;
    ER er = tk_get_mpl(id, (SZ)blksz, &blk, tmout);
    return uo_blk_out(o, gen, er, blk);
}

W user_obj_get_mpf(ID id, TMO tmout)
{
    UOBJ *o = uo_find(UO_MPF, id);
    if (!o) return (W)E_NOEXS;
    UW    gen = o->gen;
    void *blk = NULL;
    ER er = tk_get_mpf(id, &blk, tmout);
    return uo_blk_out(o, gen, er, blk);
}

static W uo_rel(UB kind, ID id, void *ublk)
{
    W r;
    PK_NOSW_ENTER();
    UOBJ *o = uo_find(kind, id);
    if (!o) {
        r = (W)E_NOEXS;
    } else {
        void *k = uo_blk_in(o, ublk);
        r = !k ? (W)E_PAR
               : (W)(kind == UO_MPL ? tk_rel_mpl(id, k) : tk_rel_mpf(id, k));
    }
    PK_NOSW_LEAVE();
    return r;
}

W user_obj_rel_mpl(ID id, void *ublk) { return uo_rel(UO_MPL, id, ublk); }
W user_obj_rel_mpf(ID id, void *ublk) { return uo_rel(UO_MPF, id, ublk); }
