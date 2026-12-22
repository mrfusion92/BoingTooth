/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DEVICES_BOINGTOOTH_H
#define DEVICES_BOINGTOOTH_H

/*
 * boingtooth.device - Bluetooth for classic Amiga with PiStorm + Emu68.
 * Public interface, API version 2 (device version 2 or newer).
 *
 * Unit 0 only. Requests are struct IOBTReq (OpenDevice fails with a
 * smaller request). Open from a Process, not a plain Task.
 *
 * Quick-safe commands (served in the caller's context, IOF_QUICK honoured,
 * work while the Bluetooth stack is stopped or busy):
 *   NSCMD_DEVICEQUERY, BTCMD_GETINFO, BTCMD_GETCONFIG, BTCMD_SETCONFIG,
 *   BTCMD_LOGREAD, BTCMD_PADREAD.
 * All other commands are always replied (IOF_QUICK is cleared) and are
 * served by the device's Bluetooth task.
 *
 * Strings are ISO-8859-1 and NUL-terminated. Bluetooth addresses are 6 bytes
 * in display order ([0] is the most significant byte, as printed
 * 00:11:22:33:44:55). Every structure is explicitly padded; there is no
 * implicit padding with GCC, SAS/C or vbcc.
 */

#include <exec/types.h>
#include <exec/io.h>
#include <exec/errors.h>

#define BOINGTOOTH_NAME        "boingtooth.device"
#define BOINGTOOTH_API_VERSION 2        /* lib_Version needed for this header */
/* Commands added within an API version are marked "optional": a device that
   does not have one answers IOERR_NOCMD, and NSCMD_DEVICEQUERY lists the ones
   it has. Everything else of the interface stays as it was. */

/* ---------------------------------------------------------------------- */
/* OpenDevice() flags                                                       */
/* ---------------------------------------------------------------------- */

#define BTOPB_NOSTART   0
#define BTOPF_NOSTART   (1UL << BTOPB_NOSTART)  /* do not start the stack; only
                                                   quick-safe commands, RESIDENT
                                                   and WAITEVENT state events */
#define BTOPB_WEAK      1
#define BTOPF_WEAK      (1UL << BTOPB_WEAK)     /* never starts the stack and never
                                                   keeps it running; every command
                                                   while it runs (API 2) */
/* A weak opener behaves as BTOPF_NOSTART while the stack is not running. It
   does not count when the device decides whether the stack stays up: the
   stack stops when no other opener is left and it is not resident, and
   BTCMD_RESIDENT release without BTRESF_FORCE ignores weak openers. When the
   stack stops, a weak opener's pending requests end with BTIOERR_STOPPED; the
   opener stays open and may use the stack again after the next start. */

/* ---------------------------------------------------------------------- */
/* Commands                                                                 */
/* ---------------------------------------------------------------------- */
/* Standard commands used: CMD_READ, CMD_WRITE (RFCOMM data, see below),
 * CMD_FLUSH (aborts every pending request of this opener), and
 * NSCMD_DEVICEQUERY (devices/newstyle.h). */

#define BTCMD_GETINFO          (CMD_NONSTD + 0)   /*  9 quick */
#define BTCMD_POWER            (CMD_NONSTD + 1)   /* 10 */
#define BTCMD_SETNAME          (CMD_NONSTD + 2)   /* 11 */
#define BTCMD_SETSCAN          (CMD_NONSTD + 3)   /* 12 */
#define BTCMD_GETCONFIG        (CMD_NONSTD + 4)   /* 13 quick */
#define BTCMD_SETCONFIG        (CMD_NONSTD + 5)   /* 14 quick */
#define BTCMD_RESIDENT         (CMD_NONSTD + 6)   /* 15 */
#define BTCMD_WAITEVENT        (CMD_NONSTD + 7)   /* 16 */
#define BTCMD_LOGREAD          (CMD_NONSTD + 8)   /* 17 quick */
#define BTCMD_SNOOP            (CMD_NONSTD + 9)   /* 18 */
                                                  /* 19..23 reserved */
#define BTCMD_INQUIRY          (CMD_NONSTD + 15)  /* 24 */
#define BTCMD_CANCELINQUIRY    (CMD_NONSTD + 16)  /* 25 */
#define BTCMD_PAIR             (CMD_NONSTD + 17)  /* 26 */
#define BTCMD_UNPAIR           (CMD_NONSTD + 18)  /* 27 */
#define BTCMD_LISTPAIRED       (CMD_NONSTD + 19)  /* 28 */
#define BTCMD_CONNECT          (CMD_NONSTD + 20)  /* 29 */
#define BTCMD_DISCONNECT       (CMD_NONSTD + 21)  /* 30 */
#define BTCMD_SETDEVICECONFIG  (CMD_NONSTD + 22)  /* 31 */
#define BTCMD_PAIRREPLY        (CMD_NONSTD + 23)  /* 32 */
                                                  /* 33..39 reserved */
#define BTCMD_PADREAD          (CMD_NONSTD + 31)  /* 40 quick */
#define BTCMD_PADPATCH         (CMD_NONSTD + 32)  /* 41 */
                                                  /* 42..47 reserved */
#define BTCMD_RFCOPEN          (CMD_NONSTD + 39)  /* 48 */
#define BTCMD_RFCCLOSE         (CMD_NONSTD + 40)  /* 49 */
#define BTCMD_RFCSETPARAMS     (CMD_NONSTD + 41)  /* 50 */
                                                  /* 51 reserved (was RFCSTATUS) */
#define BTCMD_RFCSERVICE       (CMD_NONSTD + 43)  /* 52 (API 2) */
                                                  /* 53..55 reserved */
#define BTCMD_STREAMOPEN       (CMD_NONSTD + 47)  /* 56 */
#define BTCMD_STREAMWRITE      (CMD_NONSTD + 48)  /* 57 */
#define BTCMD_STREAMREAD       (CMD_NONSTD + 49)  /* 58 */
#define BTCMD_STREAMCTRL       (CMD_NONSTD + 50)  /* 59 */
#define BTCMD_STREAMCLOSE      (CMD_NONSTD + 51)  /* 60 */
#define BTCMD_VOLUME           (CMD_NONSTD + 52)  /* 61 (API 2, optional) */
                                                  /* 62..63 reserved */
#define BTCMD_LAST             (CMD_NONSTD + 54)  /* 63 */

