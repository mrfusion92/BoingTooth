/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Audio package, init and shutdown: BTstack global setup for A2DP, AVRCP and
 * HFP, SDP records and profile registration with P3, the HCI event handler,
 * default-device resolution, the AudInfo snapshot and the event helpers.
 */

#include <proto/exec.h>

#include "audio/aud_internal.h"
#include "device/cfg.h"

#include "btstack_event.h"
#include "btstack_util.h"
#include "classic/avdtp.h"
#include "classic/avrcp_target.h"
#include "classic/avrcp_controller.h"
#include "classic/sdp_server.h"
#include "classic/sdp_util.h"
#include "common/libc_min.h"

/* ---------------------------------------------------------------------- */
/* Globals                                                                  */
/* ---------------------------------------------------------------------- */

struct AudA2dp   aud_a2dp;
struct AudHfp    aud_hfp;
struct AudStream aud_streams[AUD_NUM_SLOTS];

static btstack_packet_callback_registration_t aud_hci_reg;
static BOOL aud_up;

/* ---------------------------------------------------------------------- */
/* BTstack entry points                                                     */
/* ---------------------------------------------------------------------- */

/* BTstack's A2DP, AVRCP and HFP stay registered with L2CAP, RFCOMM and HCI
   after aud_shutdown(), while the stack goes down: a connection that fails or
   arrives then still produces events. Their *_deinit() would clear the
   callbacks those events are sent to (a crash at STOP: HFP called a NULL
   callback for a headset's failed service level connection). So BTstack is
   reset at the next aud_init(), and until then these entry points drop the
   events. */
static void aud_bt_a2dp(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_a2dp_packet_handler(type, channel, p, size);
}

static void aud_bt_avrcp(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_avrcp_packet_handler(type, channel, p, size);
}

static void aud_bt_avrcp_target(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_avrcp_target_handler(type, channel, p, size);
}

static void aud_bt_avrcp_controller(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_avrcp_controller_handler(type, channel, p, size);
}

static void aud_bt_hfp(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_hfp_packet_handler(type, channel, p, size);
}

static void aud_bt_sco(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (aud_up)
        aud_hfp_sco_handler(type, channel, p, size);
}

/* HFP indicator tables (same shape as BTstack's hfp_ag_demo.c). The Amiga is
   not a phone: no call features, the indicators only keep headsets happy. */
static hfp_ag_indicator_t aud_ag_indicators[AUD_HFP_N_AG_INDICATORS] = {
    /* index, name, min, max, status, mandatory, enabled, changed */
    { 1, "service",   0, 1, 1, 0, 0, 0 },
    { 2, "call",      0, 1, 0, 1, 1, 0 },
    { 3, "callsetup", 0, 3, 0, 1, 1, 0 },
    { 4, "battchg",   0, 5, 5, 0, 0, 0 },
    { 5, "signal",    0, 5, 5, 0, 1, 0 },
    { 6, "roam",      0, 1, 0, 0, 1, 0 },
    { 7, "callheld",  0, 2, 0, 1, 1, 0 }
};

static hfp_generic_status_indicator_t aud_hf_indicators[AUD_HFP_N_HF_INDICATORS] = {
    { HFP_HF_INDICATOR_UUID_ENHANCED_SAFETY, 1 },
    { HFP_HF_INDICATOR_UUID_BATTERY_LEVEL,   1 }
};

/* UUID16 lists for "the device supports this profile" (0-terminated). */
static const UWORD aud_uuids_a2dp[] = { 0x110B /* A2DP sink */, 0 };
static const UWORD aud_uuids_hfp[]  = { 0x111E /* Handsfree */, 0 };

/* ---------------------------------------------------------------------- */
/* SDP records                                                              */
/* ---------------------------------------------------------------------- */

#define AUD_SDP_RECORD_SIZE  256

static UWORD aud_sdp_a2dp(UBYTE *buf, UWORD size, UBYTE index, ULONG handle)
{
    ULONG len;

    if (size < AUD_SDP_RECORD_SIZE)
        return 0;
    memset(buf, 0, size);
    switch (index) {
    case 0:
        a2dp_source_create_sdp_record(buf, handle, AVDTP_SOURCE_FEATURE_MASK_PLAYER,
                                      "BoingTooth Audio", "Amiga");
        break;
    case 1:
        avrcp_target_create_sdp_record(buf, handle, AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER,
                                       "BoingTooth Audio", "Amiga");
        break;
    case 2:
        avrcp_controller_create_sdp_record(buf, handle, AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER,
                                           "BoingTooth Audio", "Amiga");
        break;
    default:
        return 0;
    }
    len = de_get_len(buf);
    return (len <= size) ? (UWORD)len : 0;
}

