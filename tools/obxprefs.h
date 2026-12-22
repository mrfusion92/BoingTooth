/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_OBXPREFS_H
#define BT_OBXPREFS_H

#include <exec/types.h>
#include <exec/ports.h>

/*
 * File exchange settings and messages, shared by C:BTObex (the resident
 * process, P8) and SYS:Prefs/BoingTooth (P7 section 16, decision X15).
 * exec, dos and utility only: no Intuition here. The programs define
 * SysBase, DOSBase and UtilityBase themselves (tools/startup.c).
 */

#define OBX_PORT_NAME       "BTObex"            /* public port of BTObex SERVE    */
#define OBP_PREFS_PORT_NAME "BoingTooth Prefs"  /* public port of the preferences */
#define OBX_PREFS_ENV       "ENV:BoingTooth/BTObex.prefs"
#define OBX_PREFS_ENVARC    "ENVARC:BoingTooth/BTObex.prefs"
#define OBX_INBOX_DEFAULT   "SYS:BTInbox"
#define OBX_SERVER_CMD      "C:BTObex SERVE"
#define OBX_PREFS_CMD       "SYS:Prefs/BoingTooth FILES"
#define OBX_SERVER_STACK    16384
#define OBX_SERVER_WAIT_S   5               /* obp_server_start waits this long */

/* ACCEPT= */
#define OBX_ACC_TRUSTED  0         /* default: trusted devices without asking */
#define OBX_ACC_ASK      1
#define OBX_ACC_ALL      2
#define OBX_ACC_NEVER    3

#define OBX_PREFS_PATH_MAX  256

struct ObxPrefs {
    char  inbox[OBX_PREFS_PATH_MAX];   /* INBOX, default "SYS:BTInbox"            */
    UBYTE accept;                      /* ACCEPT: OBX_ACC_*                       */
    UBYTE appicon;                     /* APPICON: 0 (default), 1 = on Workbench  */
    UBYTE progress;                    /* PROGRESS: 0 = only asked/started transfers (default), 1 = always */
    UBYTE pad;
    ULONG maxsize;                     /* MAXSIZE in bytes, 0 = no limit (default) */
    char  logfile[OBX_PREFS_PATH_MAX]; /* LOGFILE, "" = none                      */
};

/* Messages to the "BTObex" port (QUIT, RELOAD, SEND) and to the
   "BoingTooth Prefs" port (OPENFILES, FRONT). Every message is replied at
   once by the receiver. */
#define OBX_MSG_QUIT       1       /* BTObex STOP, preferences Stop               */
#define OBX_MSG_RELOAD     3       /* settings file changed: read it and apply   */
#define OBX_MSG_SEND       4       /* queue a send job (nothing here sends it)   */
#define OBX_MSG_OPENFILES  5       /* to the preferences: open File exchange     */
#define OBX_MSG_FRONT      6       /* to the preferences: main window to front   */

#define OBX_MSG_PEER_MAX   64

struct ObxMsg {
    struct Message msg;
    ULONG  cmd;                    /* OBX_MSG_*                                  */
    LONG   result;                 /* OBX_R_*, set by the receiver               */
    UBYTE  addr[6];                /* SEND                                       */
    UWORD  pad;
    char   peer[OBX_MSG_PEER_MAX]; /* SEND: display name, Latin-1                */
    char **files;                  /* SEND: NULL-terminated full paths; the
                                      receiver copies them before replying       */
};

#define OBX_R_OK         0
#define OBX_R_BUSY       1         /* send queue full                            */
#define OBX_R_STOPPED    2         /* Bluetooth not running                      */
#define OBX_R_NOMEM      3
#define OBX_R_NOSERVER  (-1)       /* no port (obp_server_cmd only)              */

/* Defaults: inbox SYS:BTInbox, TRUSTED, AppIcon off, progress off, no limit,
   no log file. */
void obp_defaults(struct ObxPrefs *p);

/* Defaults, then the settings file: saved FALSE -> ENV: (ENVARC: when ENV:
   has none), saved TRUE -> ENVARC: only. A missing file leaves the
   defaults and returns TRUE; FALSE only when the file exists and cannot be
   read. A bad value keeps the default for that key and calls bad(key, val)
   when bad is non-NULL. Keys: INBOX, ACCEPT=TRUSTED|ASK|ALL|NEVER,
   APPICON=ON|OFF, PROGRESS=ON|OFF, MAXSIZE=bytes (optional K or M),
   LOGFILE; unknown keys and ';' comments are ignored. */
BOOL obp_load(struct ObxPrefs *p, BOOL saved,
              void (*bad)(const char *key, const char *val));

/* Writes ENV:BoingTooth/BTObex.prefs (creating ENV:BoingTooth), and the
   ENVARC: copy too when envarc is TRUE. */
BOOL obp_save(const struct ObxPrefs *p, BOOL envarc);

BOOL obp_equal(const struct ObxPrefs *a, const struct ObxPrefs *b);

/* FindPort(OBX_PORT_NAME) under Forbid. */
BOOL obp_server_running(void);

/* Sends m to the server through a reply port of its own and waits for the
   reply; returns m->result, or OBX_R_NOSERVER when no server runs. */
LONG obp_server_cmd(struct ObxMsg *m);

/* Starts OBX_SERVER_CMD asynchronously (NIL: in/out, OBX_SERVER_STACK) and
   waits up to OBX_SERVER_WAIT_S for its port. TRUE if it runs. */
BOOL obp_server_start(void);

/* Opens the preferences at the File exchange window: OBX_MSG_OPENFILES to a
   running copy, else OBX_PREFS_CMD asynchronously. */
BOOL obp_prefs_open(void);

#endif /* BT_OBXPREFS_H */