/*
 * Argument summary (fields of struct IOBTReq; "->" = returned).
 *
 * GETINFO      io_Data=struct BTInfo, io_Length=size (smaller copies a prefix)
 *              -> io_Actual bytes copied.
 * POWER        io_Length=0 off / 1 on. Replied when the controller reached
 *              the state (on: up to 30 s for the firmware download).
 * SETNAME      io_Data=name (STRPTR, <= BT_NAME_LEN-1 chars). Run-time only;
 *              the name at start comes from struct BTConfig.
 * SETSCAN      io_Length=BTSCAN_*, iobt_Arg1=timeout in s for BTSCAN_VISIBLE
 *              (0 = no limit, maximum 3600; when it expires the mode drops to
 *              BTSCAN_CONNECTABLE). Run-time only.
 * GETCONFIG    io_Data=struct BTConfig, io_Length=size,
 *              iobt_Arg1=0 current | BTCFGF_DEFAULTS | BTCFGF_SAVED
 *              -> io_Actual. BTCFGF_SAVED reads ENVARC:, caller must be a Process.
 * SETCONFIG    io_Data=struct BTConfig (bc_Version/bc_Size filled),
 *              iobt_Arg1=0 (run time only) | BTCFGF_USE (also ENV:)
 *              | BTCFGF_SAVE (also ENV: and ENVARC:). File writes need a Process.
 *              Out-of-range values are clamped -> io_Actual=1 if clamped.
 * RESIDENT     io_Length=1: keep the stack running without openers (starts it
 *              if needed; replied when the stack init finished, with its error).
 *              io_Length=0: release; iobt_Arg1=BTRESF_FORCE stops now even with
 *              other openers (their requests end with BTIOERR_STOPPED); without
 *              FORCE and with other openers -> BTIOERR_INUSE (the stack stops
 *              when they close). Replied when the stack has stopped.
 * WAITEVENT    io_Data=array of struct BTEvent, io_Length=bytes (>= one event),
 *              iobt_EventMask=BTEVM_* (becomes this opener's mask; events are
 *              queued only for set classes). Replied as soon as >= 1 event is
 *              queued -> io_Actual=bytes, iobt_Arg1=events still queued.
 *              One pending WAITEVENT per opener (else BTIOERR_BUSY).
 * LOGREAD      io_Data/io_Length=text buffer, io_Offset=first record number
 *              (0 = oldest kept) -> io_Actual bytes of text lines,
 *              iobt_Arg1=next record number, iobt_Arg2=records lost before it.
 * SNOOP        io_Length=0 off / 1 on, io_Data=file name or NULL (setting
 *              BTConfig.bc_SnoopFile). btsnoop format (Wireshark).
 * INQUIRY      iobt_Arg1=seconds (0 = 10, max 60), iobt_Arg2=BTINQF_*.
 *              Results come as BTEV_DEVICE_FOUND / BTEV_NAME events. Replied
 *              when the search ends (also after CANCELINQUIRY) -> io_Actual =
 *              devices found. One search at a time (BTIOERR_BUSY).
 * CANCELINQUIRY  no arguments.
 * PAIR         iobt_Addr/iobt_AddrType, iobt_Arg1=BTPAIRF_* request flags.
 *              Pairing questions arrive as BTEV_PAIR_REQUEST events (answer
 *              with PAIRREPLY). Replied when bonding ended (max 60 s). After a
 *              successful PAIR the device's profiles are connected unless
 *              BTPAIRF_NOCONNECT is set.
 * PAIRREPLY    iobt_Addr, iobt_Arg1=BTPR_ACCEPT/BTPR_REJECT, iobt_Arg2=passkey
 *              (BTPAIRM_PASSKEY_ENTRY), io_Data/io_Length=PIN (BTPAIRM_PIN,
 *              1..16 chars), io_Offset=request id of the BTEV_PAIR_REQUEST
 *              (be_Detail; 0 = no check).
 * UNPAIR       iobt_Addr/iobt_AddrType; iobt_Arg1=BTUNPAIRF_ALL forgets every
 *              device. Disconnects and forgets keys/record.
 * LISTPAIRED   io_Data=array of struct BTDeviceInfo, io_Length=bytes,
 *              iobt_Arg1=BTLISTF_* -> io_Actual bytes, iobt_Arg2=total count.
 *              Records come in pairing order (stable). With a short buffer the
 *              reply is BT_OK with partial data.
 * CONNECT      iobt_Addr/iobt_AddrType, iobt_Arg1=BTPROF_* mask (0 = every
 *              known profile). Replied when connected -> iobt_Handle (ACL/LE).
 * DISCONNECT   iobt_Addr/iobt_AddrType, iobt_Arg1=BTPROF_* (0 = whole link).
 * SETDEVICECONFIG iobt_Addr/iobt_AddrType, io_Data=struct BTDeviceConfig.
 * PADREAD      iobt_Arg1=slot 0..BT_MAX_PADS-1, io_Data=struct BTPadState,
 *              io_Length=size -> io_Actual.
 * PADPATCH     iobt_Arg1=BTPP_GET/BTPP_SET, io_Data=struct BTPadPatch
 *              (lowlevel.library ReadJoyPort patch). Run time;
 *              BTConfig.bc_PadPatch and friends are the state at start.
 * RFCOPEN      iobt_Addr/iobt_AddrType, io_Data/io_Length=struct BTRfcOpen
 *              -> iobt_Handle=channel handle, iobt_Addr = the peer.
 * RFCCLOSE     iobt_Handle.
 * RFCSERVICE   iobt_Arg1=BTRFC_SERVER_OPP, iobt_Arg2=1 claim / 0 release.
 * RFCSETPARAMS iobt_Handle, io_Data=struct BTRfcParams (in and out).
 * CMD_READ     iobt_Handle, io_Data/io_Length -> io_Actual (RFCOMM data).
 * CMD_WRITE    iobt_Handle, io_Data/io_Length -> io_Actual.
 * STREAMOPEN   iobt_Addr/iobt_AddrType (all zero = default audio device),
 *              io_Data=struct BTStreamParams (sp_Kind and wishes in,
 *              negotiated values out) -> iobt_Handle=stream handle.
 * STREAMWRITE  iobt_Handle. A2DP: io_Data=one struct BTAudioChunk,
 *              io_Length=BTCHUNK_HDRSIZE + bach_Bytes. HFP: SCO bytes.
 *              -> io_Actual, io_Offset=BTWS_* status word.
 * STREAMREAD   iobt_Handle, io_Data/io_Length=buffer for struct BTScoRecord
 *              records (HFP) -> io_Actual.
 * STREAMCTRL   iobt_Handle, io_Data=struct BTStreamCtrl, io_Length=size.
 * STREAMCLOSE  iobt_Handle.
 * VOLUME       (optional) absolute volume of the connected A2DP sink; needs no
 *              stream handle, so it works while another program plays.
 *              iobt_Addr=device (all zero = the connected one), iobt_Arg1=
 *              BTVOL_GET / BTVOL_SET, for SET iobt_Arg2=0..BTVOL_MAX
 *              -> iobt_Arg2=volume, iobt_Addr. BTIOERR_NOTCONNECTED: no such
 *              sink connected; BTIOERR_UNSUPPORTED: it has no absolute volume,
 *              or has not told it yet (it does about a second after it
 *              connects, with a BTEV_STREAM_VOLUME event).
 */

/* ---------------------------------------------------------------------- */
/* The request                                                              */
/* ---------------------------------------------------------------------- */

struct IOBTReq {
    struct IOStdReq iobt_Req;          /*  0 standard part (48 bytes)       */
    UBYTE  iobt_Addr[6];               /* 48 Bluetooth address              */
    UBYTE  iobt_AddrType;              /* 54 BTADDR_*                       */
    UBYTE  iobt_Pad0;                  /* 55                                */
    UWORD  iobt_Handle;                /* 56 connection/channel/stream      */
    UWORD  iobt_Pad1;                  /* 58                                */
    ULONG  iobt_Arg1;                  /* 60 command argument               */
    ULONG  iobt_Arg2;                  /* 64 command argument               */
    ULONG  iobt_EventMask;             /* 68 BTEVM_* (WAITEVENT)            */
    LONG   iobt_BTError;               /* 72 detailed error (BTERR or HCI) */
    APTR   iobt_Private;               /* 76 device private, do not touch   */
    ULONG  iobt_Internal;              /* 80 device private, do not touch   */
    ULONG  iobt_Reserved[3];           /* 84 must be 0                      */
};                                     /* 96                                */

#define BTADDR_CLASSIC    0            /* BR/EDR                            */
#define BTADDR_LE_PUBLIC  1
#define BTADDR_LE_RANDOM  2

#define BT_NO_HANDLE      0xFFFF

/* ---------------------------------------------------------------------- */
/* Errors (io_Error, positive). Exec's IOERR_* (negative) are also used:    */
/* IOERR_OPENFAIL, IOERR_ABORTED, IOERR_NOCMD, IOERR_BADLENGTH.             */
/* iobt_BTError holds the detailed code: -BTIOERR_* for these, or           */
/* BTERR_HCI_BASE - status for a Bluetooth (HCI/L2CAP/...) status code.     */
/* ---------------------------------------------------------------------- */

#define BTIOERR_NOTREADY      1   /* controller off or not initialised     */
#define BTIOERR_NOMEM         2   /* out of memory / stack pools full      */
#define BTIOERR_BADHANDLE     3   /* unknown handle                        */
#define BTIOERR_NOTFOUND      4   /* unknown device / address / service    */
#define BTIOERR_BUSY          5   /* operation already running             */
#define BTIOERR_TIMEOUT       6   /* no answer in time (page timeout ...)  */
#define BTIOERR_REJECTED      7   /* remote rejected                       */
#define BTIOERR_AUTHFAIL      8   /* authentication / pairing failed       */
#define BTIOERR_NOTCONNECTED  9   /* no connection                         */
#define BTIOERR_CONNFAIL     10   /* connection failed / lost              */
#define BTIOERR_UNSUPPORTED  11   /* not supported (remote, module, caller) */
#define BTIOERR_LIMIT        12   /* too many connections / streams / baud */
#define BTIOERR_HWFAIL       13   /* Pi hardware / chip does not respond   */
#define BTIOERR_FIRMWARE     14   /* firmware file missing or rejected     */
#define BTIOERR_INUSE        15   /* in use by other openers               */
#define BTIOERR_BADPARAM     16   /* invalid argument                      */
#define BTIOERR_OVERFLOW     17   /* data lost (buffer overrun)            */
#define BTIOERR_CANCELLED    18   /* cancelled by user or by the remote    */
#define BTIOERR_NOTPAIRED    19   /* no link key                           */
#define BTIOERR_PROTOCOL     20   /* protocol error from the remote        */
#define BTIOERR_STOPPED      21   /* stack stopped / stopping              */
#define BTIOERR_INTERNAL     22   /* internal error (see BoingTooth LOG)   */
#define BTIOERR_FILE         23   /* file I/O error (settings, snoop)      */