static UWORD aud_sdp_hfp(UBYTE *buf, UWORD size, UBYTE index, ULONG handle)
{
    uint8_t codecs[2];
    uint8_t n = 0;
    ULONG len;

    if (index != 0 || size < AUD_SDP_RECORD_SIZE)
        return 0;
    codecs[n++] = HFP_CODEC_CVSD;
    if (cfg_get()->bc_Wideband)
        codecs[n++] = HFP_CODEC_MSBC;
    memset(buf, 0, size);
    hfp_ag_create_sdp_record_with_codecs(buf, handle, CORE_RFCOMM_CHANNEL_HFP_AG,
                                         "BoingTooth Audio Gateway", 0,
                                         (uint16_t)AUD_HFP_AG_FEATURES, n, codecs);
    len = de_get_len(buf);
    return (len <= size) ? (UWORD)len : 0;
}

/* ---------------------------------------------------------------------- */
/* Profile callbacks (P3)                                                   */
/* ---------------------------------------------------------------------- */

static BTErr aud_connect_a2dp(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    uint16_t cid = 0;
    uint8_t status;

    UNUSED(addr_type);
    UNUSED(connf);
    if (aud_a2dp.a2dp_cid != 0) {
        if (bd_addr_cmp(aud_a2dp.addr, addr) == 0)
            return BT_OK;
        return BTERR_BUSY;
    }
    if (aud_a2dp_update_caps() == 0)
        return BTERR_LIMIT;
    if (aud_a2dp.state != A2S_IDLE)
        return BTERR_BUSY;
    status = a2dp_source_establish_stream((uint8_t *)addr, &cid);
    if (status != ERROR_CODE_SUCCESS)
        return err_from_status(status);
    aud_a2dp.a2dp_cid = cid;
    bd_addr_copy(aud_a2dp.addr, addr);
    aud_a2dp.state = A2S_CONNECTING;
    return BT_OK;
}

static BTErr aud_connect_hfp(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    uint8_t status;

    UNUSED(addr_type);
    UNUSED(connf);
    if (aud_hfp.state != HFS_IDLE) {
        if (bd_addr_cmp(aud_hfp.addr, addr) == 0)
            return BT_OK;
        return BTERR_BUSY;
    }
    status = hfp_ag_establish_service_level_connection((uint8_t *)addr);
    if (status != ERROR_CODE_SUCCESS)
        return err_from_status(status);
    bd_addr_copy(aud_hfp.addr, addr);
    aud_hfp.state = HFS_SLC_CONNECTING;
    return BT_OK;
}

static void aud_disconnect_a2dp(const bd_addr_t addr, UBYTE addr_type)
{
    UNUSED(addr_type);
    if (aud_a2dp.a2dp_cid != 0 && bd_addr_cmp(aud_a2dp.addr, addr) == 0) {
        if (aud_a2dp.avrcp_cid != 0)
            avrcp_disconnect(aud_a2dp.avrcp_cid);
        a2dp_source_disconnect(aud_a2dp.a2dp_cid);
    }
}

static void aud_disconnect_hfp(const bd_addr_t addr, UBYTE addr_type)
{
    UNUSED(addr_type);
    if (aud_hfp.state != HFS_IDLE && bd_addr_cmp(aud_hfp.addr, addr) == 0 &&
        aud_hfp.acl != HCI_CON_HANDLE_INVALID) {
        aud_hfp.state = HFS_SLC_RELEASING;
        hfp_ag_release_service_level_connection(aud_hfp.acl);
    }
}

static void aud_power(BOOL on)
{
    if (on) {
        aud_a2dp_update_caps();
        aud_hfp_update_codecs();
    } else {
        aud_stream_close_all(BTERR_NOTCONNECTED);
    }
}

