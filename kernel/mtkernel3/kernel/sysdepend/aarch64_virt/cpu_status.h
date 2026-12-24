/*
 *----------------------------------------------------------------------
 *    micro T-Kernel 3.0  p-kernel AArch64 ベアメタルポート
 *
 *    This software is distributed under the T-License 2.2.
 *----------------------------------------------------------------------
 */

/*
 *	cpu_status.h
 *	クリティカルセクション・システム状態制御
 *	（AArch64 ベアメタルポート / EL1・DAIF）
 */

#ifndef _SYSDEPEND_TARGET_CPUSTATUS_
#define _SYSDEPEND_TARGET_CPUSTATUS_

#include <tk/syslib.h>
#include <sys/sysdef.h>
#include "sysdepend.h"

#ifdef SMP_SELFTEST
/*
 * SMP 自己試験のビルド（tests/aarch64/run_smp*.sh）だけ。既定のビルドは
 * このブロックを読まない（.text は1バイトも変わらない）。
 *
 * 3.0 のコアは「実行中のタスク」などを大域変数で持つので、CPU 1 のタスクが
 * tk_dly_tsk や tk_wai_sem を呼ぶと CPU 0 のタスクを待ちにしていた
 * （run_smp5.sh rc=-9）。ここで3つの名前と knl_taskindp を CPU ごとの場所
 * （arch/aarch64/smp.c）に向ける。errno と同じ形なので、kernel.h の IMPORT は
 * 関数の宣言に、使う所は左辺値になり、コアのソースは変えなくてよい。
 * クリティカルセクションは、割込み禁止に加えて BKL（大きなロック、再入可）を持つ。
 * 切り替えの前に手放す: BKL を持ったまま他のタスクへ移ると、新しいタスク
 * （トランポリンから始まる）が返せず、他の CPU が永久に待つ。
 */
IMPORT TCB	**knl_ctxtsk_here(void);
IMPORT TCB	**knl_schedtsk_here(void);
IMPORT INT	*knl_dispatch_disabled_here(void);
IMPORT W	*knl_taskindp_here(void);
#define knl_ctxtsk		(*knl_ctxtsk_here())
#define knl_schedtsk		(*knl_schedtsk_here())
#define knl_dispatch_disabled	(*knl_dispatch_disabled_here())
#define knl_taskindp		(*knl_taskindp_here())

IMPORT void bkl_acquire(void);
IMPORT void bkl_release(void);
/* 他の CPU のタスクを実行可能にしたとき、その CPU に知らせる（task.c） */
IMPORT void knl_smp_wake(TCB *tcb);

#define BEGIN_CRITICAL_SECTION	{ UINT _intsts_ = disint(); bkl_acquire();
#define END_CRITICAL_SECTION	{ BOOL _sw_ = !isDI(_intsts_)		\
				  && knl_ctxtsk != knl_schedtsk		\
				  && !knl_isTaskIndependent()		\
				  && !knl_dispatch_disabled;		\
				bkl_release();				\
				if ( _sw_ ) {				\
					knl_dispatch();			\
				} }					\
				enaint(_intsts_); }
#define BEGIN_DISABLE_INTERRUPT	{ UINT _intsts_ = disint(); bkl_acquire();
#define END_DISABLE_INTERRUPT	bkl_release(); enaint(_intsts_); }
#else
/*
 * クリティカルセクションの開始/終了
 */
#define BEGIN_CRITICAL_SECTION	{ UINT _intsts_ = disint();
#define END_CRITICAL_SECTION	if ( !isDI(_intsts_)			\
				  && knl_ctxtsk != knl_schedtsk		\
				  && !knl_isTaskIndependent()		\
				  && !knl_dispatch_disabled ) {		\
					knl_dispatch();			\
				}					\
				enaint(_intsts_); }

/*
 * 割込み禁止区間の開始/終了（ディスパッチ判定なし）
 */
#define BEGIN_DISABLE_INTERRUPT	{ UINT _intsts_ = disint();
#define END_DISABLE_INTERRUPT	enaint(_intsts_); }
#endif /* SMP_SELFTEST */

/*
 * 割込みの許可/禁止
 */
#define ENABLE_INTERRUPT		{ __asm__ volatile("msr daifclr, #0x3" ::: "memory"); }
#define DISABLE_INTERRUPT		{ __asm__ volatile("msr daifset, #0x3" ::: "memory"); }
#define ENABLE_INTERRUPT_UPTO(level)	ENABLE_INTERRUPT

/*
 * タスク独立部（割込みハンドラ実行中）の管理
 */
IMPORT	W	knl_taskindp;		/* タスク独立部ネストカウンタ */

Inline BOOL knl_isTaskIndependent( void )
{
	return ( knl_taskindp > 0 )? TRUE: FALSE;
}

Inline void knl_EnterTaskIndependent( void )
{
	knl_taskindp++;
}

Inline void knl_LeaveTaskIndependent( void )
{
	knl_taskindp--;
}

#define ENTER_TASK_INDEPENDENT	{ knl_EnterTaskIndependent(); }
#define LEAVE_TASK_INDEPENDENT	{ knl_LeaveTaskIndependent(); }

/*
 * 現在の DAIF の取得（in_ddsp / in_loc の判定用）
 */
Inline UW knl_getDAIF( void )
{
	UW daif;
	__asm__ volatile ("mrs %0, daif" : "=r"(daif));
	return daif;
}

/*
 * システム状態の判定
 */
#define in_indp()	( knl_isTaskIndependent() || knl_ctxtsk == NULL )

#define in_ddsp()	( knl_dispatch_disabled		\
			|| in_indp()			\
			|| isDI(knl_getDAIF()) )

#define in_loc()	( isDI(knl_getDAIF())		\
			|| in_indp() )

#define in_qtsk()	( knl_ctxtsk->sysmode > knl_ctxtsk->isysmode )

/*
 * ディスパッチャの起動（arch/aarch64/cpu_support.S のエントリを直接呼ぶ）
 */
Inline void knl_force_dispatch( void )
{
	knl_dispatch_to_schedtsk();
}

Inline void knl_dispatch( void )
{
	knl_dispatch_entry();
}

#endif /* _SYSDEPEND_TARGET_CPUSTATUS_ */
