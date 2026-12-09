/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_SETJMP_H
#define BT_SETJMP_H

/*
 * setjmp/longjmp for Bebbo's m68k-amigaos ABI, implemented in setjmp.S
 * (libc_min). src/common is first on the include path, so <setjmp.h> finds
 * this file.
 *
 * Bebbo ABI: scratch d0-d1, a0-a1, fp0-fp1; preserved d2-d7, a2-a6 (a5 frame
 * pointer when used, a6 library base), fp2-fp7; a7 is the stack pointer.
 * With -m68040 gcc may keep values in fp2-fp7, so they are saved too.
 *
 * jmp_buf layout, 128 bytes (the same with and without -m68040):
 *     0  return PC
 *     4  d2-d7                (movem.l, 6 x 4 bytes)
 *    28  a2-a7                (movem.l, 6 x 4 bytes; a7 as it is after
 *                              setjmp returns)
 *    52  fp2-fp7              (fmovem.x, 6 x 12 bytes; untouched when built
 *                              without an FPU)
 *   124  fpcr
 * longjmp(env, val) returns val, or 1 when val is 0, in d0.
 */

typedef struct bt_jmp_buf_tag {
    unsigned long regs[32];
} jmp_buf[1];

int  setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));

#endif /* BT_SETJMP_H */
