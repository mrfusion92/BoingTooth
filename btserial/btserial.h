/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_BTSERIAL_H
#define BT_BTSERIAL_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/devices.h>
#include <exec/ports.h>
#include <exec/semaphores.h>
#include <exec/execbase.h>
#include <exec/io.h>
#include <devices/serial.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include <devices/boingtooth.h>
#include "../src/common/compiler.h"
#include "../src/serial/ser_ring.h"

/*
 * btserial.device (P5): a serial.device compatible device (AmigaOS 3.1
 * devices/serial.h semantics) on top of one RFCOMM/SPP channel of
 * boingtooth.device, reached only through its public API. No BTstack code, no
 * C library, no libamiga: Exec, DOS, utility and timer calls go through the
 * library bases below.
 *
 * Structure: caller context (ser_dev.c) -> unit process (ser_unit.c main
 * loop) -> ser_io.c (serial.device semantics) and ser_link.c (the link to
 * boingtooth.device). Everything on SerUnit below the "link" comment is
 * touched by the unit process only; the rest is guarded by SerUnit.lock.
 */

#define SER_MAX_UNITS        16
#define SER_RBUF_MIN         64
#define SER_RBUF_MAX         (1024UL * 1024UL)
#define SER_RBUF_DEFAULT     4096            /* default io_RBufLen (RXBUF) */
#define SER_LINKBUF_DEFAULT  16384           /* default ro_RxBufSize (LINKBUF) */
#define SER_PUMP_MAX         1024            /* bytes per receive-pump CMD_READ */
#define SER_PUMP_MIN         64              /* pump only if this much ring space is free */
#define SER_TX_CHUNK         1024            /* bytes per CMD_WRITE to boingtooth.device */
#define SER_TX_INFLIGHT      2               /* concurrent CMD_WRITEs towards boingtooth.device */
#define SER_DEFAULT_BAUD     9600
#define SER_DEFAULT_BRKTIME  250000
#define SER_DEFAULT_CTLCHAR  0x11130000UL    /* xON 0x11, xOFF 0x13 */
#define SER_DEFAULT_READLEN  8
#define SER_DEFAULT_WRITELEN 8
#define SER_DEFAULT_STOPBITS 1
#define SER_DEFAULT_TIMEOUT_S 30
#define SER_UNIT_PRI         3               /* unit process priority */
#define SER_UNIT_STACK       8192
#define SER_CONF_FILE        "ENV:BoingTooth/btserial.config"
#define SER_CONF_LINE_MAX    256

/* RPN limits of the public API (rp_Port values). */
#define SER_RPN_BAUD_CODES   9               /* BTRFC_BAUD_2400 .. BTRFC_BAUD_230400 */

/* New-style device query: devices/newstyle.h if the NDK has it, else the
   values and structure it defines. */
#if defined(__has_include)
#if __has_include(<devices/newstyle.h>)
#include <devices/newstyle.h>
#define SER_HAVE_NEWSTYLE 1
#endif
#endif
#ifndef SER_HAVE_NEWSTYLE
#define NSCMD_DEVICEQUERY    0x4000
#define NSDEVTYPE_SERIAL     11
struct NSDeviceQueryResult {
    ULONG  DevQueryFormat;               /* 0 */
    ULONG  SizeAvailable;                /* size of this structure */
    UWORD  DeviceType;                   /* NSDEVTYPE_* */
    UWORD  DeviceSubType;
    UWORD *SupportedCommands;            /* 0 terminated list */
};
#endif

/* "$VER"-style identity for the ROMTag comes from common/config.h. */
#define SER_DEVICE_NAME      "btserial.device"

enum SerLinkState { SER_LS_IDLE, SER_LS_OPENING, SER_LS_UP, SER_LS_CLOSING, SER_LS_DOWN };

/* CD line mode (btserial.config key CD). */
#define SER_CD_LINK          0               /* CD active while connected */
#define SER_CD_DV            1               /* CD follows the remote DV */

/* Pending link actions queued while ctl_req is busy (bit set in SerUnit.pend). */
#define SER_ACT_PORT         0x01            /* BTRFCP_PORT from current parameters */
#define SER_ACT_MODEM        0x02            /* BTRFCP_MODEM from modem_out */
#define SER_ACT_CLEARRX      0x04            /* BTRFCP_CLEARRX */
#define SER_ACT_CLOSE        0x08            /* RFCCLOSE */
#define SER_ACT_OPEN         0x10            /* RFCOPEN */

/* io_Flags IOSERF_ABORT (devices/serial.h) marks a client request that an
   AbortIO reached while it was active; the unit process acts on it. */

