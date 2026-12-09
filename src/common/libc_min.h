/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_LIBC_MIN_H
#define BT_LIBC_MIN_H

/*
 * The C library subset BTstack and our code use. No C library is linked
 * (-nostdlib); libc_min.c implements the functions below with the standard
 * prototypes, and the toolchain's standard headers supply the declarations.
 * The static library btcommon is linked into every binary.
 *
 * Guaranteed set:
 *   memcpy memmove memset memcmp memchr
 *   strlen strnlen strcmp strncmp strcpy strncpy strchr strrchr strcat
 *   vsnprintf snprintf sprintf vsprintf
 *       conversions: d i u x X o c s p %%; flags: - 0 + space #; width,
 *       precision, '*'; modifiers hh h l ll z j t. They return the length
 *       the full output would have (C99).
 *   printf vprintf puts putchar   (diagnostic output, see libc_print_hook)
 *   abs labs
 *   malloc calloc realloc free    (AllocVec based, task context only)
 *   setjmp longjmp                (setjmp.h of this directory)
 * GCC's libgcc is linked for 64-bit arithmetic.
 *
 * assert() is not provided: btstack_assert is mapped to log_assert_fail()
 * in btstack_config.h.
 */

#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "setjmp.h"

/* Not declared by every <string.h> under -std=gnu99; same prototype as POSIX. */
size_t strnlen(const char *s, size_t maxlen);

/*
 * printf(), vprintf(), puts() and putchar() route their text to this hook
 * (one formatted piece at a time, not NUL-terminated). The function is weak:
 * a binary that does not define it produces no output. The device defines it
 * to call log_vwrite(BTLOG_DEBUG, BTMOD_STACK, ...).
 */
void libc_print_hook(const char *text, size_t len) __attribute__((weak));

#endif /* BT_LIBC_MIN_H */
