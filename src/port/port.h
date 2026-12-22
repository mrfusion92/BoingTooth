/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_PORT_H
#define BT_PORT_H

/*
 * BTstack port (package P2): public interface for P3, P4, P6 and P7.
 * All functions run on the BT task unless marked "any task". P2 serves no
 * device command (BTCMD_SNOOP is P7's: it calls port_set_snoop_path() and
 * port_snoop()).
 */

#include <exec/types.h>
#include "common/errors.h"

/* ---- Port states (PortInfo.state, port_get_state()) ---- */
#define PORT_STATE_OFF          0  /* controller off: never started, or powered off by P3 */
#define PORT_STATE_STARTING     1  /* power on, HCI_Reset, version, first baud change */
#define PORT_STATE_FIRMWARE     2  /* .hcd download in progress */
#define PORT_STATE_CONFIG       3  /* post-download reset and HCI configuration */
#define PORT_STATE_WORKING      4  /* HCI_STATE_WORKING */
#define PORT_STATE_HALTING      5  /* power-off in progress (P3, fault recovery or stop) */
#define PORT_STATE_GAVEUP       6  /* failure budget exhausted; cleared by port_clear_failure() */
#define PORT_STATE_FATAL        7  /* BTstack assertion: no BTstack call allowed until unload */

/* ---- Fault reasons (fault handler, PortInfo.last_fault) ---- */
#define PORT_FAULT_NONE         0
#define PORT_FAULT_HW_ERROR     1  /* HCI Hardware Error (code = error code); reported by P3's own callback, counted here */
#define PORT_FAULT_CMD_TIMEOUT  2  /* HCI command without Command Complete/Status (code = OGF) */
#define PORT_FAULT_INIT_TIMEOUT 3  /* bring-up did not reach WORKING in time (code = PORT_STATE_*) */
#define PORT_FAULT_NO_REPLY     4  /* no answer to HCI_Reset at any baud rate */
#define PORT_FAULT_RX_DESYNC    5  /* H4 receive stalled inside a packet */
#define PORT_FAULT_OPEN_FAILED  6  /* UART could not be opened */
#define PORT_FAULT_USER         7  /* port_force_recovery() */
#define PORT_FAULT_ASSERT       8  /* BTstack assertion (state FATAL) */

/* ---- BD_ADDR sources (PortInfo.addr_source) ---- */
#define PORT_ADDR_UNKNOWN       0
#define PORT_ADDR_CHIP          1  /* the controller's own valid address */
#define PORT_ADDR_SEED          2  /* derived from hw_get_bdaddr_seed() */
#define PORT_ADDR_STORED        3  /* random, generated once and stored in the TLV */

/* ---- Firmware status (PortInfo.fw_status) ---- */
#define PORT_FW_NOT_YET         0
#define PORT_FW_LOADED          1  /* downloaded */
#define PORT_FW_MISSING         2  /* no matching file: ROM firmware in use */
#define PORT_FW_INVALID         3  /* file rejected by validation: ROM firmware in use */
#define PORT_FW_IOERR           4  /* DOS error while reading: ROM firmware in use */

/* ---- Listener notifications (struct PortListener.notify) ---- */
#define PORT_NOTE_STATE         1  /* value = new PORT_STATE_* */
#define PORT_NOTE_BAUD          2  /* value = new host UART baud rate */
#define PORT_NOTE_FIRMWARE      3  /* value = PORT_FW_* */

/* ---- BTstack log mask (port_set_btstack_log) ---- */
#define PORT_BTLOG_ERROR        0x01
#define PORT_BTLOG_INFO         0x02
#define PORT_BTLOG_DEBUG        0x04  /* no effect: ENABLE_LOG_DEBUG is not compiled */

#define PORT_MAX_SIGNAL_SOURCES 8
#define PORT_PATH_LEN           108

