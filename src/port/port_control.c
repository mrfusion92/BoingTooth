/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: btstack_control_t (chip power) over P1's
 * hw_power(), power-cycle timing and the failure budget.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "hw/hw.h"

#include "btstack_config.h"
#include "port_internal.h"

#define PWR_MIN_OFF_MS      250     /* chip discharge between two power cycles */
#define PWR_MAX_FAILED      3       /* bring-ups in a row without WORKING */

static ULONG off_time;
static BOOL  off_known;
static UBYTE failed_bringups;

static void pc_init(const void *config)
{
    (void)config;
}

static int pc_on(void)
{
    BTErr err;

    if (failed_bringups >= PWR_MAX_FAILED) {
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "giving up after %u failed bring-ups", (unsigned)failed_bringups);
        port_set_state(PORT_STATE_GAVEUP);
        return -1;
    }
    port_info.power_shared = hw_power_shared() ? 1 : 0;
    if (!port_info.power_shared && off_known) {
        ULONG since = port_time_ms() - off_time;

        if (since < PWR_MIN_OFF_MS)
            port_delay_ms(PWR_MIN_OFF_MS - since);
    }
    err = hw_power(TRUE);       /* includes the 120 ms settle */
    if (err != BT_OK) {
        BT_LOG(BTLOG_ERROR, BTMOD_PORT, "chip power on failed (%s)", err_name(err));
        failed_bringups++;
        return -1;
    }
    port_info.bringups++;
    failed_bringups++;
    port_dump_cmd_reset();
    port_set_state(PORT_STATE_STARTING);
    return 0;
}

static int pc_off(void)
{
    hw_power(FALSE);            /* P1 leaves a shared line high */
    if (!port_info.power_shared) {
        off_time = port_time_ms();
        off_known = TRUE;
        port_info.power_cycles++;
    }
    port_dump_cmd_reset();
    port_set_state(PORT_STATE_OFF);
    return 0;
}

static int pc_sleep(void)
{
    return 0;
}

static int pc_wake(void)
{
    return 0;
}

static void pc_register_for_power_notifications(void (*cb)(POWER_NOTIFICATION_t event))
{
    (void)cb;
}

static const btstack_control_t port_control = {
    pc_init,
    pc_on,
    pc_off,
    pc_sleep,
    pc_wake,
    pc_register_for_power_notifications,
};

const btstack_control_t *port_control_instance(void)
{
    return &port_control;
}

void port_control_note_working(void)
{
    failed_bringups = 0;
}

void port_control_clear_failure(void)
{
    failed_bringups = 0;
}
