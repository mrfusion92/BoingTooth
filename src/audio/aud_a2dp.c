/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * A2DP source on BTstack's a2dp_source: one SBC stream endpoint, stream
 * configuration, start/suspend, real-time paced media packet sending (can-send-
 * now), bitpool budget derived from the UART bandwidth. The device never
 * encodes: STREAMWRITE hands over complete SBC chunks (boingtooth.audio).
 */

#include <proto/exec.h>

#include "audio/aud_internal.h"
#include "device/cfg.h"

#include "bluetooth_company_id.h"
#include "btstack_event.h"
#include "btstack_util.h"
#include "classic/avdtp.h"
#include "classic/avdtp_util.h"
#include "classic/avdtp_source.h"
#include "classic/avrcp_controller.h"
#include "common/libc_min.h"

#define A2DP_SLOT  AUD_SLOT_A2DP

static avdtp_stream_endpoint_t *aud_ep;
static BOOL aud_suspended_once;          /* a stream was suspended since the last configuration */

/* SBC capabilities (byte 3 = maximum bitpool, written by aud_a2dp_update_caps)
   and the buffer BTstack writes the chosen configuration into. */
static uint8_t aud_sbc_caps[4] = {
    (AVDTP_SBC_44100 | AVDTP_SBC_48000) << 4 |
        (AVDTP_SBC_JOINT_STEREO | AVDTP_SBC_STEREO | AVDTP_SBC_DUAL_CHANNEL | AVDTP_SBC_MONO),
    0xFF,                       /* all block lengths, both subband counts, both allocation methods */
    AUD_BP_MIN_CAPS,
    AUD_BP_ABS_MAX
};
static uint8_t aud_sbc_config[4];

static void aud_a2dp_tick(btstack_timer_source_t *ts);
static void aud_a2dp_prio_run(btstack_timer_source_t *ts);
static void aud_a2dp_set_priority(uint8_t on);
static void aud_a2dp_open_done(void);
static void aud_a2dp_ctrl_timeout(btstack_timer_source_t *ts);
static void aud_a2dp_open_timeout(btstack_timer_source_t *ts);
static void aud_a2dp_avrcp_timeout(btstack_timer_source_t *ts);

/* ---------------------------------------------------------------------- */
/* Helpers                                                                  */
/* ---------------------------------------------------------------------- */

static uint32_t aud_samples_per_frame(void)
{
    return (uint32_t)aud_a2dp.blocks * aud_a2dp.subbands;
}

/* SBC frame length in bytes (A2DP specification, section 12.9). */
static uint32_t aud_sbc_frame_len(uint8_t mode, uint8_t blocks, uint8_t subbands, uint8_t bitpool)
{
    uint32_t ch = (mode == BTSBC_MONO) ? 1 : 2;
    uint32_t bits;

    switch (mode) {
    case BTSBC_DUAL:  bits = (uint32_t)blocks * 2 * bitpool; break;
    case BTSBC_JOINT: bits = subbands + (uint32_t)blocks * bitpool; break;
    default:          bits = (uint32_t)blocks * bitpool; break;
    }
    return 4 + (4 * subbands * ch) / 8 + (bits + 7) / 8;
}

static void aud_a2dp_timer_stop(btstack_timer_source_t *t)
{
    btstack_run_loop_remove_timer(t);
}

static void aud_a2dp_timer_start(btstack_timer_source_t *t, uint32_t ms)
{
    btstack_run_loop_remove_timer(t);
    btstack_run_loop_set_timer(t, ms);
    btstack_run_loop_add_timer(t);
}

/* BTSS_* of the current state, for an open handle. */
static void aud_a2dp_sync_state(BTErr reason)
{
    UBYTE st;

    if (aud_streams[A2DP_SLOT].kind == 0)
        return;
    switch (aud_a2dp.state) {
    case A2S_CONNECTING:
    case A2S_RECONFIGURING:
    case A2S_RELEASING:
        st = BTSS_CONNECTING;
        break;
    case A2S_STARTING:
        st = BTSS_STARTING;
        break;
    case A2S_STREAMING:
    case A2S_SUSPENDING:
        st = BTSS_STREAMING;
        break;
    case A2S_CONFIGURED:
        if (aud_a2dp.flags & A2F_PREEMPTED)
            st = BTSS_PREEMPTED;
        else
            st = aud_suspended_once ? BTSS_SUSPENDED : BTSS_OPEN;
        break;
    default:
        st = BTSS_LOST;
        break;
    }
    aud_stream_set_state(A2DP_SLOT, st, reason);
}

static void aud_a2dp_complete_ctrl(BTErr err)
{
    struct IOBTReq *io = aud_a2dp.ctrl_pending;

    if (io == NULL)
        return;
    aud_a2dp.ctrl_pending = NULL;
    aud_a2dp_timer_stop(&aud_a2dp.ctrl_timer);
    dev_reply(io, err);
}

static ULONG aud_a2dp_queued_ms(void)
{
    if (aud_a2dp.rate == 0)
        return 0;
    return (aud_a2dp.queued_samples * 1000UL) / aud_a2dp.rate;
}

static void aud_a2dp_pop_reply(struct IOBTReq *io, BTErr err, ULONG actual)
{
    aud_req_remove(io);
    io->iobt_Req.io_Actual = actual;
    io->iobt_Req.io_Offset = aud_a2dp_queued_ms() | aud_a2dp.status_bits;
    aud_a2dp.status_bits = 0;
    dev_reply(io, err);
}

static uint16_t aud_chunk_samples(const struct IOBTReq *io)
{
    const struct BTAudioChunk *c = (const struct BTAudioChunk *)io->iobt_Req.io_Data;

    return c->bach_Samples;
}

