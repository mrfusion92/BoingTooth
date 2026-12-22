/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * AVRCP next to A2DP: the target role receives the sink's keys (play, pause,
 * next, volume keys of headphones) and reports them as BTEV_AVRCP_KEY; the
 * controller role drives and follows the sink's absolute volume.
 *
 * The volume belongs to the sink: it is read when the connection comes up and
 * followed from then on. Only a value that a user or a program has set in this
 * connection is sent. A sink without absolute volume has no volume here: see
 * aud_cmd_volume().
 */

#include "audio/aud_internal.h"

#include "btstack_event.h"
#include "btstack_util.h"
#include "classic/avrcp_target.h"
#include "classic/avrcp_controller.h"
#include "common/libc_min.h"

#define AVRCP_UNKNOWN_MS  0xFFFFFFFFUL    /* "not available" in the play status */

static avrcp_playback_status_t aud_avrcp_status = AVRCP_PLAYBACK_STATUS_STOPPED;

/* The one "track" the Amiga offers to sinks that display metadata. */
static char aud_track_title[]  = "BoingTooth";
static char aud_track_artist[] = "Amiga";
static char aud_track_empty[]  = "";

static avrcp_track_t aud_track = {
    { 0, 0, 0, 0, 0, 0, 0, 0 },
    1,
    aud_track_title,
    aud_track_artist,
    aud_track_empty,
    aud_track_empty,
    0,
    0
};

/* ---------------------------------------------------------------------- */
/* Helpers                                                                  */
/* ---------------------------------------------------------------------- */

static void aud_avrcp_volume_timeout(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    aud_avrcp_volume_send();
}

void aud_avrcp_volume_send(void)
{
    uint8_t status;

    btstack_run_loop_remove_timer(&aud_a2dp.volume_timer);
    if (aud_a2dp.volume_want == AUD_VOLUME_NONE || !aud_a2dp.abs_volume_supported ||
        aud_a2dp.avrcp_cid == 0)
        return;                          /* a wanted volume waits for the sink's first report */
    status = avrcp_controller_set_absolute_volume(aud_a2dp.avrcp_cid, aud_a2dp.volume_want);
    if (status == ERROR_CODE_COMMAND_DISALLOWED) {
        /* another command is running; a newer value just replaces this one */
        btstack_run_loop_set_timer_handler(&aud_a2dp.volume_timer, aud_avrcp_volume_timeout);
        btstack_run_loop_set_timer(&aud_a2dp.volume_timer, AUD_VOLUME_RETRY_MS);
        btstack_run_loop_add_timer(&aud_a2dp.volume_timer);
        return;
    }
    aud_a2dp.volume_want = AUD_VOLUME_NONE;
}

void aud_avrcp_volume_reset(void)
{
    btstack_run_loop_remove_timer(&aud_a2dp.volume_timer);
    aud_a2dp.abs_volume_supported = 0;
    aud_a2dp.volume = AUD_VOLUME_FULL;
    aud_a2dp.volume_sink = AUD_VOLUME_FULL;
    aud_a2dp.volume_want = AUD_VOLUME_NONE;
}

static void aud_avrcp_volume_from_sink(UBYTE v)
{
    BOOL first = !aud_a2dp.abs_volume_supported;

    v &= 0x7F;
    aud_a2dp.abs_volume_supported = 1;
    aud_a2dp.volume_sink = v;
    if (first && aud_a2dp.volume_want != AUD_VOLUME_NONE)
        aud_avrcp_volume_send();         /* set by a program before the sink could take it */
    if (!first && aud_a2dp.volume == v)
        return;
    aud_a2dp.volume = v;
    aud_post_volume(AUD_SLOT_A2DP, 0, v, 127);
    aud_stream_wake_waiters(AUD_SLOT_A2DP);
}