#define BTERR_HCI_BASE    (-0x100) /* iobt_BTError = BTERR_HCI_BASE - status */

/* ---------------------------------------------------------------------- */
/* Limits                                                                   */
/* ---------------------------------------------------------------------- */

#define BT_NAME_LEN       64       /* names incl. NUL                       */
#define BT_MAX_CONNECTIONS 7
#define BT_MAX_PADS       4
#define BTPAD_SLOTS       BT_MAX_PADS
#define BTPAD_AXES        6

/* ---------------------------------------------------------------------- */
/* States                                                                   */
/* ---------------------------------------------------------------------- */

#define BTRUN_STOPPED     0        /* no Bluetooth task                     */
#define BTRUN_STARTING    1        /* task running the inits                */
#define BTRUN_RUNNING     2
#define BTRUN_STOPPING    3
#define BTRUN_FAILED      4        /* last start failed (bi_LastError)      */

#define BTCTRL_OFF          0
#define BTCTRL_INITIALIZING 1      /* reset, firmware download, setup       */
#define BTCTRL_WORKING      2
#define BTCTRL_HALTING      3
#define BTCTRL_SLEEPING     4
#define BTCTRL_ERROR        5      /* recovery failed; POWER on retries      */

#define BTSCAN_OFF          0      /* neither connectable nor visible       */
#define BTSCAN_CONNECTABLE  1      /* paired devices can reconnect          */
#define BTSCAN_VISIBLE      2      /* connectable, discoverable, pairable   */

/* ---------------------------------------------------------------------- */
/* Modules (log, BTInfo module masks, BTEV_ERROR)                           */
/* ---------------------------------------------------------------------- */

#define BTMOD_DEV     0
#define BTMOD_CFG     1
#define BTMOD_HW      2
#define BTMOD_PORT    3
#define BTMOD_STACK   4            /* BTstack's own log                     */
#define BTMOD_CORE    5
#define BTMOD_HID     6
#define BTMOD_INPUT   7
#define BTMOD_PAD     8
#define BTMOD_SER     9
#define BTMOD_AUD    10
#define BTMOD_COUNT  11

#define BTMOD_SERIAL  BTMOD_SER    /* long forms of the same two modules    */
#define BTMOD_AUDIO   BTMOD_AUD

#define BTLOG_ERROR   0
#define BTLOG_WARN    1
#define BTLOG_INFO    2
#define BTLOG_DEBUG   3

/* ---------------------------------------------------------------------- */
/* Profiles                                                                 */
/* ---------------------------------------------------------------------- */

#define BTPROFB_HID     0          /* classic HID host                      */
#define BTPROFB_HOGP    1          /* HID over GATT (BLE)                   */
#define BTPROFB_SPP     2
#define BTPROFB_A2DP    3          /* we are source                         */
#define BTPROFB_AVRCP   4          /* we are target                         */
#define BTPROFB_HFP     5          /* we are audio gateway                  */
#define BTPROFB_BAS     6          /* battery service (LE)                  */
#define BTPROFB_OPP     7          /* OBEX Object Push (API 2)              */
                                   /* bit 8 reserved (OBEX File Transfer)   */
#define BTPROFB_NONE    0xFF

#define BTPROF_HID      (1U << BTPROFB_HID)
#define BTPROF_HOGP     (1U << BTPROFB_HOGP)
#define BTPROF_SPP      (1U << BTPROFB_SPP)
#define BTPROF_A2DP     (1U << BTPROFB_A2DP)
#define BTPROF_AVRCP    (1U << BTPROFB_AVRCP)
#define BTPROF_HFP      (1U << BTPROFB_HFP)
#define BTPROF_BAS      (1U << BTPROFB_BAS)
#define BTPROF_OPP      (1U << BTPROFB_OPP)

/* Device kinds (from class of device / appearance / HID descriptor) */
#define BTKIND_OTHER      0
#define BTKIND_KEYBOARD   1
#define BTKIND_MOUSE      2
#define BTKIND_COMBO      3        /* keyboard with pointer                 */
#define BTKIND_GAMEPAD    4
#define BTKIND_HEADPHONES 5
#define BTKIND_HEADSET    6        /* with microphone                       */
#define BTKIND_SPEAKER    7
#define BTKIND_SERIAL     8
#define BTKIND_PHONE      9
#define BTKIND_COMPUTER  10

/* ---------------------------------------------------------------------- */
/* GETINFO                                                                  */
/* ---------------------------------------------------------------------- */

#define BTINFO_VERSION 1

/* bi_Transport bits */
#define BTTRF_POLL      0x01
#define BTTRF_IRQ       0x02
#define BTTRF_DMA_TX    0x04
#define BTTRF_DMA_RX    0x08

/* bi_AddrSource */
#define BTADDRSRC_UNKNOWN 0
#define BTADDRSRC_CHIP    1        /* valid address in the chip             */
#define BTADDRSRC_MAC     2        /* derived from the board MAC            */
#define BTADDRSRC_SERIAL  3        /* derived from the board serial         */

/* bi_PowerFlags */
#define BTPWF_FROM_DT   0x01       /* power pin read from the device tree   */
#define BTPWF_SHARED    0x02       /* line shared with Wi-Fi (never off)    */
#define BTPWF_WAS_ON    0x04       /* line was already on at start          */

struct BTInfo {
    UWORD bi_Version;          /*   0 BTINFO_VERSION                        */
    UWORD bi_Size;             /*   2 sizeof(struct BTInfo)                 */
    UWORD bi_DevVersion;       /*   4 device lib_Version                    */
    UWORD bi_DevRevision;      /*   6                                       */
    UBYTE bi_RunState;         /*   8 BTRUN_*                               */
    UBYTE bi_CtrlState;        /*   9 BTCTRL_*                              */
    UBYTE bi_ScanMode;         /*  10 BTSCAN_*                              */
    UBYTE bi_Transport;        /*  11 BTTRF_*                               */
    ULONG bi_Baud;             /*  12 current UART speed                    */
    ULONG bi_UartClock;        /*  16 PL011 clock, Hz                       */
    UBYTE bi_Addr[6];          /*  20 controller address                    */
    UBYTE bi_AddrSource;       /*  26 BTADDRSRC_*                           */
    UBYTE bi_PowerPin;         /*  27 expander pin, 0xFF unknown            */
    UBYTE bi_PowerFlags;       /*  28 BTPWF_*                               */
    UBYTE bi_DmaTx;            /*  29 DMA channel, 0xFF none                */
    UBYTE bi_DmaRx;            /*  30                                       */
    UBYTE bi_Connections;      /*  31 open ACL/LE links                     */
    UWORD bi_Irq;              /*  32 interrupt id, 0 none                  */
    UWORD bi_HciVersion;       /*  34                                       */
    UWORD bi_HciRevision;      /*  36                                       */
    UWORD bi_LmpVersion;       /*  38                                       */
    UWORD bi_LmpSubversion;    /*  40 identifies the chip                   */
    UWORD bi_Manufacturer;     /*  42 company id                            */
    ULONG bi_PeriphBase;       /*  44 CPU address of the peripherals        */
    ULONG bi_UartBase;         /*  48 CPU address of the PL011              */
    UBYTE bi_Paired;           /*  52 paired devices                        */
    UBYTE bi_MaxConnections;   /*  53                                       */
    UBYTE bi_Snoop;            /*  54 HCI snoop active                      */
    UBYTE bi_LogLevel;         /*  55 BTLOG_*                               */
    ULONG bi_ModulesUp;        /*  56 1 << BTMOD_* of running modules       */
    ULONG bi_ModulesFailed;    /*  60 1 << BTMOD_* that failed to init      */
    LONG  bi_LastError;        /*  64 last fatal error (iobt_BTError form)  */
    ULONG bi_RxBytes;          /*  68 UART bytes received                   */
    ULONG bi_TxBytes;          /*  72 UART bytes sent                       */
    ULONG bi_RxErrors;         /*  76 overrun/framing/parity                */
    ULONG bi_HwErrors;         /*  80 HCI hardware errors / chip resets     */
    ULONG bi_Uptime;           /*  84 seconds since the stack started       */
    ULONG bi_StackUsed;        /*  88 BT task stack high-water mark, bytes  */
    ULONG bi_StackSize;        /*  92                                       */
    char  bi_Model[48];        /*  96 Pi model (device tree)                */
    char  bi_Firmware[32];     /* 144 firmware file loaded, "" none         */
    char  bi_Name[BT_NAME_LEN];/* 176 local name                            */
    ULONG bi_TimerLateMax;     /* 240 worst timer.device lateness of the run loop, ms */
    ULONG bi_AudState;         /* 244 bytes: A2DP BTSS_*, HFP BTSS_*, BTCODEC_*, SBC bitpool max */
    ULONG bi_AudRate;          /* 248 A2DP sample rate, Hz, 0 none          */
    ULONG bi_AudLoss;          /* 252 A2DP underruns << 16 | drops (each saturated at 65535) */
};                             /* 256                                       */