const struct CoreProfile aud_profile_a2dp = {
    "A2DP",                                   /* name */
    BTPROF_A2DP,                              /* mask */
    CORE_PROF_F_HOST_RECONNECT | CORE_PROF_F_CONNECT_ON_INCOMING,
    CORE_TRANSPORT_CLASSIC,
    1,                                        /* priority */
    0x00200000UL,                             /* class of device: audio */
    AUD_SDP_RECORD_SIZE,
    3,                                        /* A2DP source, AVRCP TG, AVRCP CT */
    0,
    aud_uuids_a2dp,
    aud_sdp_a2dp,
    aud_connect_a2dp,
    aud_disconnect_a2dp,
    NULL,
    NULL,
    aud_power
};

const struct CoreProfile aud_profile_hfp = {
    "HFP",
    BTPROF_HFP,
    CORE_PROF_F_HOST_RECONNECT | CORE_PROF_F_CONNECT_ON_INCOMING,
    CORE_TRANSPORT_CLASSIC,
    2,
    0x00400000UL,                             /* class of device: telephony */
    AUD_SDP_RECORD_SIZE,
    1,
    0,
    aud_uuids_hfp,
    aud_sdp_hfp,
    aud_connect_hfp,
    aud_disconnect_hfp,
    NULL,
    NULL,
    NULL
};

/* ---------------------------------------------------------------------- */
/* HCI and port notifications                                               */
/* ---------------------------------------------------------------------- */

static void aud_hci_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t n)
{
    UNUSED(channel);
    if (type != HCI_EVENT_PACKET)
        return;
    switch (hci_event_packet_get_type(p)) {
    case BTSTACK_EVENT_STATE:
        if (btstack_event_state_get_state(p) == HCI_STATE_WORKING) {
            aud_hfp_update_codecs();
            aud_a2dp_update_caps();
        }
        break;
    case HCI_EVENT_COMMAND_COMPLETE:
        if (n >= 6 && hci_event_command_complete_get_command_opcode(p) == AUD_OP_BCM_ACL_PRIORITY)
            AUD_LOG(BTLOG_INFO, "A2DP link priority %s, status 0x%02x",
                    aud_a2dp.prio_want ? "high" : "normal", (unsigned)p[5]);
        break;
    case HCI_EVENT_DISCONNECTION_COMPLETE:
        if (hci_event_disconnection_complete_get_status(p) == 0)
            aud_stream_link_lost(hci_event_disconnection_complete_get_connection_handle(p));
        break;
    default:
        break;
    }
}

static void aud_port_notify(UBYTE what, ULONG value)
{
    UNUSED(value);
    if (what == PORT_NOTE_BAUD && aud_up)
        aud_a2dp_update_caps();
}

static struct PortListener aud_port_listener = { NULL, aud_port_notify };

/* ---------------------------------------------------------------------- */
/* Init / shutdown                                                          */
/* ---------------------------------------------------------------------- */

BTErr aud_init(void)
{
    BTErr err;
    UBYTE i;

    memset(&aud_a2dp, 0, sizeof(aud_a2dp));
    memset(&aud_hfp, 0, sizeof(aud_hfp));
    memset(aud_streams, 0, sizeof(aud_streams));
    for (i = 0; i < AUD_NUM_SLOTS; i++) {
        aud_streams[i].waitq.mlh_Head = (struct MinNode *)&aud_streams[i].waitq.mlh_Tail;
        aud_streams[i].waitq.mlh_Tail = NULL;
        aud_streams[i].waitq.mlh_TailPred = (struct MinNode *)&aud_streams[i].waitq.mlh_Head;
    }

    /* BTstack's profile state of the previous run (see aud_bt_a2dp) */
    hfp_ag_deinit();
    avrcp_controller_deinit();
    avrcp_target_deinit();
    avrcp_deinit();
    a2dp_source_deinit();

    /* A2DP source with one SBC endpoint (aud_a2dp_init_state creates it). */
    a2dp_source_init();
    a2dp_source_register_packet_handler(aud_bt_a2dp);
    aud_a2dp_init_state();
    if (aud_a2dp.local_seid == 0) {
        AUD_LOG(BTLOG_ERROR, "no stream endpoint for A2DP");
        return BTERR_NOMEM;
    }
    a2dp_source_register_media_config_validator(aud_a2dp_validate_config);

    /* AVRCP: target for the keys, controller for absolute volume. */
    avrcp_init();
    avrcp_register_packet_handler(aud_bt_avrcp);
    avrcp_target_init();
    avrcp_target_register_packet_handler(aud_bt_avrcp_target);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(aud_bt_avrcp_controller);

    /* HFP audio gateway. */
    aud_hfp_init_state();
    hci_set_sco_voice_setting(AUD_HFP_SCO_VOICE_SETTING);
    hfp_ag_init(CORE_RFCOMM_CHANNEL_HFP_AG);
    hfp_ag_init_supported_features(AUD_HFP_AG_FEATURES);
    aud_hfp_update_codecs();
    hfp_ag_init_ag_indicators(AUD_HFP_N_AG_INDICATORS, aud_ag_indicators);
    hfp_ag_init_hf_indicators(AUD_HFP_N_HF_INDICATORS, aud_hf_indicators);
    hfp_ag_init_call_hold_services(0, NULL);
    hfp_ag_set_use_in_band_ring_tone(0);
    hfp_ag_register_packet_handler(aud_bt_hfp);
    hci_register_sco_packet_handler(aud_bt_sco);

    aud_hci_reg.callback = aud_hci_handler;
    hci_add_event_handler(&aud_hci_reg);
    port_add_listener(&aud_port_listener);

    err = core_register_profile(&aud_profile_a2dp);
    if (err != BT_OK) {
        AUD_LOG(BTLOG_ERROR, "A2DP profile registration failed (%ld)", (long)err);
        return err;
    }
    err = core_register_profile(&aud_profile_hfp);
    if (err != BT_OK) {
        AUD_LOG(BTLOG_ERROR, "HFP profile registration failed (%ld)", (long)err);
        return err;
    }
    aud_up = TRUE;
    AUD_LOG(BTLOG_INFO, "audio ready (A2DP source, AVRCP, HFP AG)");
    return BT_OK;
}

