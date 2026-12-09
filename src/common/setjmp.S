/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * setjmp / longjmp for Bebbo's m68k-amigaos ABI (stack arguments).
 * jmp_buf layout: see setjmp.h (128 bytes).
 *
 *     0  return PC
 *     4  d2-d7
 *    28  a2-a7   (a7 as it is after setjmp returned)
 *    52  fp2-fp7 (6 x 12 bytes, only with an FPU)
 *   124  fpcr    (only with an FPU)
 */

#if defined(__HAVE_68881__) || defined(__mc68040__) || defined(__mc68060__)
#define BT_SETJMP_FPU 1
#endif

	.text
	.align	2

	.globl	_setjmp
_setjmp:
	move.l	4(sp),a0
	move.l	(sp),(a0)
	movem.l	d2-d7,4(a0)
	movem.l	a2-a6,28(a0)
	lea	4(sp),a1
	move.l	a1,48(a0)
#ifdef BT_SETJMP_FPU
	fmovem.x fp2-fp7,52(a0)
	fmove.l	fpcr,124(a0)
#endif
	moveq	#0,d0
	rts

	.globl	_longjmp
_longjmp:
	move.l	4(sp),a0
	move.l	8(sp),d0
	bne.s	.Lval
	moveq	#1,d0
.Lval:
#ifdef BT_SETJMP_FPU
	fmovem.x 52(a0),fp2-fp7
	fmove.l	124(a0),fpcr
#endif
	movem.l	4(a0),d2-d7
	movem.l	28(a0),a2-a7
	move.l	(a0),a1
	jmp	(a1)