void aud_a2dp_flush(BTErr err)
{
    struct IOBTReq *io;

    while ((io = aud_req_rem_head(&aud_a2dp.writeq)) != NULL) {
        io->iobt_Req.io_Actual = 0;
        io->iobt_Req.io_Offset = 0;
        dev_reply(io, err);
    }
    aud_a2dp.queued_samples = 0;
    aud_a2dp.queued_chunks = 0;
}

/* ---------------------------------------------------------------------- */
/* Bandwidth budget                                                         */
/* ---------------------------------------------------------------------- */

UBYTE aud_a2dp_bitpool_cap(ULONG baud, UBYTE quality, ULONG rate)
{
    ULONG limit, bp, budget, bytes_s;

    if (baud < AUD_MIN_BAUD)
        return 0;
    limit = (rate == 48000) ? AUD_BP_ABS_MAX_48K : AUD_BP_ABS_MAX;
    if (quality == BTAQ_STANDARD && limit > AUD_BP_STANDARD)
        limit = AUD_BP_STANDARD;
    else if (quality == BTAQ_LOW && limit > AUD_BP_LOW)
        limit = AUD_BP_LOW;
    if (rate == 0)
        rate = 44100;
    /* A2DP takes at most half of the UART (10 bits per byte). */
    budget = baud / 20;
    for (bp = limit; bp > AUD_BP_MIN_CAPS; bp--) {
        bytes_s = aud_sbc_frame_len(BTSBC_JOINT, 16, 8, (uint8_t)bp) * rate / 128;
        if (bytes_s * AUD_OVERHEAD_PERMILLE <= budget * 1000UL)
            return (UBYTE)bp;
    }
    return 0;
}

static ULONG aud_a2dp_uart_baud(void)
{
    struct PortInfo pi;

    port_get_info(&pi);
    if (pi.baud_current != 0)
        return pi.baud_current;
    return pi.baud_main;
}

UBYTE aud_a2dp_update_caps(void)
{
    UBYTE cap = aud_a2dp_bitpool_cap(aud_a2dp_uart_baud(), cfg_get()->bc_AudioQuality, 44100);

    aud_sbc_caps[3] = cap != 0 ? cap : AUD_BP_LOW;
    return cap;
}

/* ---------------------------------------------------------------------- */
/* Init / shutdown                                                          */
/* ---------------------------------------------------------------------- */

void aud_a2dp_init_state(void)
{
    aud_a2dp.writeq.mlh_Head = (struct MinNode *)&aud_a2dp.writeq.mlh_Tail;
    aud_a2dp.writeq.mlh_Tail = NULL;
    aud_a2dp.writeq.mlh_TailPred = (struct MinNode *)&aud_a2dp.writeq.mlh_Head;
    btstack_run_loop_set_timer_handler(&aud_a2dp.tick, aud_a2dp_tick);
    btstack_run_loop_set_timer_handler(&aud_a2dp.ctrl_timer, aud_a2dp_ctrl_timeout);
    btstack_run_loop_set_timer_handler(&aud_a2dp.open_timer, aud_a2dp_open_timeout);
    btstack_run_loop_set_timer_handler(&aud_a2dp.prio_timer, aud_a2dp_prio_run);
    btstack_run_loop_set_timer_handler(&aud_a2dp.avrcp_connect_timer, aud_a2dp_avrcp_timeout);
    aud_avrcp_volume_reset();
    aud_a2dp_update_caps();

    aud_ep = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC,
                                                aud_sbc_caps, sizeof(aud_sbc_caps),
                                                aud_sbc_config, sizeof(aud_sbc_config));
    if (aud_ep == NULL)
        return;
    avdtp_set_preferred_sampling_frequency(aud_ep, 44100);
    aud_a2dp.local_seid = avdtp_local_seid(aud_ep);
}

void aud_a2dp_shutdown(void)
{
    aud_a2dp.flags &= (UBYTE)~A2F_SUSPEND_AT_START;
    aud_a2dp_timer_stop(&aud_a2dp.tick);
    aud_a2dp_timer_stop(&aud_a2dp.ctrl_timer);
    aud_a2dp_timer_stop(&aud_a2dp.open_timer);
    aud_a2dp_timer_stop(&aud_a2dp.prio_timer);
    aud_a2dp_timer_stop(&aud_a2dp.avrcp_connect_timer);
    aud_a2dp_flush(BTERR_NOTCONNECTED);
    aud_a2dp_complete_ctrl(BTERR_NOTCONNECTED);
    if (aud_a2dp.a2dp_cid != 0)
        a2dp_source_disconnect(aud_a2dp.a2dp_cid);
    if (aud_ep != NULL) {
        a2dp_source_finalize_stream_endpoint(aud_ep);
        aud_ep = NULL;
    }
    aud_a2dp.local_seid = 0;
}

/* ---------------------------------------------------------------------- */
/* Validation of a remote SET_CONFIGURATION                                 */
/* ---------------------------------------------------------------------- */

