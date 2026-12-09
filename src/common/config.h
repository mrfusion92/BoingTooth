/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_CONFIG_H
#define BT_CONFIG_H

/*
 * Build-time constants: names, paths, sizes, priorities, timeouts.
 * BT_VERSION, BT_REVISION, BT_DATE, VERSION_STRING and DEVICE_IDSTRING are
 * defined on the compiler command line by cmake/verstring.cmake; the
 * fallbacks below only keep a stray compile (an IDE, a single object)
 * working.
 */

#define BT_DEVICE_NAME          "boingtooth.device"
#define BT_TASK_NAME            "BoingTooth"

#define BT_TASK_PRI_DEFAULT     10      /* above applications, below input.device (20) */
#define BT_TASK_PRI_MIN         (-5)
#define BT_TASK_PRI_MAX         30
#define BT_TASK_STACK           32768   /* BT process stack; high-water mark in bi_StackUsed */
#define BT_STACK_FILL           0xBB    /* byte the BT process paints its stack with */

#define BT_EVQ_LEN              64      /* events queued per opener */
#define BT_LOG_RING_SIZE        65536   /* log ring bytes */
#define BT_LOG_LINE_MAX         200     /* longest formatted log message */

#define BT_ENV_DIR              "ENV:BoingTooth"
#define BT_ENVARC_DIR           "ENVARC:BoingTooth"
#define BT_SETTINGS_FILE        "BoingTooth.prefs"      /* global settings */
#define BT_START_OPTS_FILE      "StartOptions"          /* one-shot START options, ENV: only */
#define BT_FIRMWARE_DIR         "DEVS:Firmware/BoingTooth"
#define BT_SNOOP_DEFAULT        "RAM:BoingTooth.btsnoop"

#define BT_STOP_TIMEOUT_MS      3000    /* wait for HCI off at shutdown */
#define BT_POWER_TIMEOUT_MS     30000   /* BTCMD_POWER on, firmware download included */
#define BT_POWER_RESET          2       /* BTCMD_POWER io_Length: debug, force a chip recovery (P2 R7.8) */
#define BT_POWERF_NOPARK        0x01    /* with BT_POWER_RESET, iobt_Arg1: no UART parking (P2-T11) */
#define BT_INFO_PERIOD_MS       1000    /* BTInfo refresh */

#define BT_DEFAULT_NAME         "Amiga"
#define BT_DEFAULT_VISIBLE_S    180     /* bc_VisibleTimeout default */
#define BT_MAX_VISIBLE_S        3600

#ifndef BT_VERSION
#define BT_VERSION              1
#endif
#ifndef BT_REVISION
#define BT_REVISION             0
#endif
#ifndef BT_DATE
#define BT_DATE                 "00.00.0000"
#endif
#ifndef VERSION_STRING
#define VERSION_STRING          "$VER: BoingTooth 1.0 (" BT_DATE ")"
#endif
#ifndef DEVICE_IDSTRING
#define DEVICE_IDSTRING         "BoingTooth 1.0 (" BT_DATE ")\r\n"
#endif

#endif /* BT_CONFIG_H */
