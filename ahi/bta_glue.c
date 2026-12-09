/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The few BTstack symbols that the codec files expect from the rest of the
 * stack (btstack_util.c is not linked into boingtooth.audio).
 */

#include "bta_internal.h"

static ULONG bta_failures;

uint32_t btstack_min(uint32_t a, uint32_t b)
{
    return (a < b) ? a : b;
}

/* btstack_assert() of ahi/btstack_config.h: count it and go on. The driver
   validates everything it hands to the codecs. */
void bta_assert_failed(const char *file, int line)
{
    UNUSED(file);
    UNUSED(line);
    bta_failures++;
}

ULONG bta_assert_failures(void)
{
    return bta_failures;
}