struct PortInfo {
    UBYTE state;               /* PORT_STATE_* */
    UBYTE last_fault;          /* PORT_FAULT_* */
    UBYTE last_fault_code;
    UBYTE addr_source;         /* PORT_ADDR_* */
    UBYTE fw_status;           /* PORT_FW_* */
    UBYTE power_shared;        /* hw_power_shared() at the last power-on */
    UBYTE snoop_on;
    BYTE  sco_route_status;    /* -1 unknown, else HCI status of 0xFC1C */
    UBYTE hci_version;
    UBYTE lmp_version;
    UWORD manufacturer;        /* after BTstack's Cypress/Infineon -> Broadcom mapping */
    UWORD hci_revision;        /* ROM, before the download */
    UWORD lmp_subversion;      /* ROM, before the download: selects the .hcd */
    UWORD fw_hci_revision;     /* read again after the download (0 = not read) */
    UWORD fw_lmp_subversion;
    UBYTE bd_addr[6];          /* in use, BTstack order (as printed, MSB first) */
    UBYTE chip_bd_addr[6];     /* read before the download */
    char  chip_name[16];       /* "BCM4345C0", or "BCM_xxxx" if unknown */
    char  fw_path[PORT_PATH_LEN];
    ULONG fw_size;             /* bytes */
    ULONG fw_commands;         /* HCI commands in the file */
    ULONG fw_time_ms;          /* download duration */
    ULONG baud_init;           /* 115200 */
    ULONG baud_main;           /* target main rate of the current/last bring-up (0 = none) */
    ULONG baud_current;        /* host UART now */
    ULONG baud_preflight_max;  /* highest rate P1 accepted at port_init */
    ULONG bringups;            /* power-ons */
    ULONG bringup_ms;          /* duration of the last successful bring-up */
    ULONG faults;              /* faults reported to the fault handler */
    ULONG hw_errors;           /* HCI Hardware Error events seen */
    ULONG cmd_timeouts;
    ULONG rx_resyncs;
    ULONG hunts;               /* baud hunts started */
    ULONG power_cycles;        /* real power-line cycles */
    ULONG rx_packets;
    ULONG rx_vendor;           /* H4 packets of the chip's own (diagnostics, fillers), passed over */
    ULONG tx_packets;
    ULONG log_dropped;         /* BTstack log lines dropped by the rate limiter */
    ULONG uptime_ms;           /* port_time_ms() at the last snapshot */
    ULONG timer_late_max_ms;   /* worst timer.device lateness seen */
    ULONG stack_size;          /* BT task stack, BT_TASK_STACK */
    ULONG stack_used_max;      /* high-water mark, from task_stack_used() (P7) */
    ULONG tlv_entries;
    ULONG tlv_bytes;
    LONG  tlv_error;           /* last BTErr of a TLV file write (0 = OK) */
    ULONG snoop_bytes;
    char  snoop_path[PORT_PATH_LEN];
};

struct PortListener {          /* owned by the caller, linked by P2 */
    struct PortListener *next;
    void (*notify)(UBYTE what, ULONG value);   /* called on the BT task */
};

/* ---- Lifecycle (BT task) ---- */
BTErr port_init(void);                 /* does not power on */
void  port_run(void);                  /* run loop; returns after port_stop() */
void  port_stop(void);                 /* any task: ask port_run() to return */
void  port_shutdown(void);             /* after port_run() returned: free everything */

/* ---- Run loop extensions (BT task) ---- */
BTErr port_add_signal_source(ULONG sigmask, void (*handler)(ULONG sigs)); /* up to PORT_MAX_SIGNAL_SOURCES */
void  port_remove_signal_source(ULONG sigmask);
ULONG port_time_ms(void);              /* = btstack_run_loop_get_time_ms() */
BOOL  port_is_bt_task(void);           /* any task */

/* ---- Settings (BT task; before port_init, or at the next power-on) ---- */
void  port_set_max_baud(ULONG baud);            /* 0 = no user cap */
BTErr port_set_firmware_path(const char *path); /* NULL or "" = automatic lookup; BTERR_BADPARAM if too long */
void  port_set_btstack_log(UBYTE mask);         /* PORT_BTLOG_*, immediate */

/* ---- Diagnostics ---- */
void  port_snoop(BOOL on);                      /* BT task */
BTErr port_set_snoop_path(const char *path);    /* BT task; P7 passes bc_SnoopFile; BTERR_BADPARAM if too long */
void  port_get_info(struct PortInfo *info);     /* any task (quick-safe) */
UBYTE port_get_state(void);                     /* any task */

/* ---- Fault handling and notifications (BT task) ---- */
void  port_set_fault_handler(void (*handler)(UBYTE fault, UBYTE code)); /* P3, single owner */
void  port_force_recovery(void);                /* reports PORT_FAULT_USER */
void  port_clear_failure(void);                 /* leave GAVEUP: before a user power-on */
void  port_add_listener(struct PortListener *l);
void  port_remove_listener(struct PortListener *l);
void  port_set_realtime(BOOL on);               /* nesting; forwarded to hw_set_realtime() */

#endif /* BT_PORT_H */
