/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BTA_BTSTACK_CONFIG_H
#define BTA_BTSTACK_CONFIG_H

/*
 * Codec-only build of BTstack files inside boingtooth.audio (the AHI
 * driver). Same feature set as boingtooth.device (P2's configuration is
 * included unchanged), but without logging back ends, and with a non-fatal
 * assert that does not need P2's btstack_assert_failed() or the BT task.
 *
 * The build puts the ahi/ directory first in the include path so that
 * BTstack's #include "btstack_config.h" finds this file, not P2's.
 *
 * The bluedroid decoder sources additionally need -D__BIG_ENDIAN__=1
 * (AHI_DEFINES in ahi/sources.cmake): oi_cpu_dep.h falls back to little
 * endian when neither __BIG_ENDIAN__ nor __LITTLE_ENDIAN__ is defined.
 */

#include "../src/port/btstack_config.h"

/* No logging: log_* compile to nothing, so no printf/vsnprintf is linked. */
#undef ENABLE_LOG_DEBUG
#undef ENABLE_LOG_INFO
#undef ENABLE_LOG_ERROR
#undef ENABLE_PRINTF_HEXDUMP
#undef ENABLE_SEGGER_RTT

/* No libc assert. ENABLE_BTSTACK_ASSERT stays as P2 defines it; the
   btstack_assert macro defined below takes precedence over the one in
   btstack_debug.h (it is guarded with #ifndef btstack_assert). */
#undef HAVE_ASSERT

/* mSBC is needed by the HFP microphone path, whatever P2's file says. */
#ifndef ENABLE_HFP_WIDE_BAND_SPEECH
#define ENABLE_HFP_WIDE_BAND_SPEECH
#endif

/* Implemented in bta_glue.c: counts the failure, reports it with the next
   BTSCTL_REPORTSTATS, and returns (the driver validates all codec input). */
void bta_assert_failed(const char *file, int line);
#define btstack_assert(c)  do { if (!(c)) bta_assert_failed(__FILE__, __LINE__); } while (0)

#endif /* BTA_BTSTACK_CONFIG_H */
