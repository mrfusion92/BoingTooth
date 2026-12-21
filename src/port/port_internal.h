/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_PORT_INTERNAL_H
#define BT_PORT_INTERNAL_H

/*
 * Declarations shared by the port_*.c files (package P2). Private: no other
 * package includes this file. Everything runs on the BT task unless marked.
 */

#include "port.h"
#include "common/log.h"
#include "btstack_run_loop.h"
#include "btstack_uart.h"
#include "btstack_control.h"
#include "btstack_chipset.h"
#include "btstack_tlv.h"
#include "hci_dump.h"
#include "hci_transport.h"

/* port_main.c */
extern struct PortInfo port_info;               /* live info, written on the BT task only */
void  port_set_state(UBYTE state);              /* updates info, notifies listeners */
void  port_notify(UBYTE what, ULONG value);     /* calls every PortListener */
void  port_fatal(const char *file, UWORD line); /* never returns */
extern hci_transport_config_uart_t port_uart_config;   /* BTstack keeps the pointer; chipset sets baudrate_main */
extern ULONG port_user_max_baud;                /* port_set_max_baud(), 0 = no cap */

/* port_runloop.c */
const btstack_run_loop_t *port_runloop_instance(void);
BTErr port_runloop_open(void);
void  port_runloop_close(void);
void  port_runloop_execute(void);               /* the loop; returns on exit request */
void  port_runloop_degraded(void);              /* loop after a fatal assertion */
void  port_runloop_request_exit(void);          /* BT task */
void  port_runloop_wake(void);                  /* any task / interrupt: Signal() */
void  port_delay_ms(ULONG ms);                  /* blocking, BT task, <= 1000 ms */
struct Task *port_bt_task(void);

/* port_uart.c */
const btstack_uart_t *port_uart_instance(void);
ULONG port_uart_preflight(void);                /* highest accepted rate, 115200 minimum */
void  port_uart_force_baud(ULONG baud);         /* hunt: local rate only */
ULONG port_uart_baud(void);
ULONG port_uart_rx_wait_ms(ULONG now);          /* age of an incomplete multi-byte read, 0 if none */
void  port_uart_set_park(BOOL enable);          /* park at next close (shared line, healthy link) */
UWORD port_uart_take_bad_types(UBYTE *last);    /* invalid H4 packet types since the last call */

/* port_control.c */
const btstack_control_t *port_control_instance(void);
void  port_control_note_working(void);          /* resets the failure budget */
void  port_control_clear_failure(void);

/* port_chipset.c */
const btstack_chipset_t *port_chipset_instance(void);
void  port_chipset_local_version(const UBYTE *event);  /* Command Complete of Read_Local_Version */
void  port_chipset_bd_addr(const UBYTE *event);        /* Command Complete of Read_BD_ADDR */
void  port_chipset_prepare_addr(void);                 /* port_init: seed -> candidate address */
void  port_chipset_set_path(const char *path);
void  port_chipset_reset(void);                       /* port_init: forget the caps of an earlier start */
void  port_chipset_step_down(void);                    /* lower the next main rate */
ULONG port_chipset_main_baud(void);

/* port_supervisor.c */
BTErr port_sup_init(void);
void  port_sup_shutdown(void);
void  port_sup_transport_opened(void);          /* from port_uart open */
void  port_sup_fault(UBYTE fault, UBYTE code);  /* deferred report to P3 */
void  port_sup_stop_requested(void);

/* port_tlv.c */
BTErr port_tlv_open(void);
void  port_tlv_close(void);
const btstack_tlv_t *port_tlv_instance(void);
void *port_tlv_context(void);

/* port_dump.c */
const hci_dump_t *port_dump_instance(void);
BTErr port_dump_snoop_open(const char *path);
void  port_dump_snoop_close(void);
void  port_dump_flush(void);
void  port_dump_set_mask(UBYTE mask);
ULONG port_dump_cmd_age_ms(ULONG now, UWORD *opcode); /* oldest outstanding command, 0 if none */
void  port_dump_cmd_reset(void);

#endif /* BT_PORT_INTERNAL_H */