/* ---------------------------------------------------------------------- */
/* GETCONFIG / SETCONFIG                                                    */
/* ---------------------------------------------------------------------- */

#define BTCONFIG_VERSION 1

#define BTCFGF_USE       0x01      /* SETCONFIG: write ENV:                 */
#define BTCFGF_SAVE      0x02      /* SETCONFIG: write ENV: and ENVARC:     */
#define BTCFGF_DEFAULTS  0x10      /* GETCONFIG: built-in defaults          */
#define BTCFGF_SAVED     0x20      /* GETCONFIG: contents of ENVARC:        */

#define BTPAIRMODE_ASK   0         /* every pairing goes to the prefs       */
#define BTPAIRMODE_AUTO  1         /* accept "just works" without asking    */

#define BTAQ_STANDARD    0         /* SBC bitpool cap 35 (A2DP "middle")    */
#define BTAQ_HIGH        1         /* SBC bitpool cap 53                    */
#define BTAQ_LOW         2         /* SBC bitpool cap 24                    */

#define BTTRANS_AUTO     0         /* best available                        */
#define BTTRANS_POLL     1         /* polling only                          */
#define BTTRANS_IRQ      2         /* interrupts, no DMA                    */
#define BTTRANS_DMA      3         /* DMA (with interrupts if available)    */

#define BTPAD_PORT_NONE  0xFF      /* bc_PadSlotPort: slot not mapped       */

struct BTConfig {
    UWORD bc_Version;          /*   0 BTCONFIG_VERSION                      */
    UWORD bc_Size;             /*   2 sizeof(struct BTConfig)               */
    char  bc_Name[BT_NAME_LEN];/*   4 local name                            */
    UBYTE bc_ScanMode;         /*  68 BTSCAN_* at start                     */
    UBYTE bc_AutoReconnect;    /*  69 reconnect paired devices              */
    UWORD bc_VisibleTimeout;   /*  70 s, 0 = no limit (default 180)         */
    UBYTE bc_RebootKeys;       /*  72 unused: per keyboard, BTDCF_REBOOT_KEYS */
    UBYTE bc_PadPatch;         /*  73 ReadJoyPort patch at start            */
    UWORD bc_MouseSpeed;       /*  74 percent, 25..400                      */
    UBYTE bc_PairingMode;      /*  76 BTPAIRMODE_*                          */
    UBYTE bc_LegacyPin;        /*  77 allow PIN pairing (pre-2.1 devices)   */
    UBYTE bc_AudioQuality;     /*  78 BTAQ_* (default BTAQ_HIGH)            */
    UBYTE bc_Wideband;         /*  79 prefer mSBC for the microphone        */
    UBYTE bc_Transport;        /*  80 BTTRANS_* (next start)                */
    UBYTE bc_LogLevel;         /*  81 BTLOG_*                               */
    UBYTE bc_Snoop;            /*  82 HCI snoop at start                    */
    BYTE  bc_TaskPri;          /*  83 BT task priority (-5..30, next start) */
    ULONG bc_Baud;             /*  84 0 = automatic (next start)            */
    char  bc_SnoopFile[108];   /*  88                                       */
    UBYTE bc_PadSlotPort[4];   /* 196 slot -> Amiga port 0..3, 0xFF none    */
    UBYTE bc_PadPortMode[4];   /* 200 per port: BTPP_MERGE / BTPP_REPLACE   */
    UBYTE bc_KeyRepeat;        /* 204 default 1                             */
    UBYTE bc_SerialService;    /* 205 SPP service offered, default 1        */
    UBYTE bc_Pad[2];           /* 206                                       */
    UBYTE bc_Reserved[48];     /* 208 must be 0                             */
};                             /* 256                                       */

/* ---------------------------------------------------------------------- */
/* RESIDENT                                                                 */
/* ---------------------------------------------------------------------- */

#define BTRESF_FORCE     0x01

/* ---------------------------------------------------------------------- */
/* Inquiry, pairing, device list                                            */
/* ---------------------------------------------------------------------- */

#define BTINQF_CLASSIC   0x01
#define BTINQF_LE        0x02
#define BTINQF_NAMES     0x04      /* resolve names of found devices        */
#define BTINQF_LIMITED   0x08      /* limited discoverable devices only     */
#define BTINQF_ALL       (BTINQF_CLASSIC | BTINQF_LE | BTINQF_NAMES)

/* PAIR request flags (iobt_Arg1) and BTEV_PAIR_REQUEST flags (Pair.Flags) */
#define BTPAIRF_MITM      0x01     /* require protection against MITM       */
#define BTPAIRF_INCOMING  0x02     /* event: started by the remote          */
#define BTPAIRF_LE        0x04     /* LE (SMP) pairing                      */
#define BTPAIRF_SC        0x08     /* secure connections                    */
#define BTPAIRF_PIN16     0x10     /* remote needs a 16-digit PIN           */
#define BTPAIRF_PIN0000   0x20     /* PAIR: try PIN 0000 without asking     */
#define BTPAIRF_NOCONNECT 0x40     /* PAIR: do not connect the profiles     */
#define BTPAIRF_TYPEONDEVICE 0x80  /* event: code is typed on the remote    */

/* Pairing methods (BTEV_PAIR_REQUEST Pair.Method) */
#define BTPAIRM_NUMERIC         1  /* confirm that Value is shown remotely  */
#define BTPAIRM_PASSKEY_DISPLAY 2  /* show Value; user types it remotely    */
#define BTPAIRM_PASSKEY_ENTRY   3  /* user enters the remote's passkey      */
#define BTPAIRM_PIN             4  /* legacy PIN                            */
#define BTPAIRM_JUSTWORKS       5  /* confirm pairing without a code        */
#define BTPAIRM_AUTHORIZE       6  /* allow a service connection            */

/* PAIRREPLY iobt_Arg1 */
#define BTPR_REJECT  0
#define BTPR_ACCEPT  1

/* UNPAIR iobt_Arg1 */
#define BTUNPAIRF_ALL      0x01    /* forget every paired device            */

/* LISTPAIRED iobt_Arg1 */
#define BTLISTF_PAIRED     0x01
#define BTLISTF_CONNECTED  0x02    /* also connected, not paired            */
#define BTLISTF_FOUND      0x04    /* found by the last inquiry, not paired */

/* bd_Flags / Found.Flags */
#define BTDF_PAIRED      0x0001
#define BTDF_BONDED      0x0002    /* keys stored                           */
#define BTDF_TRUSTED     0x0004
#define BTDF_CONNECTED   0x0008
#define BTDF_LE          0x0010
#define BTDF_SC          0x0020    /* secure connections                    */
#define BTDF_FOUND       0x0040
#define BTDF_LEGACY      0x0080    /* pre-2.1, PIN pairing                  */

/* dc_Flags */
#define BTDCF_AUTOCONNECT   0x0001 /* reconnect at start / when seen        */
#define BTDCF_TRUSTED       0x0002 /* services need no authorisation        */
#define BTDCF_INPUT         0x0004 /* deliver its input to input.device     */
#define BTDCF_AUDIO_DEFAULT 0x0008 /* default device of boingtooth.audio    */
#define BTDCF_SWAP_BUTTONS  0x0010 /* mouse: swap left/right                */
#define BTDCF_INVERT_WHEEL  0x0020
#define BTDCF_SWAP_ALTGUI   0x0040 /* keyboard: swap Alt and GUI keys       */
#define BTDCF_PAD_SWAP_AB   0x0080 /* gamepad: swap the A and B buttons     */
#define BTDCF_REBOOT_KEYS   0x0100 /* keyboard: Ctrl+Alt+Del reboots        */