uint8_t aud_a2dp_validate_config(const avdtp_stream_endpoint_t *ep, const uint8_t *ev, uint16_t size)
{
    uint16_t rate;

    UNUSED(ep);
    UNUSED(size);
    if (ev[2] != A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION)
        return AVDTP_ERROR_CODE_UNSUPPORTED_CONFIGURATION;
    rate = a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(ev);
    if (rate != 44100 && rate != 48000)
        return AVDTP_ERROR_CODE_UNSUPPORTED_CONFIGURATION;
    if (a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(ev) < AUD_BP_MIN_CAPS)
        return AVDTP_ERROR_CODE_UNSUPPORTED_CONFIGURATION;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Open / start / suspend                                                   */
/* ---------------------------------------------------------------------- */

static void aud_a2dp_arm_open_timer(UBYTE flags)
{
    if (!(flags & BTSOF_WAIT))
        aud_a2dp_timer_start(&aud_a2dp.open_timer, AUD_A2DP_CONNECT_MS);
}

BTErr aud_a2dp_open(struct AudStream *s, const bd_addr_t addr, UBYTE flags, ULONG pref_rate)
{
    uint8_t status;
    uint16_t cid = 0;

    if (aud_a2dp_update_caps() == 0)
        return BTERR_LIMIT;

    switch (aud_a2dp.state) {
    case A2S_IDLE:
        if (aud_a2dp.a2dp_cid != 0 && bd_addr_cmp(aud_a2dp.addr, addr) != 0)
            return BTERR_BUSY;
        if (!(flags & BTSOF_CONNECT)) {
            if (flags & BTSOF_WAIT)
                return DEV_HELD;
            return BTERR_NOTCONNECTED;
        }
        status = a2dp_source_establish_stream((uint8_t *)addr, &cid);
        if (status != ERROR_CODE_SUCCESS)
            return err_from_status(status);
        aud_a2dp.a2dp_cid = cid;
        bd_addr_copy(aud_a2dp.addr, addr);
        aud_a2dp.state = A2S_CONNECTING;
        aud_a2dp_arm_open_timer(flags);
        return DEV_HELD;

    case A2S_CONNECTING:
        if (bd_addr_cmp(aud_a2dp.addr, addr) != 0)
            return BTERR_BUSY;
        aud_a2dp_arm_open_timer(flags);
        return DEV_HELD;

    case A2S_RECONFIGURING:
        if (bd_addr_cmp(aud_a2dp.addr, addr) != 0)
            return BTERR_BUSY;
        return DEV_HELD;

    case A2S_RELEASING:
        return BTERR_BUSY;

    default:
        if (bd_addr_cmp(aud_a2dp.addr, addr) != 0)
            return BTERR_BUSY;
        if (pref_rate != 0 && pref_rate != aud_a2dp.rate &&
            (pref_rate == 44100 || pref_rate == 48000) &&
            aud_a2dp.state == A2S_CONFIGURED && !(aud_a2dp.flags & A2F_PREEMPTED)) {
            status = a2dp_source_reconfigure_stream_sampling_frequency(aud_a2dp.a2dp_cid, pref_rate);
            if (status == ERROR_CODE_SUCCESS) {
                aud_a2dp.state = A2S_RECONFIGURING;
                aud_a2dp_arm_open_timer(flags);
                return DEV_HELD;
            }
            /* the sink does not offer that rate: use the configured one */
        }
        UNUSED(s);
        /* re-opened while a start of the closed handle is still running: the
           new handle takes the stream over */
        aud_a2dp.flags &= (UBYTE)~A2F_SUSPEND_AT_START;
        aud_a2dp_sync_state(BT_OK);
        return BT_OK;
    }
}

BTErr aud_a2dp_start(struct IOBTReq *io)
{
    uint8_t status;

    if (aud_a2dp.flags & A2F_PREEMPTED)
        return BTERR_BUSY;
    if (aud_a2dp.state == A2S_STREAMING)
        return BT_OK;
    if (aud_a2dp.state == A2S_STARTING && aud_a2dp.ctrl_pending == NULL) {
        /* a start left running by a closed handle: wait for its result */
        aud_a2dp.flags &= (UBYTE)~A2F_SUSPEND_AT_START;
        aud_a2dp.ctrl_pending = io;
        aud_a2dp_timer_start(&aud_a2dp.ctrl_timer, AUD_A2DP_CTRL_MS);
        return DEV_HELD;
    }
    if (aud_a2dp.state != A2S_CONFIGURED || aud_a2dp.ctrl_pending != NULL)
        return BTERR_NOTREADY;
    status = a2dp_source_start_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid);
    if (status != ERROR_CODE_SUCCESS)
        return err_from_status(status);
    aud_a2dp.state = A2S_STARTING;
    aud_a2dp.ctrl_pending = io;
    aud_a2dp_timer_start(&aud_a2dp.ctrl_timer, AUD_A2DP_CTRL_MS);
    aud_a2dp_sync_state(BT_OK);
    return DEV_HELD;
}

BTErr aud_a2dp_suspend(struct IOBTReq *io)
{
    uint8_t status;

    if (aud_a2dp.state == A2S_CONFIGURED)
        return BT_OK;
    if (aud_a2dp.state != A2S_STREAMING || aud_a2dp.ctrl_pending != NULL)
        return BTERR_NOTREADY;
    status = a2dp_source_pause_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid);
    if (status != ERROR_CODE_SUCCESS)
        return err_from_status(status);
    aud_a2dp.state = A2S_SUSPENDING;
    aud_a2dp.ctrl_pending = io;
    aud_a2dp_timer_start(&aud_a2dp.ctrl_timer, AUD_A2DP_CTRL_MS);
    return DEV_HELD;
}

