/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: HCI event observer, bring-up supervision, baud
 * hunt, watchdogs, fault reporting to P3 and the housekeeping timer.
 */

#include "device/dispatch.h"
#include "device/cfg.h"
#include "common/libc_min.h"
#include "common/config.h"
#include "hw/hw.h"

#include "btstack_config.h"
#include "btstack_event.h"
#include "btstack_util.h"
#include "hci.h"
#include "hci_cmd.h"
#include "hci_transport_h4.h"
#include "port_internal.h"

#define HOUSE_MS            100
#define SILENCE_MS          1000    /* no HCI event after open: start the hunt */
#define HUNT_STEP_MS        600
#define INIT_TIMEOUT_MS     20000
#define CMD_WORKING_MS      2000
#define CMD_BRINGUP_MS      5000
#define RX_STALL_MS         500
#define RX_RESYNC_WINDOW_MS 10000
#define BRINGUP_RESYNC_MS   250     /* bring-up: at most one re-open for bad H4 types per this */
#define STOP_TIMEOUT_MS     3000
#define FALLBACK_RESTART_MS 250
#define FLUSH_PERIOD_MS     1000
#define STACK_PERIOD_MS     10000
#define MAX_HUNT            10
#define KEEPALIVE_IDLE_MS   3000    /* WORKING, nothing received: ask the controller */
#define KEEPALIVE_CHECK_MS  1000

static btstack_packet_callback_registration_t hci_cb;
static btstack_timer_source_t house, fault_tmr, restart_tmr;
static const hci_transport_t *h4;
static void (*fault_handler)(UBYTE fault, UBYTE code);

static UBYTE  pending_fault, pending_code;
static BOOL   fault_pending, fault_latch;
static ULONG  t_poweron, t_last_flush, t_last_stack, resync_t, stop_t, bad_type_t;
static BOOL   got_event, hunting, stopping, version_pending, fw_version_read;
static BOOL   reopening, park_want, park_allowed, fallback_restart, resynced_once;
static ULONG  hunt_list[MAX_HUNT];
static UBYTE  hunt_count, hunt_index;
static ULONG  hunt_t;
/* Keepalive: a controller that loses power without us (3A+: WiFiPi.device
   pulses BT_WL_ON, the one line of both radios) comes back in ROM at 115200
   and says nothing. A command now and then turns that into a command timeout,
   and the timeout into a recovery. */
static ULONG  ka_rx, ka_t, ka_check_t;
static BOOL   ka_pending;

static void sup_house(btstack_timer_source_t *t);
static void sup_fault_fire(btstack_timer_source_t *t);
static void sup_restart(btstack_timer_source_t *t);

static void sup_arm(btstack_timer_source_t *t, void (*fn)(btstack_timer_source_t *), ULONG ms)
{
    btstack_run_loop_remove_timer(t);
    btstack_run_loop_set_timer_handler(t, fn);
    btstack_run_loop_set_timer(t, ms);
    btstack_run_loop_add_timer(t);
}

/* ---- transport re-open (hunt, resync) ------------------------------------ */

static void sup_reopen(ULONG baud)
{
    reopening = TRUE;
    port_uart_set_park(FALSE);
    h4->close();
    if (baud != 0)
        port_uart_force_baud(baud);
    if (h4->open() != 0)
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "transport re-open failed");
    port_uart_set_park(park_want);
    reopening = FALSE;
}

/* ---- events -------------------------------------------------------------- */

