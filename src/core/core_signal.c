/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * core_signal.c: signal strength of the connected devices (P3 7.8).
 *
 * While there are links, HCI_Read_RSSI is sent for each of them every
 * CORE_SIGNAL_MS. The controller answers from what it measured last: nothing
 * goes over the air and a link in sniff mode is not woken up.
 */
#include "btstack_config.h"
#include "core_int.h"
#include "gap.h"

static btstack_timer_source_t signal_timer;
static BOOL signal_armed;

/* Two scales: LE gives dBm; classic gives dB above (+) or below (-) the
   controller's ideal range, inside which it reads 0. A level is left only
   when the value is CORE_SIGNAL_HYST dB past its limit. */
UBYTE core_signal_level(BOOL le, LONG db, UBYTE old)
{
    LONG good = le ? CORE_SIGNAL_LE_GOOD : CORE_SIGNAL_BR_GOOD;
    LONG fair = le ? CORE_SIGNAL_LE_FAIR : CORE_SIGNAL_BR_FAIR;

    if (old == BTSIGNAL_GOOD)
        good -= CORE_SIGNAL_HYST;
    if (old == BTSIGNAL_GOOD || old == BTSIGNAL_FAIR)
        fair -= CORE_SIGNAL_HYST;
    if (db >= good)
        return BTSIGNAL_GOOD;
    return db >= fair ? BTSIGNAL_FAIR : BTSIGNAL_WEAK;
}

static void signal_tick(btstack_timer_source_t *t)
{
    UBYTE i;
    BOOL any = FALSE;

    UNUSED(t);
    signal_armed = FALSE;
    for (i = 0; i < CORE_MAX_LINKS; i++) {
        const struct CoreLink *l = &core_links[i];

        if (!l->in_use)
            continue;
        any = TRUE;
        if (l->state == CORE_LINK_UP)
            gap_read_rssi(l->handle);
    }
    if (any) {
        signal_armed = TRUE;
        core_timer_start(&signal_timer, CORE_SIGNAL_MS, signal_tick, NULL);
    }
}

void core_signal_start(void)
{
    if (signal_armed)
        return;
    signal_armed = TRUE;
    core_timer_start(&signal_timer, CORE_SIGNAL_FIRST_MS, signal_tick, NULL);
}

void core_signal_stop(void)
{
    signal_armed = FALSE;
    core_timer_stop(&signal_timer);
}

void core_signal_on_event(const uint8_t *pkt)
{
    struct CoreLink *l = core_link_by_handle(gap_event_rssi_measurement_get_con_handle(pkt));
    LONG db = (BYTE)gap_event_rssi_measurement_get_rssi(pkt);
    LONG moved;
    UBYTE level;
    BOOL le;
    struct BTEvent ev;

    if (!l || l->state != CORE_LINK_UP)
        return;
    le = l->transport == CORE_TRANSPORT_LE;
    if (le && db == 127)                            /* "not available" */
        return;
    level = core_signal_level(le, db, l->signal);
    moved = db - l->signal_posted;
    if (moved < 0)
        moved = -moved;
    l->signal_db = (BYTE)db;
    if (level == l->signal && moved < CORE_SIGNAL_DELTA)
        return;
    l->signal = level;
    l->signal_posted = (BYTE)db;
    core_event_init(&ev, BTEV_SIGNAL, l->addr, l->addr_type, l->handle);
    ev.be_U.Signal.Level = level;
    ev.be_U.Signal.Db = (BYTE)db;
    core_post(&ev);
}
