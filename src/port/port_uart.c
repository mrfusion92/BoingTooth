/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: btstack_uart_t over P1's block API (hw_uart_*),
 * baud preflight, RX-stall accounting, the filter for Broadcom's own H4
 * packets and the best-effort "park" of the chip at 115200 before the
 * transport closes on a shared power line.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "hw/hw.h"

#include <proto/exec.h>

#include "btstack_config.h"
#include "bluetooth.h"
#include "port_internal.h"

static void (*block_received)(void);
static void (*block_sent)(void);
static ULONG  baud_now = 115200;
static BOOL   is_open, park_enabled;
static UWORD  rx_len;                   /* outstanding read length, 0 = none */
static ULONG  rx_since;
static BOOL   rx_is_type;               /* the outstanding read is a packet type byte */
static BOOL   rx_skipping;              /* the outstanding read is ours: the body of a diagnostic packet */
static UBYTE *rx_buf;                   /* buffer of H4's outstanding read */
static UBYTE *type_buf;                 /* where H4 reads packet types: buffer of the first read after open */
static UWORD  bad_types;                /* packet type bytes the controller never sends */
static UBYTE  bad_type_last;
static BOOL   tx_busy;
static BOOL   parking;
static BOOL   park_cmd_active, park_cmd_done;

/* Packets of Broadcom's own on the H4 line, with no HCI meaning: link-manager
   diagnostics (type and 63 octets) and three types without a body. H4 does not
   know them and would take every octet of a diagnostic packet for a type. */
#define BCM_H4_LM_DIAG      0x07
#define BCM_H4_LM_DIAG_LEN  63
#define BCM_H4_NULL         0x00
#define BCM_H4_TYPE49       0x31
#define BCM_H4_TYPE52       0x34

/* The same octets also turn up when H4 is out of step (0x00 above all), so
   they are accepted on credit: each costs VENDOR_COST, each ACL, SCO or event
   packet gives 1 back, and past the limit they count as bad types. During the
   bring-up the limit is low: nothing but answers to commands is expected, and
   a wrong offset repeats in every answer (issue #3). */
#define VENDOR_COST          2
#define VENDOR_LIMIT_BRINGUP 3          /* the 2nd in a row, the 3rd one per packet */
#define VENDOR_LIMIT_WORKING 8          /* the 5th in a row, the 8th one per packet */

static UBYTE  vendor_debt;
static BOOL   vendor_logged;            /* one log line per open */
static UBYTE  skip_buf[BCM_H4_LM_DIAG_LEN];

/* Broadcom Update_UART_Baud_Rate to 115200 (same encoding as chipset_bcm) */
static const UBYTE park_cmd[] = { 0x01, 0x18, 0xFC, 0x06, 0x00, 0x00, 0x00, 0xC2, 0x01, 0x00 };

static void pu_bad_type(UBYTE t)
{
    if (bad_types != 0xFFFF)
        bad_types++;
    bad_type_last = t;
    vendor_debt = 0;                    /* reported: the supervisor acts on it */
}

/* A type octet arrived. TRUE: H4 gets it. FALSE: it belonged to a packet of
   Broadcom's own, and the next read has been started here. */
static BOOL pu_type_received(UBYTE t)
{
    UBYTE limit;

    switch (t) {
    case HCI_ACL_DATA_PACKET:
    case HCI_SCO_DATA_PACKET:
    case HCI_EVENT_PACKET:
        port_info.rx_packets++;
        if (vendor_debt != 0)
            vendor_debt--;
        return TRUE;
    case BCM_H4_LM_DIAG:
    case BCM_H4_NULL:
    case BCM_H4_TYPE49:
    case BCM_H4_TYPE52:
        break;
    default:
        /* H4 is out of step with the byte stream; it drops the octet and reads
           the next one as a type, which can lock onto the same wrong offset in
           every answer (issue #3): the supervisor re-opens the transport. */
        pu_bad_type(t);
        return TRUE;
    }

    limit = port_info.state == PORT_STATE_WORKING ? VENDOR_LIMIT_WORKING : VENDOR_LIMIT_BRINGUP;
    vendor_debt += VENDOR_COST;
    if (vendor_debt > limit) {
        pu_bad_type(t);
        return TRUE;
    }
    port_info.rx_vendor++;
    if (!vendor_logged) {
        vendor_logged = TRUE;
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "H4 packet type 0x%02x of the chip's own: passed over", (unsigned)t);
    }
    rx_since = port_time_ms();
    if (t == BCM_H4_LM_DIAG) {
        rx_skipping = TRUE;
        rx_len = BCM_H4_LM_DIAG_LEN;
        hw_uart_receive_block(skip_buf, BCM_H4_LM_DIAG_LEN);
    } else {
        hw_uart_receive_block(rx_buf, 1);
    }
    return FALSE;
}