void aud_a2dp_close(void)
{
    /* Handle closed: stop pacing the queue, keep the link. A streaming link is
       suspended so the sink does not wait for data. */
    aud_a2dp_flush(BTERR_ABORTED);
    aud_a2dp_complete_ctrl(BTERR_ABORTED);
    aud_a2dp_timer_stop(&aud_a2dp.open_timer);
    aud_a2dp.flags &= (UBYTE)~A2F_RESUME_AFTER_HFP;
    if (aud_a2dp.state == A2S_STREAMING && aud_a2dp.a2dp_cid != 0) {
        if (a2dp_source_pause_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid) == ERROR_CODE_SUCCESS)
            aud_a2dp.state = A2S_SUSPENDING;
    } else if (aud_a2dp.state == A2S_STARTING && aud_a2dp.a2dp_cid != 0) {
        /* BTstack only suspends a streaming endpoint: do it at STREAM_STARTED */
        aud_a2dp.flags |= A2F_SUSPEND_AT_START;
    }
}

/* ---------------------------------------------------------------------- */
/* Radio priority                                                           */
/* ---------------------------------------------------------------------- */

/*
 * Wi-Fi, scans and the other links share the radio of the chip. A Broadcom
 * controller treats an ACL link as ordinary data until the host says that it
 * carries audio; other hosts send the same command when A2DP starts. Never
 * during connection setup: the controller does not answer it there.
 */
static const hci_cmd_t aud_bcm_acl_priority = { AUD_OP_BCM_ACL_PRIORITY, "H1" };

static void aud_a2dp_prio_run(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    if (hci_get_state() != HCI_STATE_WORKING || hci_connection_for_handle(aud_a2dp.prio_handle) == NULL)
        return;                          /* the priority ends with the link */
    if (!hci_can_send_command_packet_now()) {
        aud_a2dp_timer_start(&aud_a2dp.prio_timer, AUD_A2DP_PRIO_RETRY_MS);
        return;
    }
    hci_send_cmd(&aud_bcm_acl_priority, aud_a2dp.prio_handle, aud_a2dp.prio_want);
}

static void aud_a2dp_set_priority(uint8_t on)
{
    struct PortInfo pi;

    aud_a2dp_timer_stop(&aud_a2dp.prio_timer);
    if (aud_a2dp.acl == HCI_CON_HANDLE_INVALID)
        return;
    port_get_info(&pi);
    if (pi.manufacturer != BLUETOOTH_COMPANY_ID_BROADCOM_CORPORATION)
        return;
    aud_a2dp.prio_handle = aud_a2dp.acl;
    aud_a2dp.prio_want = on;
    aud_a2dp_prio_run(&aud_a2dp.prio_timer);
}

/* ---------------------------------------------------------------------- */
/* Writing and pacing                                                       */
/* ---------------------------------------------------------------------- */

static void aud_a2dp_request_send(uint32_t now)
{
    if (aud_a2dp.flags & A2F_SEND_REQUESTED)
        return;
    aud_a2dp.flags |= A2F_SEND_REQUESTED;
    aud_a2dp.send_req_ms = now;
    aud_a2dp.req_since_ms = now;
    a2dp_source_stream_endpoint_request_can_send_now(aud_a2dp.a2dp_cid, aud_a2dp.local_seid);
}

void aud_a2dp_write(struct IOBTReq *io)
{
    uint32_t now = btstack_run_loop_get_time_ms();
    const struct BTAudioChunk *c = (const struct BTAudioChunk *)io->iobt_Req.io_Data;

    if (aud_a2dp.queued_chunks >= AUD_A2DP_QUEUE_MAX) {
        /* drop the oldest queued chunk, newest audio wins */
        struct IOBTReq *old = aud_req_head(&aud_a2dp.writeq);

        if (old != NULL) {
            aud_a2dp.queued_samples -= (uint16_t)aud_chunk_samples(old);
            aud_a2dp.queued_chunks--;
            aud_a2dp.drops++;
            aud_a2dp.status_bits |= BTWS_DROPPED;
            aud_a2dp_pop_reply(old, BT_OK, 0);
        }
    }
    if (c->bach_Flags & BTCHF_DISCONTINUITY)
        aud_a2dp.flags |= A2F_MARKER_NEXT;
    aud_req_add_tail(&aud_a2dp.writeq, io);
    aud_a2dp.empty_ms = 0;
    aud_a2dp.queued_samples += c->bach_Samples;
    aud_a2dp.queued_chunks++;
    if (aud_a2dp.queued_chunks > AUD_A2DP_CONGEST_Q) {
        aud_a2dp.status_bits |= BTWS_CONGESTED;
        aud_a2dp.congestion++;
    }
    if (aud_a2dp.credit >= c->bach_Samples && aud_req_head(&aud_a2dp.writeq) == io)
        aud_a2dp_request_send(now);
}

static void aud_a2dp_send_now(void)
{
    struct IOBTReq *io;
    struct BTAudioChunk *c;
    uint8_t marker, status;
    uint32_t samples, now = btstack_run_loop_get_time_ms();

    aud_a2dp.flags &= (UBYTE)~A2F_SEND_REQUESTED;
    if (aud_a2dp.state != A2S_STREAMING)
        return;
    io = aud_req_head(&aud_a2dp.writeq);
    if (io == NULL)
        return;
    c = (struct BTAudioChunk *)io->iobt_Req.io_Data;
    marker = (aud_a2dp.flags & A2F_MARKER_NEXT) ? 1 : 0;
    /* Byte 7 of the chunk is the SBC payload header, the frames follow it. */
    status = a2dp_source_stream_send_media_payload_rtp(aud_a2dp.a2dp_cid, aud_a2dp.local_seid,
                                                       marker, aud_a2dp.rtp_ts,
                                                       ((uint8_t *)c) + 7, (uint16_t)(c->bach_Bytes + 1));
    if (status == BTSTACK_ACL_BUFFERS_FULL) {
        uint32_t since = aud_a2dp.req_since_ms;

        aud_a2dp.status_bits |= BTWS_CONGESTED;
        aud_a2dp_request_send(now);
        aud_a2dp.req_since_ms = since;   /* still the same chunk */
        return;
    }
    if (now - aud_a2dp.req_since_ms > aud_a2dp.wait_max_ms)
        aud_a2dp.wait_max_ms = now - aud_a2dp.req_since_ms;
    samples = c->bach_Samples;
    aud_a2dp.flags &= (UBYTE)~A2F_MARKER_NEXT;
    aud_a2dp.rtp_ts += samples;
    aud_a2dp.credit = (aud_a2dp.credit > samples) ? aud_a2dp.credit - samples : 0;
    aud_a2dp.queued_samples -= (uint16_t)samples;
    aud_a2dp.queued_chunks--;
    aud_a2dp.packets_sent++;
    aud_a2dp_pop_reply(io, BT_OK, io->iobt_Req.io_Length);

    io = aud_req_head(&aud_a2dp.writeq);
    if (io != NULL && aud_a2dp.credit >= aud_chunk_samples(io))
        aud_a2dp_request_send(now);
}

