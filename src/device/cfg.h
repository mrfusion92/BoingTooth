/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_DEVICE_CFG_H
#define BT_DEVICE_CFG_H

#include <exec/types.h>
#include <devices/boingtooth.h>

#include "common/errors.h"

/*
 * Global settings (struct BTConfig), owned by P7. Only cfg.c writes them
 * (BTCMD_SETCONFIG); every other package reads cfg_get() and reacts in its
 * pkg_config_changed() hook.
 *
 * File: ENV:BoingTooth/BoingTooth.prefs (copy in ENVARC:), plain text, one
 * KEY=VALUE per line, '#' starts a comment, keys are case-insensitive,
 * unknown keys are ignored with a warning in the log. NAME and SNOOPFILE are
 * written in quotes (escapes \\ \" \n \r \t \xHH) so '#' and spaces survive; an
 * unquoted value is cut at " #". Keys:
 *   VERSION NAME SCAN VISIBLETIMEOUT AUTORECONNECT REBOOTKEYS MOUSESPEED
 *   PADPATCH PADPORTS PADMODES KEYREPEAT PAIRING LEGACYPIN AUDIOQUALITY
 *   WIDEBAND TRANSPORT BAUD LOGLEVEL SNOOP SNOOPFILE TASKPRI SERIALSERVICE
 * Names are SCAN=OFF|CONNECTABLE|VISIBLE, PAIRING=ASK|AUTO,
 * AUDIOQUALITY=LOW|STANDARD|HIGH, TRANSPORT=AUTO|POLL|IRQ|DMA,
 * LOGLEVEL=ERROR|WARN|INFO|DEBUG; PADPORTS and PADMODES hold four
 * comma-separated values.
 *
 * Applied live through the config hooks: name, scan mode, reconnect, reboot
 * keys, mouse speed, pad patch and pad mapping, key repeat, serial service,
 * pairing mode, legacy PIN, audio quality, wideband, log level. Applied at
 * the next start: transport, baud, task priority.
 */

/* Limits used by cfg_validate() */
#define CFG_MOUSESPEED_MIN   25
#define CFG_MOUSESPEED_MAX   400

/* Defaults (cfg_defaults()) */
#define CFG_DEFAULT_MOUSESPEED 100
#define CFG_DEFAULT_LOGLEVEL   BTLOG_INFO

/*
 * One-shot START options that are not settings (C:BoingTooth START writes
 * ENV:BoingTooth/StartOptions, cfg_load() reads and deletes it, so they
 * apply to one start only). Text format: KEY=VALUE per line with the keys
 * FIRMWARE, BTLOG, NODMA, NOIRQ, NOFLOW, NOPARK, RESET; BAUD and SNOOP[=file]
 * of START go into bc_Baud and bc_Snoop/bc_SnoopFile instead.
 */
#define CSO_NODMA      0x0001   /* START NODMA: no DMA                       */
#define CSO_NOIRQ      0x0002   /* START NOIRQ: no interrupts (both SoC paths) */
#define CSO_NOFLOW     0x0004   /* START NOFLOW: no hardware flow control    */
#define CSO_NOPARK     0x0008   /* START NOPARK: do not park the UART        */
#define CSO_RESET      0x0010   /* START RESET: force a chip recovery        */

struct CfgStartOpts {
    ULONG so_Flags;             /* CSO_*                                     */
    ULONG so_BtLogMask;         /* START BTLOG=<mask>, 0 = default           */
    char  so_Firmware[108];     /* START FIRMWARE=<path>, "" = default       */
};

/* ---- any task ---------------------------------------------------------- */

/* Built-in defaults. */
void  cfg_defaults(struct BTConfig *c);

/* Forbid() copy of the shared settings. */
void  cfg_copy(struct BTConfig *out);

/* Clamps every field, NUL-terminates strings, clears the reserved bytes;
   TRUE if anything changed. */
BOOL  cfg_validate(struct BTConfig *c);

/* Starts from defaults, reads the file line by line (<= 255 chars); a bad
   value gives the default for that key and a warning in the log. */
BTErr cfg_read_file(CONST_STRPTR path, struct BTConfig *c);

/* Creates the directory if needed, writes path.tmp and renames it over the
   old file, so there is never a half-written settings file. Needs a Process. */
BTErr cfg_write_file(CONST_STRPTR path, const struct BTConfig *c);

/* BTCMD_SETCONFIG in the caller's context (quick-safe): validates and clamps
   'in', stores it, writes the files when BTCFGF_USE/BTCFGF_SAVE is set (a
   Process is required), sets the log level and, if the stack runs, asks the
   BT task to call the config hooks. Returns BT_OK; *clamped is set to 1 when
   a value was clamped (may be NULL). */
BTErr cfg_set(const struct BTConfig *in, ULONG flags, ULONG *clamped);

/* BTCMD_GETCONFIG in the caller's context: current, defaults or the ENVARC:
   file as selected by 'which' (0, BTCFGF_DEFAULTS, BTCFGF_SAVED). */
BTErr cfg_get_for_client(struct BTConfig *out, ULONG which);

/* Run-time change of bc_SnoopFile in both copies (BTCMD_SNOOP). */
void  cfg_set_snoop_file(CONST_STRPTR file);

/* ---- BT task ----------------------------------------------------------- */

/* The BT task's copy of the settings. Stable during one run-loop callback;
   it changes only in cfg_refresh(), which runs before the config hooks. */
const struct BTConfig *cfg_get(void);

/* ENV: file, else ENVARC: file (then copied to ENV:), else defaults; result
   into the shared copy and the task copy. Also reads StartOptions. */
BTErr cfg_load(void);

/* Shared copy -> task copy (on DCF_CONFIG). */
void  cfg_refresh(void);

/* One-shot START options read by cfg_load(); all zero when there were none. */
const struct CfgStartOpts *cfg_start_opts(void);

#endif /* BT_DEVICE_CFG_H */