static void sup_event_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    ULONG now;

    (void)channel;
    if (type != HCI_EVENT_PACKET || size < 2)
        return;
    now = port_time_ms();

    /* An answer from the controller: only these count. A misframed byte
       stream can yield other well-formed events (issue #3: a stray 0x01
       event in every HCI_Reset answer), which must not stop the baud hunt. */
    switch (hci_event_packet_get_type(p)) {
    case HCI_EVENT_COMMAND_COMPLETE:
    case HCI_EVENT_COMMAND_STATUS:
    case HCI_EVENT_HARDWARE_ERROR:
        got_event = TRUE;
        break;
    default:
        break;
    }

    switch (hci_event_packet_get_type(p)) {
    case HCI_EVENT_COMMAND_COMPLETE: {
        uint16_t op;

        if (size < 6)
            break;
        op = hci_event_command_complete_get_command_opcode(p);
        if (op == HCI_OPCODE_HCI_RESET) {
            if (hunting) {
                BT_LOG(BTLOG_INFO, BTMOD_PORT, "baud hunt: controller answers at %lu baud",
                       (unsigned long)port_uart_baud());
                hunting = FALSE;
            }
        } else if (op == HCI_OPCODE_HCI_READ_LOCAL_VERSION_INFORMATION && size >= 14) {
            if (ka_pending) {
                ka_pending = FALSE;             /* keepalive answer */
            } else if (!fw_version_read && port_info.state <= PORT_STATE_STARTING) {
                port_chipset_local_version(p);
            } else if (p[5] == 0) {
                port_info.fw_hci_revision = little_endian_read_16(p, 7);
                port_info.fw_lmp_subversion = little_endian_read_16(p, 12);
                BT_LOG(BTLOG_INFO, BTMOD_PORT, "running firmware: HCI rev 0x%04x, LMP sub 0x%04x",
                       (unsigned)port_info.fw_hci_revision, (unsigned)port_info.fw_lmp_subversion);
            }
        } else if (op == HCI_OPCODE_HCI_READ_BD_ADDR && size >= 12) {
            port_chipset_bd_addr(p);
        } else if (op == 0xFC1C) {
            port_info.sco_route_status = (BYTE)p[5];
            BT_LOG(BTLOG_INFO, BTMOD_PORT, "SCO routed over HCI, status 0x%02x", (unsigned)p[5]);
        } else if (op == 0xFC18 && p[5] != 0) {
            BT_LOG(BTLOG_ERROR, BTMOD_PORT, "UART baud change refused by the controller (0x%02x)",
                   (unsigned)p[5]);
        }
        break;
    }
    case HCI_EVENT_HARDWARE_ERROR:
        port_info.hw_errors++;
        port_info.last_fault = PORT_FAULT_HW_ERROR;
        port_info.last_fault_code = hci_event_hardware_error_get_hardware_code(p);
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "HCI hardware error 0x%02x", (unsigned)port_info.last_fault_code);
        break;
    case BTSTACK_EVENT_STATE:
        switch (btstack_event_state_get_state(p)) {
        case HCI_STATE_WORKING:
            port_set_state(PORT_STATE_WORKING);
            port_info.bringup_ms = now - t_poweron;
            port_control_note_working();
            park_want = (port_info.power_shared && park_allowed) ? TRUE : FALSE;
            port_uart_set_park(park_want);
            version_pending = TRUE;
            ka_pending = FALSE;
            ka_t = ka_check_t = now;
            fault_latch = FALSE;
            hunting = FALSE;
            BT_LOG(BTLOG_INFO, BTMOD_PORT, "controller working after %lu ms", (unsigned long)port_info.bringup_ms);
            break;
        case HCI_STATE_HALTING:
            port_set_state(PORT_STATE_HALTING);
            break;
        case HCI_STATE_OFF:
            port_set_state(PORT_STATE_OFF);
            hunting = FALSE;
            if (stopping)
                port_runloop_request_exit();
            else if (fallback_restart) {
                fallback_restart = FALSE;
                sup_arm(&restart_tmr, sup_restart, FALLBACK_RESTART_MS);
            }
            break;
        default:
            break;
        }
        break;
    case BTSTACK_EVENT_POWERON_FAILED:
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "power-on failed");
        port_set_state(PORT_STATE_OFF);
        if (stopping)
            port_runloop_request_exit();
        break;
    default:
        break;
    }
}

/* ---- faults -------------------------------------------------------------- */

void port_sup_fault(UBYTE f, UBYTE code)
{
    UBYTE st = port_info.state;

    port_info.last_fault = f;
    port_info.last_fault_code = code;
    if (fault_pending || fault_latch)
        return;
    if (st == PORT_STATE_OFF || st == PORT_STATE_HALTING || st == PORT_STATE_GAVEUP ||
        st == PORT_STATE_FATAL)
        return;
    port_info.faults++;
    fault_pending = TRUE;
    fault_latch = TRUE;
    pending_fault = f;
    pending_code = code;
    BT_LOG(BTLOG_ERROR, BTMOD_PORT, "fault %u (code %u) in state %u", (unsigned)f, (unsigned)code, (unsigned)st);
    sup_arm(&fault_tmr, sup_fault_fire, 0);
}