static void aud_a2dp_tick(btstack_timer_source_t *ts)
{
    uint32_t now = btstack_run_loop_get_time_ms();
    uint32_t delta = now - aud_a2dp.last_ms;
    uint32_t total, late, cap;
    struct IOBTReq *io;

    if (aud_a2dp.state != A2S_STREAMING)
        return;
    aud_a2dp.last_ms = now;
    total = delta * aud_a2dp.rate + aud_a2dp.credit_frac;
    aud_a2dp.credit += total / 1000;
    aud_a2dp.credit_frac = total % 1000;
    /* What a radio stall kept back is owed to the sink: without it every stall
       would leave the sink's buffer a little emptier, until it runs dry. */
    late = (uint32_t)AUD_A2DP_LATE_CHUNKS * aud_a2dp.frames_per_chunk * aud_samples_per_frame();
    cap = aud_a2dp.rate * AUD_A2DP_CATCHUP_MS / 1000;
    if (cap < late)
        cap = late;
    if (aud_a2dp.credit > cap)
        aud_a2dp.credit = cap;

    io = aud_req_head(&aud_a2dp.writeq);
    if (io != NULL) {
        if (!(aud_a2dp.flags & A2F_SEND_REQUESTED)) {
            if (aud_a2dp.credit >= aud_chunk_samples(io))
                aud_a2dp_request_send(now);
        } else if ((now - aud_a2dp.send_req_ms) > AUD_A2DP_CONGEST_MS) {
            aud_a2dp.status_bits |= BTWS_CONGESTED;
            aud_a2dp.congestion++;
            aud_a2dp.send_req_ms = now;
        }
    } else {
        aud_a2dp.empty_ms += delta;
        if (aud_a2dp.empty_ms * aud_a2dp.rate / 1000 >= late) {
            /* nothing to send for a while: underrun. That time is lost, not owed. */
            aud_a2dp.empty_ms = late * 1000 / aud_a2dp.rate + 1;
            if (aud_a2dp.credit > late)
                aud_a2dp.credit = late;
            if (!(aud_a2dp.flags & A2F_MARKER_NEXT)) {
                aud_a2dp.underruns++;
                aud_a2dp.status_bits |= BTWS_UNDERRUN;
                aud_a2dp.flags |= A2F_MARKER_NEXT;
            }
        }
    }
    btstack_run_loop_set_timer(ts, AUD_A2DP_TICK_MS);
    btstack_run_loop_add_timer(ts);
}

/* ---------------------------------------------------------------------- */
/* Timers                                                                   */
/* ---------------------------------------------------------------------- */

static void aud_a2dp_ctrl_timeout(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    if (aud_a2dp.state == A2S_STARTING)
        aud_a2dp.state = A2S_CONFIGURED;
    else if (aud_a2dp.state == A2S_SUSPENDING)
        aud_a2dp.state = A2S_STREAMING;
    aud_a2dp_complete_ctrl(BTERR_TIMEOUT);
    aud_a2dp_sync_state(BT_OK);
}

static void aud_a2dp_open_timeout(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    if (aud_a2dp.state != A2S_CONNECTING && aud_a2dp.state != A2S_RECONFIGURING)
        return;
    AUD_LOG(BTLOG_WARN, "A2DP open timed out");
    aud_stream_complete_open(A2DP_SLOT, BTERR_TIMEOUT);
    if (aud_a2dp.state == A2S_RECONFIGURING)
        aud_a2dp.state = A2S_CONFIGURED;
    else if (aud_a2dp.a2dp_cid != 0)
        a2dp_source_disconnect(aud_a2dp.a2dp_cid);
}

static void aud_a2dp_avrcp_timeout(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    if (aud_a2dp.a2dp_cid != 0 && aud_a2dp.avrcp_cid == 0)
        aud_avrcp_connect(aud_a2dp.addr);
}

/* ---------------------------------------------------------------------- */
/* Stream configuration                                                     */
/* ---------------------------------------------------------------------- */