static void pu_hw_received(void)
{
    if (parking) {
        rx_len = 0;
        return;
    }
    if (rx_skipping) {                  /* body of a diagnostic packet: now H4's read of a type */
        rx_skipping = FALSE;
        rx_len = 1;
        rx_since = port_time_ms();
        hw_uart_receive_block(rx_buf, 1);
        return;
    }
    if (rx_is_type && !pu_type_received(rx_buf[0]))
        return;
    rx_len = 0;
    if (block_received != NULL)
        block_received();
}

static void pu_hw_sent(void)
{
    if (parking && park_cmd_active) {
        park_cmd_done = TRUE;
        return;
    }
    tx_busy = FALSE;
    if (parking)
        return;
    if (block_sent != NULL)
        block_sent();
}

/* ---- park ---------------------------------------------------------------- */

static void pu_pump(ULONG ms)
{
    ULONG t0 = port_time_ms();

    while (port_time_ms() - t0 < ms) {
        ULONG m = hw_signals();

        port_delay_ms(2);
        hw_service(SetSignal(0, m) & m);
    }
}

static void pu_park(void)
{
    ULONG t0 = port_time_ms();

    parking = TRUE;
    /* let a send of the H4 layer finish first (<= 50 ms) */
    while (tx_busy && port_time_ms() - t0 < 50) {
        ULONG m = hw_signals();

        port_delay_ms(2);
        hw_service(SetSignal(0, m) & m);
    }
    if (!tx_busy) {
        park_cmd_active = TRUE;
        park_cmd_done = FALSE;
        hw_uart_send_block(park_cmd, sizeof(park_cmd));
        while (!park_cmd_done && port_time_ms() - t0 < 70) {
            ULONG m = hw_signals();

            port_delay_ms(2);
            hw_service(SetSignal(0, m) & m);
        }
        if (park_cmd_done) {
            /* the chip answers at the old rate, then switches: let it finish */
            pu_pump(30);
        } else {
            BT_LOG(BTLOG_WARN, BTMOD_PORT, "park: command not sent");
        }
        park_cmd_active = FALSE;
    } else {
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "park: transmitter busy, skipped");
    }
    if (hw_uart_set_baud(115200) == BT_OK) {
        baud_now = 115200;
        port_info.baud_current = 115200;
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "chip parked at 115200");
    }
    parking = FALSE;
}

/* ---- btstack_uart_t ------------------------------------------------------ */

static int pu_init(const btstack_uart_config_t *config)
{
    baud_now = config->baudrate;
    hw_uart_set_callbacks(pu_hw_sent, pu_hw_received);
    return 0;
}

static int pu_open(void)
{
    BTErr err;

    hw_uart_set_callbacks(pu_hw_sent, pu_hw_received);
    err = hw_uart_open(baud_now);
    if (err != BT_OK) {
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "UART open at %lu failed (%s)",
               (unsigned long)baud_now, err_name(err));
        port_info.last_fault = PORT_FAULT_OPEN_FAILED;
        port_info.last_fault_code = 0;
        return -1;
    }
    is_open = TRUE;
    rx_len = 0;
    rx_buf = NULL;
    type_buf = NULL;
    rx_is_type = FALSE;
    rx_skipping = FALSE;
    bad_types = 0;
    vendor_debt = 0;
    vendor_logged = FALSE;
    tx_busy = FALSE;
    parking = FALSE;
    port_info.baud_current = baud_now;
    port_sup_transport_opened();
    return 0;
}

static int pu_close(void)
{
    if (is_open && park_enabled && baud_now != 115200)
        pu_park();
    hw_uart_close();
    is_open = FALSE;
    rx_len = 0;
    tx_busy = FALSE;
    return 0;
}

static void pu_set_block_received(void (*handler)(void))
{
    block_received = handler;
}