static void sup_fault_fire(btstack_timer_source_t *t)
{
    UBYTE f = pending_fault, code = pending_code, st = port_info.state;

    (void)t;
    fault_pending = FALSE;
    if (st == PORT_STATE_OFF || st == PORT_STATE_HALTING || st == PORT_STATE_GAVEUP ||
        st == PORT_STATE_FATAL)
        return;

    if (f != PORT_FAULT_USER)
        port_uart_set_park(FALSE);      /* the link is not healthy: no parking */
    if ((st == PORT_STATE_STARTING || st == PORT_STATE_FIRMWARE || st == PORT_STATE_CONFIG) &&
        port_uart_baud() != 115200 && f != PORT_FAULT_NO_REPLY)
        port_chipset_step_down();
    hunting = FALSE;

    if (fault_handler != NULL) {
        fault_handler(f, code);
    } else {
        /* P2 alone (tests): power off, then on again after 250 ms. */
        fallback_restart = TRUE;
        hci_power_control(HCI_POWER_OFF);
    }
}

static void sup_restart(btstack_timer_source_t *t)
{
    (void)t;
    if (hci_get_state() == HCI_STATE_OFF && !stopping)
        hci_power_control(HCI_POWER_ON);
}

void port_set_fault_handler(void (*handler)(UBYTE fault, UBYTE code))
{
    fault_handler = handler;
}

/* ---- hunt ---------------------------------------------------------------- */

static void sup_hunt_build(void)
{
    static const ULONG fixed[] = { 3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400, 115200 };
    ULONG first = port_chipset_main_baud();
    UBYTE i, j;

    hunt_count = 0;
    if (first != 0)
        hunt_list[hunt_count++] = first;
    for (i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        BOOL dup = FALSE;

        if (fixed[i] > port_info.baud_preflight_max)
            continue;
        for (j = 0; j < hunt_count; j++)
            if (hunt_list[j] == fixed[i])
                dup = TRUE;
        if (!dup && hunt_count < MAX_HUNT)
            hunt_list[hunt_count++] = fixed[i];
    }
    hunt_index = 0;
}

static void sup_hunt_next(ULONG now)
{
    if (hunt_index >= hunt_count) {
        hunting = FALSE;
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "baud hunt: no answer at any rate");
        port_sup_fault(PORT_FAULT_NO_REPLY, 0);
        return;
    }
    port_info.hunts += (hunt_index == 0);
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "baud hunt: trying %lu", (unsigned long)hunt_list[hunt_index]);
    sup_reopen(hunt_list[hunt_index++]);
    hunt_t = now;
}

/* ---- housekeeping -------------------------------------------------------- */