struct SerUnitConf {
    UBYTE  addr[6];
    UBYTE  any_addr;                         /* ADDRESS=ANY (LISTEN only) */
    UBYTE  listen;
    UBYTE  channel;                          /* 0 = SDP lookup */
    UBYTE  use_uuid128;
    UBYTE  has_addr;                         /* ADDRESS or a resolved PAIRED */
    UWORD  uuid16;                           /* default 0x1101 */
    UBYTE  uuid128[16];
    UWORD  paired_index;                     /* 1-based; 0 = not used */
    UBYTE  cd_mode;                          /* SER_CD_* */
    UBYTE  pad;
    ULONG  timeout_s, reconnect_s, rxbuf, linkbuf;
};

/* Startup message: Open waits for the unit process to reply it. */
struct SerStartup {
    struct Message msg;
    struct SerUnit *unit;
    struct IOExtSer *io;
    LONG   result;                           /* 0 or the io_Error for OpenDevice */
};

struct SerUnit {
    struct Unit        unit;                 /* its MsgPort receives queued client requests */
    struct SignalSemaphore lock;             /* guards what BeginIO/AbortIO touch */
    ULONG              number;
    UWORD              opencnt;
    UBYTE              exclusive, sevenwire;
    struct Process    *proc;
    struct SerUnitConf conf;
    struct SerDevBase *base;

    /* serial parameters (current) */
    ULONG  ctlchar, rbuflen, extflags, baud, brktime;
    struct IOTArray termarray;
    UBYTE  term_bitmap[32];                  /* bit n set: byte n ends a read in EOF mode */
    UBYTE  readlen, writelen, stopbits, serflags;
    UBYTE  last_baud_code;                   /* last RPN baud code sent (BTRFC_BAUD_*) */
    UBYTE  pad0[3];

    /* receive (under lock) */
    struct SerRing ring;
    struct MinList reads, writes, breaks;    /* client requests (IOExtSer) */
    UWORD  status;                           /* sticky IO_STATF_OVERRUN / WROTEBREAK, cleared by QUERY */
    UBYTE  pending_rx_error;                 /* SerErr_ParityErr / SerErr_LineErr for the next read */
    UBYTE  tx_xoff;                          /* remote sent xOFF (IO_STATF_XOFFWRITE) */
    UBYTE  rx_xoff_sent;                     /* we sent xOFF (IO_STATF_XOFFREAD) */
    UBYTE  stopped;                          /* CMD_STOP in force */
    UBYTE  rts_off;                          /* 7-wire: RTR dropped by us */
    UBYTE  break_active;                     /* a break is being timed */

    /* link (unit process only) */
    enum SerLinkState link;
    struct MsgPort  *btport;                 /* replies from boingtooth.device */
    struct IOBTReq  *ctl_req;                /* RFCOPEN / RFCCLOSE / RFCSETPARAMS (actions) */
    struct IOBTReq  *wait_req;               /* RFCSETPARAMS with BTRFCP_WAIT */
    struct IOBTReq  *pump_req;               /* CMD_READ */
    struct IOBTReq  *tx_req[SER_TX_INFLIGHT];
    UBYTE            tx_busy[SER_TX_INFLIGHT];
    ULONG            tx_len[SER_TX_INFLIGHT];
    UBYTE           *tx_buf[SER_TX_INFLIGHT];/* masked copy when io_WriteLen < 8, else NULL */
    struct IOExtSer *tx_owner[SER_TX_INFLIGHT]; /* client write the chunk belongs to */
    struct IOExtSer *tx_active;              /* head client write being sent, or NULL */
    ULONG            tx_off;                 /* bytes of tx_active handed to boingtooth.device */
    struct BTRfcOpen   open_args;
    struct BTRfcParams ctl_params, wait_params;
    UBYTE  pend;                             /* SER_ACT_* queued behind ctl_req */
    UBYTE  ctl_action;                       /* SER_ACT_* the running ctl_req performs */
    UBYTE  pump_busy, wait_busy;
    UBYTE  *pump_buf;
    UWORD   handle;                          /* iobt_Handle of the channel */
    UWORD   wait_seq;                        /* last rp_Seq seen */
    UBYTE   modem_in, modem_out;             /* cached for SDCMD_QUERY */
    UBYTE   link_up_seen;                    /* a link was up since the last unit start */
    UBYTE   reconnect_armed;
    struct timerequest *timer_req;           /* break, reconnect (one request, one purpose at a time) */
    struct MsgPort  *timerport;
    UBYTE   timer_purpose;                   /* SER_TMR_* */
    UBYTE   timer_busy;
    UWORD   pad1;
    ULONG   sig_wake;                        /* BeginIO/AbortIO -> unit process (signal mask) */
    ULONG   rx_bytes, tx_bytes;
};

#define SER_TMR_NONE         0
#define SER_TMR_BREAK        1
#define SER_TMR_RECONNECT    2