static void aud_a2dp_finish_config(void)
{
    int payload;
    uint32_t flen, frames, limit;
    ULONG baud;

    payload = a2dp_max_media_payload_size(aud_a2dp.a2dp_cid, aud_a2dp.local_seid);
    aud_a2dp.max_payload = (payload > 0) ? (uint16_t)payload : 0;
    flen = aud_sbc_frame_len(aud_a2dp.channel_mode, aud_a2dp.blocks, aud_a2dp.subbands, aud_a2dp.max_bp);
    limit = aud_a2dp.max_payload > 1 ? (uint32_t)(aud_a2dp.max_payload - 1) : 0;
    if (limit > 1024)
        limit = 1024;
    frames = flen != 0 ? limit / flen : 0;
    if (frames > 15)
        frames = 15;
    if (frames < 1)
        frames = 1;
    aud_a2dp.frames_per_chunk = (uint8_t)frames;

    baud = aud_a2dp_uart_baud();
    aud_a2dp.start_bp = aud_a2dp_bitpool_cap(baud, cfg_get()->bc_AudioQuality, aud_a2dp.rate);
    if (aud_a2dp.start_bp == 0 || aud_a2dp.start_bp > aud_a2dp.max_bp)
        aud_a2dp.start_bp = aud_a2dp.max_bp;
    if (aud_a2dp.start_bp < aud_a2dp.min_bp)
        aud_a2dp.start_bp = aud_a2dp.min_bp;
    aud_a2dp.state = A2S_CONFIGURED;
    aud_suspended_once = FALSE;
    aud_a2dp.acl = core_link_handle(aud_a2dp.addr, BD_ADDR_TYPE_ACL);
}

/* The configured stream is the one a pending STREAMOPEN waits for (or for any). */
static void aud_a2dp_open_done(void)
{
    const struct IOBTReq *req = aud_streams[A2DP_SLOT].open_req;

    if (req != NULL) {
        BOOL any = (req->iobt_Addr[0] | req->iobt_Addr[1] | req->iobt_Addr[2] |
                    req->iobt_Addr[3] | req->iobt_Addr[4] | req->iobt_Addr[5]) == 0;

        if (!any && bd_addr_cmp(req->iobt_Addr, aud_a2dp.addr) != 0)
            return;                    /* another device: keep waiting */
        aud_a2dp_sync_state(BT_OK);
        aud_stream_complete_open(A2DP_SLOT, BT_OK);
        return;
    }
    aud_a2dp_sync_state(BT_OK);
}

/* ---------------------------------------------------------------------- */
/* Event handler                                                            */
/* ---------------------------------------------------------------------- */

static void aud_a2dp_lost(BTErr err, BOOL signaling_gone)
{
    aud_a2dp_timer_stop(&aud_a2dp.tick);
    aud_a2dp_timer_stop(&aud_a2dp.open_timer);
    aud_a2dp_flush(BTERR_NOTCONNECTED);
    aud_a2dp_complete_ctrl(BTERR_NOTCONNECTED);
    aud_a2dp.flags &= (UBYTE)~(A2F_SEND_REQUESTED | A2F_PREEMPTED | A2F_RESUME_AFTER_HFP |
                               A2F_SUSPEND_AT_START);
    if (aud_a2dp.acl != HCI_CON_HANDLE_INVALID)
        core_link_power_mode(&aud_profile_a2dp, aud_a2dp.acl, CORE_LPM_IDLE);
    if (aud_a2dp.prio_want)
        aud_a2dp_set_priority(0);
    aud_a2dp.state = A2S_IDLE;
    if (signaling_gone) {
        aud_a2dp.a2dp_cid = 0;
        aud_avrcp_volume_reset();
    }
    if (aud_streams[A2DP_SLOT].kind != 0) {
        if (aud_streams[A2DP_SLOT].open_req != NULL && (aud_streams[A2DP_SLOT].open_flags & BTSOF_WAIT)) {
            aud_stream_set_state(A2DP_SLOT, BTSS_CONNECTING, err);   /* keep waiting */
        } else {
            if (aud_streams[A2DP_SLOT].open_req != NULL)
                aud_stream_complete_open(A2DP_SLOT, BTERR_NOTCONNECTED);
            aud_stream_set_state(A2DP_SLOT, BTSS_LOST, err);
        }
    }
    aud_avrcp_set_status(AVRCP_PLAYBACK_STATUS_STOPPED);
}

void aud_a2dp_link_lost(void)
{
    if (aud_a2dp.a2dp_cid == 0)
        return;
    core_profile_state(&aud_profile_a2dp, aud_a2dp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_DISCONNECTED, BT_OK);
    aud_a2dp_lost(BTERR_CONNFAIL, TRUE);
    aud_a2dp.acl = HCI_CON_HANDLE_INVALID;
}

static void aud_a2dp_try_resume(void)
{
    if ((aud_a2dp.flags & A2F_RESUME_AFTER_HFP) && !(aud_a2dp.flags & A2F_PREEMPTED) &&
        aud_streams[A2DP_SLOT].kind != 0 && aud_a2dp.state == A2S_CONFIGURED) {
        aud_a2dp.flags &= (UBYTE)~A2F_RESUME_AFTER_HFP;
        if (a2dp_source_start_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid) == ERROR_CODE_SUCCESS) {
            aud_a2dp.state = A2S_STARTING;
            aud_a2dp_sync_state(BT_OK);
        }
    }
}

