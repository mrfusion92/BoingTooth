/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_COMPILER_H
#define BT_COMPILER_H

/*
 * Compiler helpers shared by every BoingTooth binary. Bebbo m68k-amigaos-gcc,
 * gnu99. REGARG follows Emu68-tools' common/compiler.h: library and device
 * entry points receive their arguments in the registers the Exec ABI wants.
 */

#ifdef __INTELLISENSE__
#define REGARG(arg, reg)   arg
#else
#define REGARG(arg, reg)   arg asm(reg)
#endif

#define UNUSED(x) (void)(x)   /* same text as BTstack's btstack_defines.h */

#define LIKELY(x)          __builtin_expect(!!(x), 1)
#define UNLIKELY(x)        __builtin_expect(!!(x), 0)

/* Compile-time check at file or block scope; name must be a valid identifier
 * and unique in the file. */
#define STATIC_ASSERT(cond, name) \
    typedef char static_assert_##name[(cond) ? 1 : -1]

#endif /* BT_COMPILER_H */