void aud_shutdown(void)
{
    if (!aud_up)
        return;
    aud_up = FALSE;
    aud_stream_close_all(BTERR_NOTCONNECTED);
    aud_hfp_shutdown();
    aud_avrcp_shutdown();
    aud_a2dp_shutdown();
    port_remove_listener(&aud_port_listener);
    hci_remove_event_handler(&aud_hci_reg);
    /* No BTstack *_deinit() here: see aud_bt_a2dp */
}

void aud_config_changed(void)
{
    if (!aud_up)
        return;
    aud_a2dp_update_caps();
    aud_hfp_update_codecs();
}

/* ---------------------------------------------------------------------- */
/* Device resolution                                                        */
/* ---------------------------------------------------------------------- */

static BOOL aud_addr_is_zero(const UBYTE a[6])
{
    UBYTE i, v = 0;

    for (i = 0; i < 6; i++)
        v |= a[i];
    return v == 0;
}

BTErr aud_resolve_device(UBYTE kind, const UBYTE addr_in[6], bd_addr_t out, BOOL *connected)
{
    BOOL conn = FALSE;
    BTErr err = BT_OK;

    if (!aud_addr_is_zero(addr_in)) {
        bd_addr_copy(out, addr_in);
    } else if (kind == BTSTREAM_A2DP && aud_a2dp.a2dp_cid != 0) {
        bd_addr_copy(out, aud_a2dp.addr);
    } else if (kind == BTSTREAM_HFP && aud_hfp.state >= HFS_SLC_UP &&
               aud_hfp.state != HFS_SLC_RELEASING) {
        bd_addr_copy(out, aud_hfp.addr);
    } else {
        err = core_find_audio_device(kind, out);
        if (err != BT_OK)
            return BTERR_NOTFOUND;
    }
    if (kind == BTSTREAM_A2DP)
        conn = aud_a2dp.a2dp_cid != 0 && bd_addr_cmp(aud_a2dp.addr, out) == 0;
    else
        conn = aud_hfp.state >= HFS_SLC_UP && aud_hfp.state != HFS_SLC_RELEASING &&
               bd_addr_cmp(aud_hfp.addr, out) == 0;
    if (connected != NULL)
        *connected = conn;
    return BT_OK;
}

/* ---------------------------------------------------------------------- */
/* Info snapshot                                                            */
/* ---------------------------------------------------------------------- */

void aud_get_info(struct AudInfo *out)
{
    Forbid();
    memset(out, 0, sizeof(*out));
    out->a2dp_state = aud_streams[AUD_SLOT_A2DP].state;
    out->hfp_state = aud_streams[AUD_SLOT_HFP].state;
    aud_a2dp_fill_info(out);
    aud_hfp_fill_info(out);
    Permit();
}

/* ---------------------------------------------------------------------- */
/* Events                                                                   */
/* ---------------------------------------------------------------------- */