static void sup_house(btstack_timer_source_t *t)
{
    ULONG now = port_time_ms();
    UBYTE st = port_info.state;
    HCI_STATE hs = hci_get_state();
    BOOL bringup = (st == PORT_STATE_STARTING || st == PORT_STATE_FIRMWARE || st == PORT_STATE_CONFIG);
    UWORD op = 0;
    ULONG age;
    UWORD bad;
    UBYTE bad_last = 0;

    (void)t;

    if (stopping) {
        if (hs == HCI_STATE_OFF || btstack_time_delta(now, stop_t) >= (int32_t)STOP_TIMEOUT_MS)
            port_runloop_request_exit();
    }

    if (bringup && hs == HCI_STATE_INITIALIZING) {
        if (btstack_time_delta(now, t_poweron) > (int32_t)INIT_TIMEOUT_MS) {
            port_sup_fault(PORT_FAULT_INIT_TIMEOUT, st);
        } else if (!hunting && !got_event && port_info.state == PORT_STATE_STARTING &&
                   btstack_time_delta(now, t_poweron) > (int32_t)SILENCE_MS) {
            hunting = TRUE;
            sup_hunt_build();
            sup_hunt_next(now);
        } else if (hunting && btstack_time_delta(now, hunt_t) > (int32_t)HUNT_STEP_MS) {
            sup_hunt_next(now);
        }
    }

    if (!hunting && (hs == HCI_STATE_INITIALIZING || hs == HCI_STATE_WORKING)) {
        age = port_dump_cmd_age_ms(now, &op);
        if (age != 0) {
            ULONG limit = (hs == HCI_STATE_WORKING) ? CMD_WORKING_MS : CMD_BRINGUP_MS;

            if (age > limit && !(hs == HCI_STATE_INITIALIZING && op == HCI_OPCODE_HCI_RESET)) {
                port_info.cmd_timeouts++;
                port_dump_cmd_reset();
                port_sup_fault(PORT_FAULT_CMD_TIMEOUT, (UBYTE)(op >> 10));
            }
        }
        bad = port_uart_take_bad_types(&bad_last);
        if (bad != 0 && hs == HCI_STATE_INITIALIZING) {
            /* Bring-up: H4 reads the answers at a wrong offset. A re-open puts it
               back on a packet boundary; BTstack resends the command. Not a
               fault: the init timeout still bounds it. */
            if (btstack_time_delta(now, bad_type_t) >= (int32_t)BRINGUP_RESYNC_MS) {
                BT_LOG(BTLOG_WARN, BTMOD_PORT, "%u invalid H4 packet type(s), last 0x%02x: resynchronising",
                       (unsigned)bad, (unsigned)bad_last);
                port_info.rx_resyncs++;
                bad_type_t = now;
                sup_reopen(0);
            }
        } else if (bad != 0 || port_uart_rx_wait_ms(now) > RX_STALL_MS) {
            if (resynced_once && btstack_time_delta(now, resync_t) < (int32_t)RX_RESYNC_WINDOW_MS) {
                port_sup_fault(PORT_FAULT_RX_DESYNC, 0);
            } else {
                if (bad != 0)
                    BT_LOG(BTLOG_WARN, BTMOD_PORT, "%u invalid H4 packet type(s), last 0x%02x: resynchronising",
                           (unsigned)bad, (unsigned)bad_last);
                else
                    BT_LOG(BTLOG_WARN, BTMOD_PORT, "RX stalled inside a packet: resynchronising");
                port_info.rx_resyncs++;
                resynced_once = TRUE;
                resync_t = now;
                sup_reopen(0);
            }
        }
    } else {
        port_uart_take_bad_types(NULL);     /* hunting re-opens anyway; off: nothing to fix */
    }

    if (st == PORT_STATE_WORKING && hs == HCI_STATE_WORKING && !hunting && !version_pending &&
        btstack_time_delta(now, ka_check_t) >= (int32_t)KEEPALIVE_CHECK_MS) {
        struct HWInfo hi;

        ka_check_t = now;
        hw_get_info(&hi);
        if (hi.stats.rx_bytes != ka_rx) {
            ka_rx = hi.stats.rx_bytes;
            ka_t = now;
        } else if (!ka_pending && btstack_time_delta(now, ka_t) >= (int32_t)KEEPALIVE_IDLE_MS &&
                   hci_can_send_command_packet_now()) {
            ka_pending = TRUE;
            ka_t = now;
            hci_send_cmd(&hci_read_local_version_information);
        }
    }

    if (version_pending && hs == HCI_STATE_WORKING && hci_can_send_command_packet_now()) {
        version_pending = FALSE;
        fw_version_read = TRUE;
        hci_send_cmd(&hci_read_local_version_information);
    }

    if (btstack_time_delta(now, t_last_flush) >= (int32_t)FLUSH_PERIOD_MS) {
        t_last_flush = now;
        port_dump_flush();
    }
    if (btstack_time_delta(now, t_last_stack) >= (int32_t)STACK_PERIOD_MS) {
        t_last_stack = now;
        port_info.stack_used_max = task_stack_used();
    }

    sup_arm(&house, sup_house, HOUSE_MS);
}

/* ---- interface ----------------------------------------------------------- */

BTErr port_sup_init(void)
{
    h4 = hci_transport_h4_instance_for_uart(port_uart_instance());
    park_allowed = (cfg_start_opts()->so_Flags & CSO_NOPARK) ? FALSE : TRUE;
    fault_pending = fault_latch = hunting = stopping = FALSE;
    park_want = FALSE;
    fallback_restart = FALSE;
    resynced_once = FALSE;
    hci_cb.callback = sup_event_handler;
    hci_add_event_handler(&hci_cb);
    t_last_flush = t_last_stack = port_time_ms();
    sup_arm(&house, sup_house, HOUSE_MS);
    return BT_OK;
}

void port_sup_shutdown(void)
{
    btstack_run_loop_remove_timer(&house);
    btstack_run_loop_remove_timer(&fault_tmr);
    btstack_run_loop_remove_timer(&restart_tmr);
    hci_remove_event_handler(&hci_cb);
}

void port_sup_transport_opened(void)
{
    if (reopening)
        return;
    t_poweron = port_time_ms();
    bad_type_t = t_poweron - BRINGUP_RESYNC_MS;
    got_event = FALSE;
    hunting = FALSE;
    hunt_index = 0;
    version_pending = FALSE;
    fw_version_read = FALSE;
    ka_pending = FALSE;
    resynced_once = FALSE;
    fault_latch = FALSE;
    park_want = FALSE;
    port_uart_set_park(FALSE);
}

void port_sup_stop_requested(void)
{
    stopping = TRUE;
    stop_t = port_time_ms();
    if (hci_get_state() == HCI_STATE_OFF)
        port_runloop_request_exit();
    else
        hci_power_control(HCI_POWER_OFF);
}