struct SerDevBase {
    struct Library     lib;
    BPTR               seglist;
    struct ExecBase   *sysbase;
    struct Library    *dosbase, *utilitybase;
    struct SignalSemaphore lock;             /* unit table, open/close */
    struct SerUnit    *units[SER_MAX_UNITS];
};

/* Library bases of this binary (it is separate from boingtooth.device). */
extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;
extern struct Library  *UtilityBase;

/* ---- ser_dev.c ------------------------------------------------------------
   Exec entry points; arguments in the registers the Exec ABI wants. */

struct Library *ser_dev_init(REGARG(struct SerDevBase *base, "d0"),
                             REGARG(BPTR seglist, "a0"),
                             REGARG(struct ExecBase *sys, "a6"));
void  ser_dev_open(REGARG(struct IOExtSer *io, "a1"),
                   REGARG(ULONG unit, "d0"),
                   REGARG(ULONG flags, "d1"),
                   REGARG(struct SerDevBase *base, "a6"));
BPTR  ser_dev_close(REGARG(struct IOExtSer *io, "a1"),
                    REGARG(struct SerDevBase *base, "a6"));
BPTR  ser_dev_expunge(REGARG(struct SerDevBase *base, "a6"));
void  ser_dev_beginio(REGARG(struct IOExtSer *io, "a1"),
                      REGARG(struct SerDevBase *base, "a6"));
LONG  ser_dev_abortio(REGARG(struct IOExtSer *io, "a1"),
                      REGARG(struct SerDevBase *base, "a6"));

/* ---- ser_unit.c ---------------------------------------------------------- */

struct SerUnit *ser_unit_create(struct SerDevBase *base, ULONG unit, struct IOExtSer *io);
void  ser_unit_main(void);                   /* process entry (NP_Entry) */
void  ser_unit_destroy(struct SerUnit *u);   /* last close: stops the process, frees the unit */
void  ser_unit_set_defaults(struct SerUnit *u);

/* ---- ser_io.c: serial.device semantics, unit process ---------------------- */

void  ser_io_handle_requests(struct SerUnit *u);   /* GetMsg from the unit port */
void  ser_io_handle_timer(struct SerUnit *u);      /* break end, reconnect */
void  ser_io_handle_aborts(struct SerUnit *u);     /* IOSERF_ABORT flags */
void  ser_io_schedule(struct SerUnit *u);          /* start tx / pump / xON-xOFF / RTR */
void  ser_io_receive(struct SerUnit *u, const UBYTE *p, ULONG n);   /* under lock */
BOOL  ser_io_try_read(struct SerUnit *u, struct IOExtSer *io);      /* caller context, under lock */
void  ser_io_setparams(struct SerUnit *u, struct IOExtSer *io);     /* SDCMD_SETPARAMS */
void  ser_io_status(struct SerUnit *u, struct IOExtSer *io);        /* SDCMD_QUERY */
void  ser_io_tx_done(struct SerUnit *u, int slot, LONG err);        /* chunk reply from the link */
void  ser_io_fail_writes(struct SerUnit *u, UBYTE error, BOOL all); /* NoDSR / LineErr */
void  ser_io_abort_all(struct SerUnit *u);                          /* teardown: IOERR_ABORTED */
void  ser_io_link_changed(struct SerUnit *u);                       /* modem/line/link change */
UWORD ser_io_io_status(const struct SerUnit *u);                    /* io_Status bits (§5.8) */

/* ---- ser_link.c: link to boingtooth.device -------------------------------- */

void  ser_link_start(struct SerUnit *u);
void  ser_link_open(struct SerUnit *u);
void  ser_link_pump(struct SerUnit *u);
void  ser_link_wait(struct SerUnit *u);
void  ser_link_send_port(struct SerUnit *u);
void  ser_link_send_modem(struct SerUnit *u);
void  ser_link_clear_rx(struct SerUnit *u);
void  ser_link_write(struct SerUnit *u, int slot, const UBYTE *data, ULONG len);
void  ser_link_down(struct SerUnit *u);
void  ser_link_shutdown(struct SerUnit *u);        /* synchronous hang-up and close */
void  ser_link_handle_replies(struct SerUnit *u);  /* GetMsg from btport */
void  ser_link_arm_reconnect(struct SerUnit *u);

/* ---- ser_conf.c ----------------------------------------------------------- */

BOOL  ser_conf_load(struct SerUnitConf *conf, ULONG unit);
BOOL  ser_conf_resolve_paired(struct SerUnit *u);
BOOL  ser_conf_parse_addr(CONST_STRPTR s, UBYTE addr[6]);
BOOL  ser_conf_parse_uuid(CONST_STRPTR s, struct SerUnitConf *conf);

#endif /* BT_BTSERIAL_H */