#define BTPADSLOT_NEVER  (-1)      /* dc_PadSlot: never used as a pad       */
#define BTPADSLOT_AUTO   0         /* dc_PadSlot: first free slot           */

#define BTPADL_AUTO       0        /* dc_PadLayout: detected from the device */
#define BTPADL_ANDROID    1
#define BTPADL_SEQUENTIAL 2
#define BTPADL_DS         3

struct BTDeviceConfig {
    UWORD dc_Flags;            /*  0 BTDCF_*                                */
    BYTE  dc_PadSlot;          /*  2 0 auto, 1..4 slot, -1 never            */
    UBYTE dc_PadLayout;        /*  3 BTPADL_*                               */
    UWORD dc_MouseSpeed;       /*  4 percent, 0 = global                    */
    UWORD dc_Pad;              /*  6                                        */
    char  dc_Alias[24];        /*  8 user's name, "" = device name          */
};                             /* 32                                        */

/* bd_Signal, Signal.Level: the link now, read every few seconds while it is
   up. The value that goes with it has two scales: LE dBm; classic (BTADDR_CLASSIC)
   dB above (+) or below (-) the controller's ideal range, 0 = inside it. */
#define BTSIGNAL_UNKNOWN 0         /* not connected, not read yet, or a device
                                      version without it                    */
#define BTSIGNAL_WEAK    1
#define BTSIGNAL_FAIR    2
#define BTSIGNAL_GOOD    3

struct BTDeviceInfo {
    UBYTE bd_Addr[6];          /*   0                                       */
    UBYTE bd_AddrType;         /*   6 BTADDR_*                              */
    UBYTE bd_Kind;             /*   7 BTKIND_*                              */
    ULONG bd_ClassOfDevice;    /*   8 0 for LE                              */
    UWORD bd_Appearance;       /*  12 LE appearance, 0 unknown              */
    UWORD bd_Flags;            /*  14 BTDF_*                                */
    UWORD bd_Profiles;         /*  16 BTPROF_* supported                    */
    UWORD bd_ActiveProfiles;   /*  18 BTPROF_* connected                    */
    UWORD bd_Handle;           /*  20 link handle or BT_NO_HANDLE           */
    BYTE  bd_Rssi;             /*  22 dBm in the last search, 127 unknown   */
    UBYTE bd_Battery;          /*  23 percent, 0xFF unknown                 */
    ULONG bd_LastSeen;         /*  24 s since 1-Jan-1978, 0 never           */
    char  bd_Name[BT_NAME_LEN];/*  28                                       */
    struct BTDeviceConfig bd_Config; /* 92                                  */
    UBYTE bd_Signal;           /* 124 BTSIGNAL_*, while connected           */
    BYTE  bd_SignalDb;         /* 125 see BTSIGNAL_*                        */
    UWORD bd_Reserved;         /* 126                                       */
};                             /* 128                                       */

/* ---------------------------------------------------------------------- */
/* Gamepads                                                                 */
/* ---------------------------------------------------------------------- */

#define BTPSF_CONNECTED  0x01
#define BTPSF_ANALOG     0x02      /* has analog axes                       */
#define BTPSF_MAPPED     0x04      /* served through ReadJoyPort ps_Port    */

#define BTHAT_CENTER     0xFF      /* ps_Hat: 0 = up, 1 = up-right, ... 7   */

/* ps_Axes[] indices */
#define BTPAD_AX_LX      0
#define BTPAD_AX_LY      1
#define BTPAD_AX_RX      2
#define BTPAD_AX_RY      3
#define BTPAD_AX_LT      4
#define BTPAD_AX_RT      5

/* ps_Buttons bits (normalised layout, see the HID design) */
#define BTPAD_B_SOUTH    (1UL << 0)   /* A / Cross              (red)    */
#define BTPAD_B_EAST     (1UL << 1)   /* B / Circle             (blue)   */
#define BTPAD_B_WEST     (1UL << 2)   /* X / Square             (green)  */
#define BTPAD_B_NORTH    (1UL << 3)   /* Y / Triangle           (yellow) */
#define BTPAD_B_L1       (1UL << 4)   /* reverse                         */
#define BTPAD_B_R1       (1UL << 5)   /* forward                         */
#define BTPAD_B_L2       (1UL << 6)
#define BTPAD_B_R2       (1UL << 7)
#define BTPAD_B_SELECT   (1UL << 8)   /* Back / View / Share / Minus     */
#define BTPAD_B_START    (1UL << 9)   /* Start / Menu / Options / Plus   */
#define BTPAD_B_L3       (1UL << 10)
#define BTPAD_B_R3       (1UL << 11)
#define BTPAD_B_HOME     (1UL << 12)  /* PS / Xbox / Home                */
#define BTPAD_B_MISC     (1UL << 13)  /* touchpad click / Capture        */
#define BTPAD_B_UP       (1UL << 14)  /* D-pad or hat                    */
#define BTPAD_B_DOWN     (1UL << 15)
#define BTPAD_B_LEFT     (1UL << 16)
#define BTPAD_B_RIGHT    (1UL << 17)
#define BTPAD_B_EXTRA0   (1UL << 18)  /* generic buttons without a role  */
#define BTPAD_B_EXTRA1   (1UL << 19)
#define BTPAD_B_EXTRA2   (1UL << 20)
#define BTPAD_B_EXTRA3   (1UL << 21)
#define BTPAD_B_EXTRA4   (1UL << 22)
#define BTPAD_B_EXTRA5   (1UL << 23)
#define BTPAD_B_EXTRA6   (1UL << 24)
#define BTPAD_B_EXTRA7   (1UL << 25)
#define BTPAD_B_EXTRA8   (1UL << 26)
#define BTPAD_B_EXTRA9   (1UL << 27)
#define BTPAD_B_EXTRA10  (1UL << 28)
#define BTPAD_B_EXTRA11  (1UL << 29)
#define BTPAD_B_EXTRA12  (1UL << 30)
#define BTPAD_B_EXTRA13  (1UL << 31)

struct BTPadState {
    UBYTE ps_Slot;             /*  0 0..BT_MAX_PADS-1                       */
    UBYTE ps_Flags;            /*  1 BTPSF_*                                */
    BYTE  ps_Port;             /*  2 ReadJoyPort port or -1                 */
    UBYTE ps_Layout;           /*  3 BTPADL_* in use (not BTPADL_AUTO)      */
    ULONG ps_Buttons;          /*  4 BTPAD_B_*                              */
    UBYTE ps_Hat;              /*  8 0..7 clockwise from up, BTHAT_CENTER   */
    UBYTE ps_Battery;          /*  9 percent, 0xFF unknown                  */
    UWORD ps_Vendor;           /* 10 0 if unknown                           */
    UWORD ps_Product;          /* 12 0 if unknown                           */
    UWORD ps_Pad;              /* 14                                        */
    WORD  ps_Axes[BTPAD_AXES]; /* 16 BTPAD_AX_*, -32768..32767              */
    ULONG ps_JoyPort;          /* 28 value ReadJoyPort() returns (CD32 word)*/
    UBYTE ps_Addr[6];          /* 32                                        */
    UWORD ps_Pad2;             /* 38                                        */
    char  ps_Name[32];         /* 40                                        */
    ULONG ps_Seq;              /* 72 incremented on every report            */
    ULONG ps_Reserved;         /* 76                                        */
};                             /* 80                                        */

#define BTPP_GET         0         /* PADPATCH iobt_Arg1 / pp_Action        */
#define BTPP_SET         1
#define BTPP_MERGE       0         /* native result ORed with the BT pad    */
#define BTPP_REPLACE     1         /* BT pad replaces the native port       */

struct BTPadPatch {
    UBYTE pp_Action;           /*  0 BTPP_GET / BTPP_SET                    */
    UBYTE pp_Enable;           /*  1 patch wanted                           */
    BYTE  pp_SlotPort[BTPAD_SLOTS]; /* 2 port 0..3 per slot, -1 not mapped  */
    UBYTE pp_PortMode[4];      /*  6 BTPP_MERGE / BTPP_REPLACE per port     */
    UBYTE pp_Installed;        /* 10 out: patch currently in the vector     */
    UBYTE pp_Stuck;            /* 11 out: removal deferred, pass-through    */
    UBYTE pp_Reserved[4];      /* 12                                        */
};                             /* 16                                        */

