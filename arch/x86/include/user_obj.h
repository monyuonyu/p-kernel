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
 */
#pragma once
#include "kernel.h"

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