static void aud_avrcp_up(const uint8_t *p)
{
    uint16_t cid = avrcp_subevent_connection_established_get_avrcp_cid(p);

    aud_a2dp.avrcp_cid = cid;
    avrcp_target_support_event(cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
    avrcp_target_support_event(cid, AVRCP_NOTIFICATION_EVENT_TRACK_CHANGED);
    avrcp_target_support_event(cid, AVRCP_NOTIFICATION_EVENT_NOW_PLAYING_CONTENT_CHANGED);
    avrcp_target_set_now_playing_info(cid, &aud_track, 1);
    avrcp_target_set_playback_status(cid, aud_avrcp_status);
    avrcp_controller_enable_notification(cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
}

/* ---------------------------------------------------------------------- */
/* Generic handler: connection established / released                       */
/* ---------------------------------------------------------------------- */

void aud_avrcp_packet_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    uint8_t status;
    bd_addr_t addr;

    UNUSED(channel);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != HCI_EVENT_AVRCP_META)
        return;

    switch (p[2]) {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
        status = avrcp_subevent_connection_established_get_status(p);
        avrcp_subevent_connection_established_get_bd_addr(p, addr);
        if (status != ERROR_CODE_SUCCESS) {
            AUD_LOG(BTLOG_INFO, "AVRCP connect failed, status 0x%02x", status);
            if (aud_a2dp.avrcp_cid == avrcp_subevent_connection_established_get_avrcp_cid(p))
                aud_a2dp.avrcp_cid = 0;
            break;
        }
        if (aud_a2dp.a2dp_cid != 0 && bd_addr_cmp(addr, aud_a2dp.addr) != 0) {
            /* AVRCP from a device that is not our A2DP sink: not used */
            avrcp_disconnect(avrcp_subevent_connection_established_get_avrcp_cid(p));
            break;
        }
        if (aud_a2dp.a2dp_cid == 0)
            bd_addr_copy(aud_a2dp.addr, addr);
        aud_avrcp_up(p);
        AUD_LOG(BTLOG_INFO, "AVRCP connected");
        break;

    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        if (aud_a2dp.avrcp_cid == avrcp_subevent_connection_released_get_avrcp_cid(p)) {
            aud_a2dp.avrcp_cid = 0;
            aud_avrcp_volume_reset();
        }
        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Target handler: keys of the sink, play status                            */
/* ---------------------------------------------------------------------- */

void aud_avrcp_target_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    UNUSED(channel);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != HCI_EVENT_AVRCP_META)
        return;

    switch (p[2]) {
    case AVRCP_SUBEVENT_PLAY_STATUS_QUERY:
        avrcp_target_play_status(avrcp_subevent_play_status_query_get_avrcp_cid(p),
                                 AVRCP_UNKNOWN_MS, AVRCP_UNKNOWN_MS, aud_avrcp_status);
        break;

    case AVRCP_SUBEVENT_OPERATION:
        aud_post_avrcp_key(aud_a2dp.addr,
                           avrcp_subevent_operation_get_operation_id(p),
                           avrcp_subevent_operation_get_button_pressed(p) ? 1 : 0);
        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Controller handler: absolute volume                                      */
/* ---------------------------------------------------------------------- */

void aud_avrcp_controller_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    UNUSED(channel);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != HCI_EVENT_AVRCP_META)
        return;

    switch (p[2]) {
    case AVRCP_SUBEVENT_NOTIFICATION_STATE:
        /* Enabled: the sink's volume follows at once as NOTIFICATION_VOLUME_CHANGED */
        if (avrcp_subevent_notification_state_get_event_id(p) == AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED &&
            !avrcp_subevent_notification_state_get_enabled(p)) {
            aud_avrcp_volume_reset();
            AUD_LOG(BTLOG_INFO, "the sink has no absolute volume");
        }
        break;

    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED:
        aud_avrcp_volume_from_sink(avrcp_subevent_notification_volume_changed_get_absolute_volume(p));
        break;

    case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE:
        if (!aud_a2dp.abs_volume_supported)
            break;
        /* A refusal carries an error code in place of the volume */
        aud_avrcp_volume_from_sink(
            avrcp_subevent_set_absolute_volume_response_get_command_type(p) == AVRCP_CTYPE_RESPONSE_ACCEPTED ?
            avrcp_subevent_set_absolute_volume_response_get_absolute_volume(p) : aud_a2dp.volume_sink);
        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Called by aud_a2dp.c and aud_main.c                                      */
/* ---------------------------------------------------------------------- */

void aud_avrcp_set_status(avrcp_playback_status_t status)
{
    aud_avrcp_status = status;
    if (aud_a2dp.avrcp_cid != 0)
        avrcp_target_set_playback_status(aud_a2dp.avrcp_cid, status);
}

void aud_avrcp_connect(const bd_addr_t addr)
{
    uint16_t cid = 0;

    if (aud_a2dp.avrcp_cid != 0)
        return;
    if (avrcp_connect((uint8_t *)addr, &cid) == ERROR_CODE_SUCCESS)
        aud_a2dp.avrcp_cid = cid;
}

void aud_avrcp_shutdown(void)
{
    if (aud_a2dp.avrcp_cid != 0) {
        avrcp_disconnect(aud_a2dp.avrcp_cid);
        aud_a2dp.avrcp_cid = 0;
    }
    aud_avrcp_volume_reset();
}
