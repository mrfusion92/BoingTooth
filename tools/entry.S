/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * First code of C:BoingTooth and SYS:Prefs/BoingTooth.
 * AmigaOS starts a program at the first byte of its first code hunk, not at
 * the ELF entry symbol, and gcc puts startup.c's string constants in front of
 * _start. This file is linked first, so that byte is a jump to _start.
 */

	.text
	.globl	__entry
__entry:
	jmp	__start