/* ---------------------------------------------------------------------- */
/* RFCOMM / serial                                                          */
/* ---------------------------------------------------------------------- */

/* BTCMD_RFCOPEN: io_Data = struct BTRfcOpen, io_Length = sizeof(struct
   BTRfcOpen). In: iobt_Addr (connect: remote; listen: remote filter unless
   BTRFCF_ANYADDR). Out: iobt_Handle, iobt_Addr (the peer), fields marked
   "out". */
#define BTRFC_OPEN_VERSION   1

#define BTRFCF_LISTEN        0x0001   /* wait for an incoming connection to our SPP server */
#define BTRFCF_ANYADDR       0x0002   /* listen: accept any (paired or newly paired) address */
#define BTRFCF_UUID128       0x0004   /* connect: SDP search uses ro_Uuid128 */
#define BTRFCF_SERVER        0x0008   /* listen: ro_Channel = our server channel (BTRFC_SERVER_*), API 2 */

#define BTRFC_SERVER_SPP     1        /* our RFCOMM server channels (2: HFP AG, 4: reserved) */
#define BTRFC_SERVER_OPP     3

/* BTCMD_RFCSERVICE: iobt_Arg1 = BTRFC_SERVER_OPP, iobt_Arg2 = 1 claim /
   0 release. While claimed, the service's SDP record is offered and
   incoming connections on that channel go only to the claimer's listeners
   (RFCOPEN with BTRFCF_LISTEN | BTRFCF_SERVER). One claimer (BTERR_INUSE);
   claiming twice is not an error; the claim ends when the opener closes
   the device or the stack stops. */

struct BTRfcOpen {
    UWORD ro_Version;        /*  0 BTRFC_OPEN_VERSION                      */
    UWORD ro_Flags;          /*  2 BTRFCF_*                                */
    UBYTE ro_Channel;        /*  4 in: remote server channel, 0 = SDP lookup; out: channel used */
    UBYTE ro_Pad0;           /*  5                                         */
    UWORD ro_Uuid16;         /*  6 SDP service class, 0 = 0x1101 (SPP)     */
    UBYTE ro_Uuid128[16];    /*  8                                         */
    ULONG ro_Timeout;        /* 24 ms; 0 = default (connect 30000, listen: none) */
    ULONG ro_RxBufSize;      /* 28 device-side receive ring; 0 = 16384; 2048..65536 */
    UWORD ro_MaxFrame;       /* 32 out: RFCOMM max frame size              */
    UBYTE ro_Incoming;       /* 34 out: 1 if the remote connected to us    */
    UBYTE ro_Pad1;           /* 35                                         */
    char  ro_ServiceName[32];/* 36 out: SDP service name, may be empty     */
    ULONG ro_Deadline;       /* 68 private to boingtooth.device, set to 0  */
};                           /* 72                                         */

/* BTCMD_RFCCLOSE: iobt_Handle. Queued writes are sent first (at most 2 s),
   then the channel is closed. The handle is invalid afterwards. */

/* CMD_READ on iobt_Handle: completes as soon as >= 1 byte is available,
   io_Actual <= io_Length. Error BTERR_NOTCONNECTED when the channel closed
   and nothing is buffered. CMD_WRITE on iobt_Handle: completes when all
   bytes are handed to the stack. io_Length == -1 is not supported
   (IOERR_BADLENGTH). */

/* BTCMD_RFCSETPARAMS: iobt_Handle, io_Data = struct BTRfcParams. Applies the
   actions in rp_Set, then returns the channel status (always). rp_Set == 0
   is a pure status query. With BTRFCP_WAIT the request completes only when
   the channel's change sequence differs from rp_Seq (modem/line/port change,
   close). */
#define BTRFC_PARAMS_VERSION 1

#define BTRFCP_PORT      0x0001  /* send RPN with rp_Port */
#define BTRFCP_MODEM     0x0002  /* send MSC with rp_ModemOut */
#define BTRFCP_LINE      0x0004  /* send RLS with rp_LineOut */
#define BTRFCP_RXBUF     0x0008  /* resize device ring to rp_RxBufSize */
#define BTRFCP_CLEARRX   0x0010  /* discard buffered received data */
#define BTRFCP_RXPAUSE   0x0020  /* stop granting credits */
#define BTRFCP_RXRESUME  0x0040  /* grant credits again */
#define BTRFCP_QUERYPEER 0x0080  /* ask the remote for its port configuration (RPN query) */
#define BTRFCP_WAIT      0x8000  /* complete on change (see above) */

/* RPN baud codes (= RFCOMM / BTstack rpn_baud_t) */
#define BTRFC_BAUD_2400   0
#define BTRFC_BAUD_4800   1
#define BTRFC_BAUD_7200   2
#define BTRFC_BAUD_9600   3
#define BTRFC_BAUD_19200  4
#define BTRFC_BAUD_38400  5
#define BTRFC_BAUD_57600  6
#define BTRFC_BAUD_115200 7
#define BTRFC_BAUD_230400 8

#define BTRFC_PARITY_NONE  0
#define BTRFC_PARITY_ODD   1
#define BTRFC_PARITY_EVEN  2
#define BTRFC_PARITY_MARK  3
#define BTRFC_PARITY_SPACE 4

#define BTRFC_FC_XONXOFF_IN  0x01   /* = RPN flow-control bits */
#define BTRFC_FC_XONXOFF_OUT 0x02
#define BTRFC_FC_RTR_IN      0x04
#define BTRFC_FC_RTR_OUT     0x08
#define BTRFC_FC_RTC_IN      0x10
#define BTRFC_FC_RTC_OUT     0x20

/* modem signals (= RFCOMM MSC bits, EA bit excluded) */
#define BTRFC_MS_FC   0x02
#define BTRFC_MS_RTC  0x04   /* DTR/DSR */
#define BTRFC_MS_RTR  0x08   /* RTS/CTS */
#define BTRFC_MS_IC   0x40   /* RI */
#define BTRFC_MS_DV   0x80   /* DCD */
#define BTRFC_MS_DEFAULT (BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_DV)

/* line status */
#define BTRFC_LS_OVERRUN 0x01
#define BTRFC_LS_PARITY  0x02
#define BTRFC_LS_FRAMING 0x04

/* rp_State and BTEvent Rfc.State */
#define BTRFC_STATE_CONNECTING 1
#define BTRFC_STATE_OPEN       2
#define BTRFC_STATE_CLOSING    3
#define BTRFC_STATE_CLOSED     4

struct BTRfcPortCfg {
    UBYTE pc_Baud;       /* 0 BTRFC_BAUD_* */
    UBYTE pc_DataBits;   /* 1 5..8 */
    UBYTE pc_StopBits;   /* 2 1 or 2 (2 means 1.5 with 5 data bits) */
    UBYTE pc_Parity;     /* 3 BTRFC_PARITY_* */
    UBYTE pc_FlowCtl;    /* 4 BTRFC_FC_* */
    UBYTE pc_Xon;        /* 5 */
    UBYTE pc_Xoff;       /* 6 */
    UBYTE pc_Valid;      /* 7 0: nothing received yet; 1: set by remote RPN
                               command; 2: remote's answer to BTRFCP_QUERYPEER */
};                       /* 8 */

struct BTRfcParams {
    UWORD rp_Version;          /*  0 BTRFC_PARAMS_VERSION                   */
    UWORD rp_Set;              /*  2 BTRFCP_*                               */
    struct BTRfcPortCfg rp_Port;   /*  4 in, for BTRFCP_PORT (pc_Valid ignored) */
    UBYTE rp_ModemOut;         /* 12 in (BTRFCP_MODEM) and out: our signals */
    UBYTE rp_LineOut;          /* 13 in (BTRFCP_LINE): BTRFC_LS_*           */
    UWORD rp_Seq;              /* 14 in (BTRFCP_WAIT): last seen; out: current */
    ULONG rp_RxBufSize;        /* 16 in (BTRFCP_RXBUF) and out              */
    UBYTE rp_State;            /* 20 out: BTRFC_STATE_*                     */
    UBYTE rp_ModemIn;          /* 21 out: remote signals                    */
    UBYTE rp_LineIn;           /* 22 out: remote RLS + local overrun since last report */
    UBYTE rp_Pad;              /* 23                                        */
    UWORD rp_MaxFrame;         /* 24 out                                    */
    UWORD rp_Pad2;             /* 26                                        */
    struct BTRfcPortCfg rp_Peer;   /* 28 out: last port configuration from the remote */
    ULONG rp_RxAvail;          /* 36 out: bytes buffered in boingtooth.device */
    ULONG rp_TxPending;        /* 40 out: bytes in queued writes not yet sent */
    ULONG rp_RxBytes;          /* 44 out                                    */
    ULONG rp_TxBytes;          /* 48 out                                    */
};                             /* 52                                        */