static void pu_set_block_sent(void (*handler)(void))
{
    block_sent = handler;
}

static int pu_set_baudrate(uint32_t baudrate)
{
    BTErr err = hw_uart_set_baud(baudrate);

    if (err != BT_OK) {
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "UART baud %lu refused (%s)",
               (unsigned long)baudrate, err_name(err));
        return -1;
    }
    baud_now = baudrate;
    port_info.baud_current = baudrate;
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "UART now %lu baud", (unsigned long)baudrate);
    port_notify(PORT_NOTE_BAUD, baudrate);
    return 0;
}

static int pu_set_parity(int parity)
{
    return parity == BTSTACK_UART_PARITY_OFF ? 0 : -1;
}

static int pu_set_flowcontrol(int flowcontrol)
{
    return flowcontrol == BTSTACK_UART_FLOWCONTROL_ON ? 0 : -1;
}

static void pu_receive_block(uint8_t *buffer, uint16_t len)
{
    rx_len = len;
    rx_buf = buffer;
    rx_since = port_time_ms();
    /* The length alone does not tell a type: an event can have a body of one
       octet (Inquiry Complete: its status 0x00). H4 reads types into the first
       octet of its packet buffer, also right after open. */
    if (type_buf == NULL)
        type_buf = buffer;
    rx_is_type = (len == 1 && buffer == type_buf);
    hw_uart_receive_block(buffer, len);
}

static void pu_send_block(const uint8_t *buffer, uint16_t length)
{
    tx_busy = TRUE;
    if (length > 0 && (buffer[0] == HCI_COMMAND_DATA_PACKET || buffer[0] == HCI_ACL_DATA_PACKET ||
                       buffer[0] == HCI_SCO_DATA_PACKET))
        port_info.tx_packets++;
    hw_uart_send_block(buffer, length);
}

static int pu_get_supported_sleep_modes(void)
{
    return 0;
}

static void pu_set_sleep(btstack_uart_sleep_mode_t mode)
{
    (void)mode;
}

static void pu_set_wakeup_handler(void (*handler)(void))
{
    (void)handler;
}

static const btstack_uart_t port_uart = {
    pu_init,
    pu_open,
    pu_close,
    pu_set_block_received,
    pu_set_block_sent,
    pu_set_baudrate,
    pu_set_parity,
    pu_set_flowcontrol,
    pu_receive_block,
    pu_send_block,
    pu_get_supported_sleep_modes,
    pu_set_sleep,
    pu_set_wakeup_handler,
    NULL, NULL, NULL, NULL
};

const btstack_uart_t *port_uart_instance(void)
{
    return &port_uart;
}

/* ---- helpers for the other port files ------------------------------------ */

ULONG port_uart_preflight(void)
{
    static const ULONG rates[] = { 3000000, 2000000, 1500000, 1000000, 921600, 460800, 230400 };
    ULONG best = 115200;
    struct HWInfo hi;
    UBYTE i;

    if (hw_uart_open(115200) != BT_OK) {
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "preflight: UART does not open");
        return best;
    }
    for (i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        if (hw_uart_set_baud(rates[i]) == BT_OK) {
            best = rates[i];
            break;
        }
    }
    hw_get_info(&hi);
    if (hi.max_baud != 0 && hi.max_baud < best)
        best = hi.max_baud < 115200 ? 115200 : hi.max_baud;
    hw_uart_set_baud(115200);
    hw_uart_close();
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "preflight: UART up to %lu baud", (unsigned long)best);
    return best;
}

void port_uart_force_baud(ULONG baud)
{
    if (is_open) {
        if (hw_uart_set_baud(baud) != BT_OK)
            return;
    }
    baud_now = baud;
    port_info.baud_current = baud;
}

ULONG port_uart_baud(void)
{
    return baud_now;
}

ULONG port_uart_rx_wait_ms(ULONG now)
{
    if (!is_open || rx_len == 0 || (rx_is_type && !rx_skipping))
        return 0;
    return now - rx_since;
}

void port_uart_set_park(BOOL enable)
{
    park_enabled = enable;
}

UWORD port_uart_take_bad_types(UBYTE *last)
{
    UWORD n = bad_types;

    bad_types = 0;
    if (last != NULL)
        *last = bad_type_last;
    return n;
}