void aud_a2dp_packet_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    uint8_t status;
    uint16_t cid;

    UNUSED(channel);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != HCI_EVENT_A2DP_META)
        return;

    switch (hci_event_a2dp_meta_get_subevent_code(p)) {
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
        status = a2dp_subevent_signaling_connection_established_get_status(p);
        cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(p);
        a2dp_subevent_signaling_connection_established_get_bd_addr(p, aud_a2dp.addr);
        if (status != ERROR_CODE_SUCCESS) {
            AUD_LOG(BTLOG_INFO, "A2DP signaling failed, status 0x%02x", status);
            core_profile_state(&aud_profile_a2dp, aud_a2dp.addr, BD_ADDR_TYPE_ACL,
                               CORE_PSTATE_FAILED, err_from_status(status));
            aud_a2dp_lost(err_from_status(status), TRUE);
            break;
        }
        if (aud_a2dp.state == A2S_IDLE &&
            !core_profile_accept(&aud_profile_a2dp, aud_a2dp.addr, BD_ADDR_TYPE_ACL)) {
            AUD_LOG(BTLOG_INFO, "A2DP connection refused (device not trusted)");
            a2dp_source_disconnect(cid);
            break;
        }
        aud_a2dp.a2dp_cid = cid;
        aud_a2dp.acl = a2dp_subevent_signaling_connection_established_get_con_handle(p);
        if (aud_a2dp.state == A2S_IDLE)
            aud_a2dp.state = A2S_CONNECTING;
        aud_a2dp_timer_start(&aud_a2dp.avrcp_connect_timer, AUD_AVRCP_DELAY_MS);
        core_profile_state(&aud_profile_a2dp, aud_a2dp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_CONNECTED, BT_OK);
        break;

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
        aud_a2dp.remote_seid = a2dp_subevent_signaling_media_codec_sbc_configuration_get_remote_seid(p);
        aud_a2dp.rate = a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(p);
        aud_a2dp.channel_mode = (uint8_t)(a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(p) - 1);
        aud_a2dp.blocks = a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(p);
        aud_a2dp.subbands = a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(p);
        aud_a2dp.allocation = (uint8_t)(a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(p) - 1);
        aud_a2dp.min_bp = a2dp_subevent_signaling_media_codec_sbc_configuration_get_min_bitpool_value(p);
        aud_a2dp.max_bp = a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(p);
        break;

    case A2DP_SUBEVENT_SIGNALING_DELAY_REPORTING_CAPABILITY:
        aud_a2dp.delay_reporting = 1;
        break;

    case A2DP_SUBEVENT_SIGNALING_DELAY_REPORT:
        aud_a2dp.delay_reporting = 1;
        aud_a2dp.delay_100us = a2dp_subevent_signaling_delay_report_get_delay_100us(p);
        break;

    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        status = a2dp_subevent_stream_established_get_status(p);
        if (status != ERROR_CODE_SUCCESS) {
            AUD_LOG(BTLOG_INFO, "A2DP stream setup failed, status 0x%02x", status);
            aud_a2dp.state = A2S_IDLE;
            if (aud_streams[A2DP_SLOT].open_req != NULL)
                aud_stream_complete_open(A2DP_SLOT, BTERR_REJECTED);
            break;
        }
        aud_a2dp_timer_stop(&aud_a2dp.open_timer);
        aud_a2dp_finish_config();
        AUD_LOG(BTLOG_INFO, "A2DP stream: %lu Hz, bitpool %u..%u, %u frames per packet",
                (unsigned long)aud_a2dp.rate, aud_a2dp.min_bp, aud_a2dp.max_bp, aud_a2dp.frames_per_chunk);
        aud_a2dp_open_done();
        break;

    case A2DP_SUBEVENT_STREAM_RECONFIGURED:
        aud_a2dp_timer_stop(&aud_a2dp.open_timer);
        aud_a2dp_finish_config();
        aud_a2dp_open_done();
        break;

    case A2DP_SUBEVENT_STREAM_STARTED:
        if (aud_a2dp.flags & A2F_PREEMPTED) {
            /* the sink started while HFP audio owns the link: stop it again */
            if (a2dp_source_pause_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid) == ERROR_CODE_SUCCESS)
                aud_a2dp.state = A2S_SUSPENDING;
            break;
        }
        if (aud_a2dp.flags & A2F_SUSPEND_AT_START) {
            aud_a2dp.flags &= (UBYTE)~A2F_SUSPEND_AT_START;
            /* nobody has the stream open any more: do not leave it running */
            if (aud_streams[A2DP_SLOT].kind == 0 && aud_a2dp.a2dp_cid != 0 &&
                a2dp_source_pause_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid) == ERROR_CODE_SUCCESS) {
                aud_a2dp.state = A2S_SUSPENDING;
                break;
            }
        }
        aud_a2dp.state = A2S_STREAMING;
        aud_a2dp.flags &= (UBYTE)~(A2F_REMOTE_SUSPENDED | A2F_SEND_REQUESTED);
        aud_a2dp.flags |= A2F_MARKER_NEXT;
        aud_a2dp.last_ms = btstack_run_loop_get_time_ms();
        aud_a2dp.credit = (uint32_t)aud_a2dp.frames_per_chunk * aud_samples_per_frame();
        aud_a2dp.credit_frac = 0;
        aud_a2dp.empty_ms = 0;
        aud_a2dp.wait_max_ms = 0;
        aud_a2dp.rtp_ts = 0;
        aud_a2dp.queued_samples = 0;
        aud_a2dp.queued_chunks = 0;
        aud_a2dp.status_bits = 0;
        aud_a2dp_timer_start(&aud_a2dp.tick, AUD_A2DP_TICK_MS);
        if (aud_a2dp.acl != HCI_CON_HANDLE_INVALID)
            core_link_power_mode(&aud_profile_a2dp, aud_a2dp.acl, CORE_LPM_ACTIVE);
        aud_a2dp_set_priority(1);
        aud_avrcp_set_status(AVRCP_PLAYBACK_STATUS_PLAYING);
        aud_a2dp_complete_ctrl(BT_OK);
        aud_a2dp_sync_state(BT_OK);
        break;

    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        aud_a2dp_timer_stop(&aud_a2dp.tick);
        aud_a2dp_flush(BTERR_NOTREADY);
        if (aud_a2dp.state != A2S_SUSPENDING)
            aud_a2dp.flags |= A2F_REMOTE_SUSPENDED;
        aud_a2dp.state = A2S_CONFIGURED;
        aud_a2dp.flags &= (UBYTE)~A2F_SEND_REQUESTED;
        aud_suspended_once = TRUE;
        if (aud_a2dp.acl != HCI_CON_HANDLE_INVALID)
            core_link_power_mode(&aud_profile_a2dp, aud_a2dp.acl, CORE_LPM_IDLE);
        aud_a2dp_set_priority(0);
        aud_avrcp_set_status(AVRCP_PLAYBACK_STATUS_PAUSED);
        aud_a2dp_complete_ctrl(BT_OK);
        aud_a2dp_sync_state(BT_OK);
        aud_a2dp_try_resume();
        break;

    case A2DP_SUBEVENT_STREAM_STOPPED:
    case A2DP_SUBEVENT_STREAM_RELEASED:
        aud_a2dp_timer_stop(&aud_a2dp.tick);
        if (aud_a2dp.state != A2S_IDLE) {
            aud_a2dp_lost(BTERR_NOTCONNECTED, FALSE);
        }
        break;

    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        if (aud_a2dp.a2dp_cid != 0) {
            core_profile_state(&aud_profile_a2dp, aud_a2dp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_DISCONNECTED, BT_OK);
            aud_a2dp_lost(BTERR_NOTCONNECTED, TRUE);
        }
        break;

    case A2DP_SUBEVENT_COMMAND_REJECTED:
        if (aud_a2dp.state == A2S_STARTING) {
            aud_a2dp.state = A2S_CONFIGURED;
            aud_a2dp.flags &= (UBYTE)~A2F_SUSPEND_AT_START;
        }
        else if (aud_a2dp.state == A2S_SUSPENDING)
            aud_a2dp.state = A2S_STREAMING;
        else if (aud_a2dp.state == A2S_RECONFIGURING) {
            aud_a2dp.state = A2S_CONFIGURED;
            aud_stream_complete_open(A2DP_SLOT, BT_OK);
        }
        aud_a2dp_complete_ctrl(BTERR_REJECTED);
        aud_a2dp_sync_state(BT_OK);
        break;

    case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
        aud_a2dp_send_now();
        break;

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Misc                                                                     */
/* ---------------------------------------------------------------------- */