/* ---------------------------------------------------------------------- */
/* Audio streams                                                            */
/* ---------------------------------------------------------------------- */

/* BTCMD_VOLUME iobt_Arg1 and the largest volume. The volume is the sink's own:
   connecting never changes it, and its buttons change it at any time. Every
   change, from either side, is a BTEV_STREAM_VOLUME event. */
#define BTVOL_GET            0
#define BTVOL_SET            1
#define BTVOL_MAX            127

/* Stream kinds (BTStreamParams.sp_Kind) */
#define BTSTREAM_A2DP        1   /* A2DP source to a sink (headphones/speaker) */
#define BTSTREAM_HFP         2   /* HFP AG audio (SCO) to a headset */

/* Codecs */
#define BTCODEC_NONE         0
#define BTCODEC_SBC          1   /* A2DP SBC */
#define BTCODEC_CVSD         2   /* HFP narrow band: 8 kHz, 16-bit little-endian PCM on HCI */
#define BTCODEC_MSBC         3   /* HFP wide band: 16 kHz mSBC in H2 frames (60 bytes) */

/* SBC channel modes / allocation (A2DP values, same as the SBC header) */
#define BTSBC_MONO           0
#define BTSBC_DUAL           1
#define BTSBC_STEREO         2
#define BTSBC_JOINT          3
#define BTSBC_LOUDNESS       0
#define BTSBC_SNR            1

/* BTStreamParams.sp_Flags */
#define BTSOF_CONNECT    0x01  /* in: page the device and connect the profile if needed */
#define BTSOF_WAIT       0x02  /* in: if no suitable device is connected, stay pending until one connects */
#define BTSOF_ABSVOLUME  0x10  /* out: A2DP sink supports AVRCP absolute volume */
#define BTSOF_DELAYREP   0x20  /* out: sink sends delay reports (sp_DelayUs valid) */

/* BTCMD_STREAMOPEN: io_Data -> struct BTStreamParams, io_Length = sizeof.
   iobt_Addr: target device, all-zero = default audio device.
   Reply: iobt_Handle = stream handle; the 'out' fields are filled. */
struct BTStreamParams {
    UBYTE sp_Kind;             /*  0 in:  BTSTREAM_*                        */
    UBYTE sp_Codec;            /*  1 out: BTCODEC_*                         */
    UBYTE sp_Channels;         /*  2 out: 1 or 2                            */
    UBYTE sp_Flags;            /*  3 in/out: BTSOF_*                        */
    ULONG sp_SampleRate;       /*  4 in: preferred rate (A2DP: 44100/48000, 0 = none); out: negotiated */
    UBYTE sp_SbcBlocks;        /*  8 out (A2DP): 4/8/12/16                  */
    UBYTE sp_SbcSubbands;      /*  9 out (A2DP): 4/8                        */
    UBYTE sp_SbcAllocation;    /* 10 out (A2DP): BTSBC_LOUDNESS/SNR         */
    UBYTE sp_SbcChannelMode;   /* 11 out (A2DP): BTSBC_*                    */
    UBYTE sp_SbcMinBitpool;    /* 12 out (A2DP): negotiated minimum         */
    UBYTE sp_SbcMaxBitpool;    /* 13 out (A2DP): negotiated maximum         */
    UBYTE sp_SbcBitpool;       /* 14 out (A2DP): recommended start bitpool  */
    UBYTE sp_FramesPerChunk;   /* 15 out (A2DP): SBC frames per STREAMWRITE chunk (1..15) */
    UWORD sp_MaxChunkBytes;    /* 16 out (A2DP): max bach_Bytes per chunk   */
    UWORD sp_ScoBytes;         /* 18 out (HFP): SCO payload bytes per HCI packet */
    UWORD sp_QueueChunks;      /* 20 out: device write queue depth          */
    UWORD sp_Volume;           /* 22 out: A2DP 0..127 (127 without BTSOF_ABSVOLUME), HFP speaker gain 0..15 */
    ULONG sp_DelayUs;          /* 24 out (A2DP): sink delay report in us, 0 = unknown */
    UBYTE sp_Address[6];       /* 28 out: address of the device the stream is bound to */
    UWORD sp_Reserved;         /* 34 0                                      */
    ULONG sp_Reserved2;        /* 36 0                                      */
};                             /* 40                                        */

/* A2DP STREAMWRITE: io_Data -> one chunk, io_Length = BTCHUNK_HDRSIZE + bach_Bytes. */
#define BTCHUNK_VERSION   1
#define BTCHUNK_HDRSIZE   8
struct BTAudioChunk {
    UBYTE bach_Version;        /* 0 BTCHUNK_VERSION                         */
    UBYTE bach_Codec;          /* 1 BTCODEC_SBC                             */
    UWORD bach_Samples;        /* 2 PCM sample frames in this chunk (frames * blocks * subbands) */
    UWORD bach_Bytes;          /* 4 bytes of SBC frames following the header */
    UBYTE bach_Flags;          /* 6 BTCHF_*                                 */
    UBYTE bach_SbcHeader;      /* 7 A2DP SBC media payload header: number of frames in bits 0..3 */
    /* UBYTE bach_Frames[bach_Bytes] follows: complete SBC frames, back to back */
};
#define BTCHF_DISCONTINUITY 0x01  /* first chunk after a gap (sets the RTP marker bit) */

/* STREAMWRITE reply: io_Actual = bytes accepted; io_Offset = status word: */
#define BTWS_QUEUED_MS(o)   ((o) & 0xFFFF)  /* audio queued in the device after this reply, ms */
#define BTWS_CONGESTED      0x80000000UL    /* the link could not keep up since the last reply */
#define BTWS_DROPPED        0x40000000UL    /* the device dropped queued audio since the last reply */
#define BTWS_UNDERRUN       0x20000000UL    /* the device had nothing to send when due */

/* HFP STREAMWRITE: io_Data -> SCO payload bytes in wire format:
   CVSD: 16-bit signed little-endian PCM, 8 kHz mono, io_Length even;
   mSBC: H2-framed mSBC frames (2-byte H2 header + 57 bytes + 1 pad = 60
         bytes each), io_Length multiple of 60. */

/* HFP STREAMREAD: io_Data receives whole records, io_Actual = bytes; never
   splits a record. */
struct BTScoRecord {
    UBYTE bsr_Status;          /* HCI packet status flag: 0 good, 1 possibly invalid, 2 no data, 3 partially lost */
    UBYTE bsr_Length;          /* payload bytes that follow */
    /* UBYTE bsr_Data[bsr_Length] follows */
};
#define BTSCOREC_HDRSIZE 2

/* BTCMD_STREAMCTRL: io_Data -> struct BTStreamCtrl, io_Length = sizeof. */
struct BTStreamCtrl {
    UWORD bsc_Op;              /* 0 BTSCTL_*                                */
    UWORD bsc_State;           /* 2 in (WAITSTATE): the state the caller knows; out: current BTSS_* */
    LONG  bsc_Value;           /* 4 op argument / result                    */
};                             /* 8 */
#define BTSCTL_START        1  /* A2DP: start streaming */
#define BTSCTL_SUSPEND      2  /* A2DP: suspend streaming */
#define BTSCTL_GETSTATE     3  /* out: bsc_State, bsc_Value = sp_Volume */
#define BTSCTL_WAITSTATE    4  /* complete when state != bsc_State or volume changed; out as GETSTATE */
#define BTSCTL_SETVOLUME    5  /* A2DP: 0..127 (absolute volume; no effect on a sink without it, see BTCMD_VOLUME);
                                  HFP: speaker gain 0..15 */
#define BTSCTL_SETMICGAIN   6  /* HFP: microphone gain 0..15 */
#define BTSCTL_FLUSH        7  /* abort queued STREAMWRITEs of this handle (IOERR_ABORTED) */
#define BTSCTL_FORCECVSD    8  /* HFP: renegotiate the audio connection with CVSD only */
#define BTSCTL_REPORTSTATS  9  /* client statistics into the device log; bsc_Value = load permille << 16 | underruns */

