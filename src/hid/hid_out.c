/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P4 - output reports: the Caps Lock LED of keyboards and the DualShock 4
 * light bar.
 *
 * Outputs are state, not commands: out_dirty says what has to be sent and the
 * buffer is built from the current state when it is sent, so a superseded
 * write loses nothing. At least HID_OUT_PACE_MS pass between two writes on a
 * connection. The buffer is per connection and not touched until the next
 * write: hid_host and hids_host keep a pointer to it until the stack has sent
 * it, which may be after the call returned.
 *
 * Classic: output reports go on the interrupt channel (hid_host_send_report).
 * A control request in flight (HOP_CTRL) holds them back, because
 * hid_host_send_report() would overwrite the connection state it waits in.
 * LE: hids_host_send_write_report(); one write at a time.
 */

#include "hid_int.h"
#include "common/libc_min.h"
#include "input/inp.h"
#include "classic/hid_host.h"
#include "ble/gatt-service/hids_host.h"

#define HID_OUT_MAX_TRIES   50           /* busy retries, 20 ms each = 1 s */
#define HID_OUT_LE_BUSY_MAX 100          /* a write that never completes: 2 s */

static void hid_out_timer(btstack_timer_source_t *t);

static void hid_out_arm(struct HidDev *d, ULONG ms)
{
    btstack_run_loop_remove_timer(&d->out_timer);
    btstack_run_loop_set_timer_handler(&d->out_timer, hid_out_timer);
    btstack_run_loop_set_timer_context(&d->out_timer, d);
    btstack_run_loop_set_timer(&d->out_timer, ms);
    btstack_run_loop_add_timer(&d->out_timer);
}

void hid_out_request(struct HidDev *d, UBYTE what)
{
    d->out_dirty |= what;

    /* A timer that is pending already enforces the pacing. */
    if (btstack_run_loop_remove_timer(&d->out_timer)) {
        btstack_run_loop_add_timer(&d->out_timer);
        return;
    }
    hid_out_arm(d, 0);
}

void hid_out_le_written(struct HidDev *d)
{
    d->out_busy = 0;
    d->out_tries = 0;
    if (d->out_dirty)
        hid_out_arm(d, HID_OUT_PACE_MS);
}

void hid_out_cancel(struct HidDev *d)
{
    btstack_run_loop_remove_timer(&d->out_timer);
    d->out_dirty = 0;
    d->out_busy = 0;
    d->out_tries = 0;
}

/* Service whose descriptor has the Caps Lock LED, -1 if none. */
static int hid_out_led_service(const struct HidDev *d)
{
    UBYTE i;

    for (i = 0; i < d->n_services; i++) {
        if (d->caps[i].led_valid)
            return i;
    }
    return -1;
}

/* Builds and sends the LED report. Returns the BTstack status. */
static uint8_t hid_out_send_led(struct HidDev *d)
{
    int svc = hid_out_led_service(d);
    const struct HidCaps *c;
    UWORD len, rid;

    if (svc < 0)
        return ERROR_CODE_SUCCESS;       /* nothing to do */
    c = &d->caps[svc];
    len = c->led_len;
    if (len == 0 || len > HID_OUT_MAX)
        return ERROR_CODE_SUCCESS;

    memset(d->out_buf, 0, len);
    if (inp_caps_state())
        d->out_buf[c->led_bit >> 3] |= (UBYTE)(1 << (c->led_bit & 7));

    rid = c->led_rid;
    if (d->transport == HID_TR_CLASSIC) {
        if (d->protocol == HID_PROTOCOL_MODE_BOOT)
            rid = HID_REPORT_ID_UNDEFINED;   /* boot output reports carry no ID */
        return hid_host_send_report(d->cid, rid, d->out_buf, len);
    }
    if (rid == HID_REPORT_ID_UNDEFINED)
        rid = 0;
    return hids_host_send_write_report(d->cid, (UBYTE)rid, HID_REPORT_TYPE_OUTPUT,
                                       d->out_buf, (UBYTE)len);
}

static uint8_t hid_out_send_ds4(struct HidDev *d)
{
    UWORD rid = 0;
    UWORD len = hid_quirk_build_output(d, d->out_buf, &rid);

    if (len == 0 || d->transport != HID_TR_CLASSIC)
        return ERROR_CODE_SUCCESS;
    return hid_host_send_report(d->cid, rid, d->out_buf, len);
}

static void hid_out_timer(btstack_timer_source_t *t)
{
    struct HidDev *d = (struct HidDev *)btstack_run_loop_get_timer_context(t);
    UBYTE what;
    uint8_t st;

    if (d->state != HDS_SETUP && d->state != HDS_READY) {
        if (d->state != HDS_FREE && d->state != HDS_CLOSING)
            hid_out_arm(d, HID_OUT_PACE_MS);
        return;
    }
    if (!d->out_dirty)
        return;                          /* only the pacing delay ran out */
    if (d->sdp_wait)
        return;                          /* hid_host refuses output now; hid_classic.c asks again */

    if (d->op == HOP_CTRL) {
        hid_out_arm(d, HID_OUT_PACE_MS);
        return;
    }
    if (d->out_busy) {
        if (++d->out_tries >= HID_OUT_LE_BUSY_MAX) {
            BT_LOG(BTLOG_DEBUG, BTMOD_HID, "output write never completed");
            d->out_busy = 0;
            d->out_tries = 0;
        }
        hid_out_arm(d, HID_OUT_PACE_MS);
        return;
    }

    what = (d->out_dirty & HOUT_DS4) ? HOUT_DS4 : HOUT_LED;
    st = (what == HOUT_DS4) ? hid_out_send_ds4(d) : hid_out_send_led(d);

    if (st == ERROR_CODE_COMMAND_DISALLOWED) {
        if (++d->out_tries >= HID_OUT_MAX_TRIES) {
            BT_LOG(BTLOG_DEBUG, BTMOD_HID, "output 0x%02x dropped: link busy", (unsigned)what);
            d->out_dirty &= (UBYTE)~what;
            d->out_tries = 0;
        }
        if (d->out_dirty)
            hid_out_arm(d, HID_OUT_PACE_MS);
        return;
    }

    d->out_tries = 0;
    d->out_dirty &= (UBYTE)~what;
    if (st != ERROR_CODE_SUCCESS) {
        BT_LOG(BTLOG_DEBUG, BTMOD_HID, "output 0x%02x failed: 0x%02x", (unsigned)what, (unsigned)st);
    } else if (d->transport == HID_TR_LE && what == HOUT_LED && hid_out_led_service(d) >= 0) {
        d->out_busy = 1;                 /* until HID_REPORT_WRITTEN */
    }

    /* The pacing timer runs even when nothing is left to send. */
    hid_out_arm(d, HID_OUT_PACE_MS);
}

/* The Caps Lock state changed: update the LED of every keyboard. */
void hid_out_caps_changed(BOOL on)
{
    UBYTE i;

    UNUSED(on);                          /* the state is read when sending */
    for (i = 0; i < HID_MAX_DEVS; i++) {
        struct HidDev *d = &hid_devs[i];

        if ((d->state == HDS_READY || d->state == HDS_SETUP) &&
            (d->kinds & HIDK_KEYBOARD) && hid_out_led_service(d) >= 0)
            hid_out_request(d, HOUT_LED);
    }
}