void aud_a2dp_abort(struct IOBTReq *io)
{
    struct MinNode *n;

    if (aud_a2dp.ctrl_pending == io) {
        aud_a2dp.ctrl_pending = NULL;
        aud_a2dp_timer_stop(&aud_a2dp.ctrl_timer);
        dev_reply(io, BTERR_ABORTED);
        return;
    }
    for (n = aud_a2dp.writeq.mlh_Head; n->mln_Succ != NULL; n = n->mln_Succ) {
        if (AUD_NODE_REQ(n) == io) {
            aud_a2dp.queued_samples -= (uint16_t)aud_chunk_samples(io);
            aud_a2dp.queued_chunks--;
            aud_req_remove(io);
            io->iobt_Req.io_Actual = 0;
            dev_reply(io, BTERR_ABORTED);
            return;
        }
    }
}

void aud_a2dp_set_volume(UBYTE v)
{
    if (v > 127)
        v = 127;
    if (aud_a2dp.a2dp_cid == 0)
        return;                          /* no sink: the next one keeps its own volume */
    aud_a2dp.volume = v;
    aud_a2dp.volume_want = v;
    aud_avrcp_volume_send();
}

void aud_a2dp_preempt(BOOL on)
{
    if (on) {
        if (aud_a2dp.a2dp_cid == 0)
            return;
        aud_a2dp.flags |= A2F_PREEMPTED;
        if (aud_a2dp.state == A2S_STREAMING) {
            aud_a2dp.flags |= A2F_RESUME_AFTER_HFP;
            if (a2dp_source_pause_stream(aud_a2dp.a2dp_cid, aud_a2dp.local_seid) == ERROR_CODE_SUCCESS)
                aud_a2dp.state = A2S_SUSPENDING;
        } else if (aud_a2dp.state == A2S_STARTING) {
            aud_a2dp.flags |= A2F_RESUME_AFTER_HFP;
        }
        aud_a2dp_sync_state(BT_OK);
    } else {
        aud_a2dp.flags &= (UBYTE)~A2F_PREEMPTED;
        aud_a2dp_sync_state(BT_OK);
        aud_a2dp_try_resume();
    }
}

void aud_a2dp_log_stats(void)
{
    AUD_LOG(BTLOG_INFO, "device: %lu packets, %lu underruns, %lu drops, %lu congested, longest wait %lu ms",
            (unsigned long)aud_a2dp.packets_sent, (unsigned long)aud_a2dp.underruns,
            (unsigned long)aud_a2dp.drops, (unsigned long)aud_a2dp.congestion,
            (unsigned long)aud_a2dp.wait_max_ms);
    aud_a2dp.wait_max_ms = 0;
}

void aud_a2dp_fill_info(struct AudInfo *out)
{
    out->codec = (aud_a2dp.a2dp_cid != 0 && aud_a2dp.rate != 0) ? BTCODEC_SBC : BTCODEC_NONE;
    out->bitpool_max = aud_a2dp.max_bp;
    out->sample_rate = aud_a2dp.rate;
    out->packets_sent = aud_a2dp.packets_sent;
    out->underruns = aud_a2dp.underruns;
    out->drops = aud_a2dp.drops;
    out->congestion = aud_a2dp.congestion;
    out->delay_100us = aud_a2dp.delay_100us;
    out->volume = aud_a2dp.volume;
    out->abs_volume = aud_a2dp.abs_volume_supported;
}