/* Stream states (BTStreamCtrl.bsc_State, Stream.State) */
#define BTSS_CLOSED      0
#define BTSS_CONNECTING  1  /* paging / signaling / configuring / SLC / SCO setup */
#define BTSS_OPEN        2  /* A2DP configured, not streaming; HFP: SLC up, no audio */
#define BTSS_STARTING    3
#define BTSS_STREAMING   4  /* A2DP media flowing; HFP: SCO up */
#define BTSS_SUSPENDED   5  /* A2DP suspended (locally after idle, or by the sink) */
#define BTSS_PREEMPTED   6  /* A2DP suspended because HFP audio is active on the same device */
#define BTSS_LOST        7  /* link or profile lost: only STREAMCLOSE is accepted */

/* ---------------------------------------------------------------------- */
/* Events (BTCMD_WAITEVENT)                                                 */
/* ---------------------------------------------------------------------- */

/* Event class = high byte of be_Type; mask bit = 1 << class */
#define BTEVC_STATE      0
#define BTEVC_DISCOVERY  1
#define BTEVC_DEVICE     2
#define BTEVC_PAIRING    3
#define BTEVC_PAD        4
#define BTEVC_SERIAL     5
#define BTEVC_AUDIO      6
#define BTEVC_AVRCP      7
#define BTEVC_ERROR      8

#define BTEVM_STATE      (1UL << BTEVC_STATE)
#define BTEVM_DISCOVERY  (1UL << BTEVC_DISCOVERY)
#define BTEVM_DEVICE     (1UL << BTEVC_DEVICE)
#define BTEVM_PAIRING    (1UL << BTEVC_PAIRING)  /* also marks the opener as
                                                    a pairing agent (UI)    */
#define BTEVM_PAD        (1UL << BTEVC_PAD)
#define BTEVM_SERIAL     (1UL << BTEVC_SERIAL)
#define BTEVM_AUDIO      (1UL << BTEVC_AUDIO)
#define BTEVM_AVRCP      (1UL << BTEVC_AVRCP)
#define BTEVM_ERROR      (1UL << BTEVC_ERROR)
#define BTEVM_ALL        0x000001FFUL

#define BTEV_CLASS(t)    ((t) >> 8)

#define BTEV_STATE            0x0001 /* State: run/controller/scan state     */
#define BTEV_DEVICE_FOUND     0x0101 /* Found: inquiry/scan result           */
#define BTEV_NAME             0x0102 /* Name: remote name resolved           */
#define BTEV_INQUIRY_DONE     0x0103 /* be_Detail = devices found            */
#define BTEV_CONNECTED        0x0201 /* Conn: ACL/LE link up                 */
#define BTEV_DISCONNECTED     0x0202 /* Conn: link down, Reason              */
#define BTEV_PROFILE_UP       0x0203 /* Conn, be_Profile                     */
#define BTEV_PROFILE_DOWN     0x0204 /* Conn, be_Profile, be_Status          */
#define BTEV_DEVICE_CHANGED   0x0205 /* Device: record added/removed/changed */
#define BTEV_BATTERY          0x0206 /* Battery                              */
#define BTEV_SIGNAL           0x0207 /* Signal: a connected device, changed  */
#define BTEV_PAIR_REQUEST     0x0301 /* Pair: answer with PAIRREPLY; be_Detail = request id */
#define BTEV_PAIR_KEYPRESS    0x0302 /* Pair: Digits typed on the remote     */
#define BTEV_PAIR_DONE        0x0303 /* be_Status = result                   */
#define BTEV_PAIR_CANCEL      0x0304 /* be_Detail = request id (close the dialog) */
#define BTEV_PAD_ATTACHED     0x0401 /* Pad                                  */
#define BTEV_PAD_DETACHED     0x0402 /* Pad                                  */
#define BTEV_RFC_STATE        0x0501 /* Rfc: State = BTRFC_STATE_OPEN / CLOSED */
#define BTEV_RFC_INCOMING     0x0502 /* Rfc: incoming SPP connection         */
                                     /* 0x0503 reserved (was RFC_MODEM)      */
#define BTEV_STREAM_STATE     0x0601 /* Stream, be_Handle                    */
#define BTEV_STREAM_VOLUME    0x0602 /* Stream (volume fields), be_Handle    */
#define BTEV_HFP              0x0603 /* Hfp                                  */
#define BTEV_AVRCP_KEY        0x0701 /* Avrcp                                */
#define BTEV_ERROR            0x0801 /* Error                                */

#define BTEVF_LOST       0x0001    /* events were dropped before this one   */

/* Device.Change */
#define BTDEVCH_ADDED    1
#define BTDEVCH_REMOVED  2
#define BTDEVCH_UPDATED  3

/* Battery.Source */
#define BTBATT_HID       1
#define BTBATT_BAS       2
#define BTBATT_HFP       3
#define BTBATT_APPLE     4

/* Hfp.What */
#define BTHFP_ANSWER     1
#define BTHFP_HANGUP     2
#define BTHFP_VR_ON      3
#define BTHFP_VR_OFF     4
#define BTHFP_DIAL       5
#define BTHFP_DTMF       6

/* Avrcp.Op (AVRCP pass-through operation ids) */
#define BTAVRCP_VOLUP    0x41
#define BTAVRCP_VOLDOWN  0x42
#define BTAVRCP_PLAY     0x44
#define BTAVRCP_STOP     0x45
#define BTAVRCP_PAUSE    0x46
#define BTAVRCP_REWIND   0x48
#define BTAVRCP_FFWD     0x49
#define BTAVRCP_NEXT     0x4B
#define BTAVRCP_PREV     0x4C

struct BTEvent {
    UWORD be_Type;             /*  0 BTEV_*                                 */
    UWORD be_Flags;            /*  2 BTEVF_*                                */
    ULONG be_Seq;              /*  4 running event number                   */
    ULONG be_Time;             /*  8 ms since the stack started             */
    UBYTE be_Addr[6];          /* 12                                        */
    UBYTE be_AddrType;         /* 18 BTADDR_*                               */
    UBYTE be_Profile;          /* 19 BTPROFB_*                              */
    UWORD be_Handle;           /* 20                                        */
    WORD  be_Status;           /* 22 0 or BTIOERR_* or BTERR_HCI, low 16 bits */
    LONG  be_Detail;           /* 24 iobt_BTError form / count / reason / id */
    union {                    /* 28, 68 bytes                              */
        struct { UBYTE RunState, CtrlState, ScanMode, Pad; LONG Error; } State;
        struct { ULONG ClassOfDevice; BYTE Rssi; UBYTE Flags; UWORD Appearance;
                 UWORD Profiles; UBYTE Kind; UBYTE Pad; char Name[56]; } Found;
        struct { char Name[BT_NAME_LEN]; UBYTE Pad[4]; } Name;
        struct { UWORD Profiles; UWORD Reason; ULONG ClassOfDevice; UBYTE Kind;
                 UBYTE Pad[3]; char Name[56]; } Conn;
        struct { UWORD Change; UWORD Flags; } Device;
        struct { UBYTE Percent; UBYTE Source; UWORD Pad; } Battery;
        struct { UBYTE Level; BYTE Db; UWORD Pad; } Signal;
        struct { UBYTE Method; UBYTE Flags; UBYTE Digits; UBYTE Pad;
                 ULONG Value; ULONG ClassOfDevice; char Name[56]; } Pair;
        struct { UBYTE Slot; BYTE Port; UBYTE NumButtons; UBYTE NumAxes;
                 UBYTE Layout; UBYTE Pad; UWORD Vendor; UWORD Product;
                 UWORD Pad2; char Name[32]; } Pad;
        struct { UBYTE State; UBYTE Channel; UBYTE Incoming; UBYTE Pad;
                 UWORD MaxFrame; UWORD Pad2; } Rfc;
        struct { UBYTE Kind; UBYTE State; UBYTE Codec; UBYTE Channels;
                 ULONG SampleRate; UBYTE What; UBYTE Volume; UBYTE VolMax;
                 UBYTE Pad; } Stream;
        struct { UBYTE What; UBYTE Arg; UWORD Pad; } Hfp;
        struct { UBYTE Op; UBYTE Pressed; UWORD Pad; } Avrcp;
        struct { UBYTE Module; UBYTE Level; UWORD Pad; char Text[64]; } Error;
        UBYTE Raw[68];
    } be_U;
};                             /* 96                                        */

/* Stream.What: 0 speaker / A2DP volume, 1 microphone. Stream.VolMax: 127 or 15. */

#endif /* DEVICES_BOINGTOOTH_H */
