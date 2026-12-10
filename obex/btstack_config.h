/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef OBX_BTSTACK_CONFIG_H
#define OBX_BTSTACK_CONFIG_H

/*
 * OBEX-only build of BTstack files inside C:BTObex (P8 13): the OBEX parser,
 * the OBEX message builder and btstack_util.c. Same feature set as
 * boingtooth.device (P2's configuration is included unchanged), without
 * logging back ends, and with a non-fatal assert that does not need P2's
 * btstack_assert_failed() or the BT task. No run loop, no memory pools.
 *
 * The build puts the obex/ directory first in the include path so that
 * BTstack's #include "btstack_config.h" finds this file, not P2's.
 */

#include "../src/port/btstack_config.h"

/* No logging: log_* compile to nothing, so no printf/vsnprintf is linked
   (and obex_message_builder.c's lut_type table is not built). */
#undef ENABLE_LOG_DEBUG
#undef ENABLE_LOG_INFO
#undef ENABLE_LOG_ERROR
#undef ENABLE_PRINTF_HEXDUMP
#undef ENABLE_SEGGER_RTT

/* No libc assert. The macro below takes precedence over the one in
   btstack_debug.h (guarded with #ifndef btstack_assert). */
#undef HAVE_ASSERT

/* Counts the failure in obx_g.assert_hits (obx_main.c) and returns; the
   program validates every OBEX input itself. */
void obx_assert_failed(void);
#define btstack_assert(c)  do { if (!(c)) obx_assert_failed(); } while (0)

#endif /* OBX_BTSTACK_CONFIG_H */
