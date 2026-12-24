/*
 *  user_obj.h (x86)
 *  T-Kernel objects of ring-3 programs whose bookkeeping must not lie in
 *  user memory (mailbox, message buffer, variable / fixed memory pool)
 *
 *  tk_snd_mbx() links the caller's messages into a queue, tk_snd_mbf()
 *  keeps the length headers in the ring buffer and the pools keep their
 *  free lists between the blocks.  When all that lies in memory ring 3 can
 *  write, a program overwrites one link and the kernel reads or writes at
 *  an address of its choice — user_range_ok() on the arguments does not
 *  help.  So the kernel object always works on kernel memory here:
 *    mailbox : a kernel node per message carries the user's pointer
 *    msgbuf  : the kernel owns the ring buffer
 *    pools   : the kernel object manages a kernel area of the same size,
 *              block addresses are translated to the user's buffer
 *
 *  `proc` is the main task of the program; user_obj_teardown() deletes
 *  what a program leaves behind.  IDs not created here are refused.
 *
 *  Semaphores, event flags, mutexes and rendezvous ports keep nothing in
 *  user memory; for them only the owner is recorded (user_obj_own).  The
 *  kernel's own objects have no owner, so ring 3 cannot reach them: the
 *  system calls ask user_obj_mine() before they use an ID (syscall.c).
 */
#pragma once
#include "kernel.h"

enum { UO_FREE = 0, UO_BUSY, UO_MBX, UO_MBF, UO_MPL, UO_MPF,
       UO_SEM, UO_FLG, UO_MTX, UO_POR };

/* Record what tk_cre_sem / flg / mtx / por returned; hands it on */
W    user_obj_own(UB kind, ID proc, ID id);
/* Was the object created by the program of the calling task? (any kind) */
BOOL user_obj_mine(UB kind, ID id);
/* Delete an owned UO_SEM / UO_FLG / UO_MTX / UO_POR */
W    user_obj_drop(UB kind, ID id);

W    user_obj_cre_mbx(ID proc, ATR atr);
W    user_obj_snd_mbx(ID id, void *umsg);
W    user_obj_rcv_mbx(ID id, void **p_umsg, TMO tmout);

W    user_obj_cre_mbf(ID proc, ATR atr, W bufsz, W maxmsz, void *ubuf);
W    user_obj_rcv_mbf(ID id, void *ubuf, TMO tmout);

W    user_obj_cre_mpl(ID proc, ATR atr, W mplsz, void *ubuf);
W    user_obj_cre_mpf(ID proc, ATR atr, W mpfcnt, W blfsz, void *ubuf);
W    user_obj_get_mpl(ID id, W blksz, TMO tmout);   /* user address or error */
W    user_obj_get_mpf(ID id, TMO tmout);            /* user address or error */
W    user_obj_rel_mpl(ID id, void *ublk);
W    user_obj_rel_mpf(ID id, void *ublk);

W    user_obj_del_mbx(ID id);
W    user_obj_del_mbf(ID id);
W    user_obj_del_mpl(ID id);
W    user_obj_del_mpf(ID id);

void user_obj_teardown(ID proc);