static void aud_event_fill_addr(struct BTEvent *ev, UBYTE slot)
{
    if (slot == AUD_SLOT_A2DP)
        dev_event_addr(ev, aud_a2dp.addr, BTADDR_CLASSIC);
    else
        dev_event_addr(ev, aud_hfp.addr, BTADDR_CLASSIC);
}

void aud_post_stream_state(UBYTE slot, BTErr reason)
{
    struct BTEvent ev;
    struct AudStream *s = &aud_streams[slot];

    dev_event_init(&ev, BTEV_STREAM_STATE);
    aud_event_fill_addr(&ev, slot);
    ev.be_Profile = (slot == AUD_SLOT_A2DP) ? BTPROFB_A2DP : BTPROFB_HFP;
    if (s->kind != 0)
        ev.be_Handle = s->handle;
    ev.be_Status = (WORD)reason;
    ev.be_Detail = reason;
    ev.be_U.Stream.Kind = (slot == AUD_SLOT_A2DP) ? BTSTREAM_A2DP : BTSTREAM_HFP;
    ev.be_U.Stream.State = s->state;
    if (slot == AUD_SLOT_A2DP) {
        ev.be_U.Stream.Codec = BTCODEC_SBC;
        ev.be_U.Stream.Channels = (aud_a2dp.channel_mode == BTSBC_MONO) ? 1 : 2;
        ev.be_U.Stream.SampleRate = aud_a2dp.rate;
        ev.be_U.Stream.Volume = aud_a2dp.volume;
        ev.be_U.Stream.VolMax = 127;
    } else {
        ev.be_U.Stream.Codec = aud_hfp.codec;
        ev.be_U.Stream.Channels = 1;
        ev.be_U.Stream.SampleRate = (aud_hfp.codec == BTCODEC_MSBC) ? 16000 : 8000;
        ev.be_U.Stream.Volume = aud_hfp.spk_gain;
        ev.be_U.Stream.VolMax = 15;
    }
    dev_post_event(&ev);
}

void aud_post_volume(UBYTE slot, UBYTE what, UBYTE value, UBYTE max)
{
    struct BTEvent ev;
    struct AudStream *s = &aud_streams[slot];

    dev_event_init(&ev, BTEV_STREAM_VOLUME);
    aud_event_fill_addr(&ev, slot);
    ev.be_Profile = (slot == AUD_SLOT_A2DP) ? BTPROFB_A2DP : BTPROFB_HFP;
    if (s->kind != 0)
        ev.be_Handle = s->handle;
    ev.be_U.Stream.Kind = (slot == AUD_SLOT_A2DP) ? BTSTREAM_A2DP : BTSTREAM_HFP;
    ev.be_U.Stream.State = s->state;
    ev.be_U.Stream.What = what;
    ev.be_U.Stream.Volume = value;
    ev.be_U.Stream.VolMax = max;
    dev_post_event(&ev);
}

void aud_post_avrcp_key(const bd_addr_t addr, UBYTE op, UBYTE pressed)
{
    struct BTEvent ev;

    dev_event_init(&ev, BTEV_AVRCP_KEY);
    dev_event_addr(&ev, addr, BTADDR_CLASSIC);
    ev.be_Profile = BTPROFB_AVRCP;
    ev.be_U.Avrcp.Op = op;
    ev.be_U.Avrcp.Pressed = pressed;
    dev_post_event(&ev);
}

void aud_post_hfp_action(const bd_addr_t addr, UBYTE what, UBYTE arg)
{
    struct BTEvent ev;

    dev_event_init(&ev, BTEV_HFP);
    dev_event_addr(&ev, addr, BTADDR_CLASSIC);
    ev.be_Profile = BTPROFB_HFP;
    ev.be_U.Hfp.What = what;
    ev.be_U.Hfp.Arg = arg;
    dev_post_event(&ev);
}

void aud_post_battery(const bd_addr_t addr, UBYTE percent, UBYTE source)
{
    struct BTEvent ev;

    dev_event_init(&ev, BTEV_BATTERY);
    dev_event_addr(&ev, addr, BTADDR_CLASSIC);
    ev.be_Profile = BTPROFB_HFP;
    ev.be_U.Battery.Percent = percent;
    ev.be_U.Battery.Source = source;
    dev_post_event(&ev);
    core_device_set_battery(addr, BD_ADDR_TYPE_ACL, percent);
}
