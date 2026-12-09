/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * HFP audio gateway: service level connection, audio (SCO/eSCO) connection,
 * speaker/microphone gain, battery and action events, and the byte pipes
 * between STREAMWRITE/STREAMREAD and the SCO packets. The device never
 * encodes or decodes: CVSD and mSBC frames cross it unchanged (the codec
 * work is done by boingtooth.audio).
 */

#include <proto/exec.h>

#include "audio/aud_internal.h"
#include "device/cfg.h"

#include "btstack_event.h"
#include "btstack_util.h"
#include "common/libc_min.h"

#define HFP_SLOT          AUD_SLOT_HFP
#define HFP_A2DP_POLL_MS  50
#define HFP_GAIN_MAX      15

static void aud_hfp_timeout(btstack_timer_source_t *ts);

/* ---------------------------------------------------------------------- */
/* Byte rings (size is a power of two, one slot stays empty)                */
/* ---------------------------------------------------------------------- */

static uint16_t ring_used(uint16_t rd, uint16_t wr, uint16_t size)
{
    return (uint16_t)((wr - rd) & (size - 1));
}

static uint16_t ring_free(uint16_t rd, uint16_t wr, uint16_t size)
{
    return (uint16_t)(size - 1 - ring_used(rd, wr, size));
}

static void ring_put(UBYTE *buf, uint16_t size, uint16_t *wr, const UBYTE *src, uint16_t n)
{
    uint16_t w = *wr;

    while (n--) {
        buf[w] = *src++;
        w = (uint16_t)((w + 1) & (size - 1));
    }
    *wr = w;
}

static void ring_peek(const UBYTE *buf, uint16_t size, uint16_t rd, UBYTE *dst, uint16_t n)
{
    while (n--) {
        *dst++ = buf[rd];
        rd = (uint16_t)((rd + 1) & (size - 1));
    }
}

static void ring_get(const UBYTE *buf, uint16_t size, uint16_t *rd, UBYTE *dst, uint16_t n)
{
    ring_peek(buf, size, *rd, dst, n);
    *rd = (uint16_t)((*rd + n) & (size - 1));
}

/* ---------------------------------------------------------------------- */
/* Helpers                                                                  */
/* ---------------------------------------------------------------------- */

static void aud_hfp_list_init(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

static BOOL aud_addr_zero(const UBYTE a[6])
{
    return (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]) == 0;
}

/* A pending STREAMOPEN accepts the device if it asked for it or for any. */
static BOOL aud_hfp_open_wants(const bd_addr_t addr)
{
    const struct IOBTReq *req = aud_streams[HFP_SLOT].open_req;

    if (req == NULL)
        return FALSE;
    return aud_addr_zero(req->iobt_Addr) || bd_addr_cmp(req->iobt_Addr, addr) == 0;
}

static BOOL aud_hfp_slc_alive(void)
{
    return aud_hfp.state >= HFS_SLC_UP && aud_hfp.state != HFS_SLC_RELEASING;
}

static BOOL aud_hfp_audio_on(void)
{
    return aud_hfp.sco != HCI_CON_HANDLE_INVALID;
}

static void aud_hfp_timer_stop(void)
{
    btstack_run_loop_remove_timer(&aud_hfp.timer);
}

static void aud_hfp_timer_start(uint32_t ms)
{
    btstack_run_loop_remove_timer(&aud_hfp.timer);
    btstack_run_loop_set_timer(&aud_hfp.timer, ms);
    btstack_run_loop_add_timer(&aud_hfp.timer);
}

static void aud_hfp_sync_state(BTErr reason)
{
    UBYTE st;

    if (aud_streams[HFP_SLOT].kind == 0)
        return;
    switch (aud_hfp.state) {
    case HFS_SLC_UP:
        st = BTSS_OPEN;
        break;
    case HFS_AUDIO_ON:
        st = BTSS_STREAMING;
        break;
    case HFS_SLC_RELEASING:
        st = BTSS_LOST;
        break;
    case HFS_IDLE:
        st = (aud_streams[HFP_SLOT].open_req != NULL) ? BTSS_CONNECTING : BTSS_LOST;
        break;
    default:
        st = BTSS_CONNECTING;
        break;
    }
    aud_stream_set_state(HFP_SLOT, st, reason);
}

static BOOL aud_hfp_same_device_as_a2dp(void)
{
    return aud_a2dp.a2dp_cid != 0 && bd_addr_cmp(aud_a2dp.addr, aud_hfp.addr) == 0;
}

/* SCO is up or down: the UART must not be starved (port_set_realtime nests,
   so it is called exactly once per transition). */
static void aud_hfp_sco_down(void)
{
    if (!aud_hfp_audio_on())
        return;
    aud_hfp.sco = HCI_CON_HANDLE_INVALID;
    port_set_realtime(FALSE);
    if (aud_hfp.acl != HCI_CON_HANDLE_INVALID)
        core_link_power_mode(&aud_profile_hfp, aud_hfp.acl, CORE_LPM_IDLE);
}

static void aud_hfp_flush_pipes(BTErr err)
{
    struct IOBTReq *io;

    while ((io = aud_req_rem_head(&aud_hfp.readq)) != NULL) {
        io->iobt_Req.io_Actual = 0;
        dev_reply(io, err);
    }
    while ((io = aud_req_rem_head(&aud_hfp.writeq)) != NULL)
        dev_reply(io, err);       /* io_Actual: bytes that were taken */
    aud_hfp.tx_rd = aud_hfp.tx_wr = 0;
    aud_hfp.rx_rd = aud_hfp.rx_wr = 0;
    aud_hfp.flags &= (UBYTE)~HFF_TX_WAIT;
}

/* ---------------------------------------------------------------------- */
/* Init / codecs                                                            */
/* ---------------------------------------------------------------------- */

void aud_hfp_init_state(void)
{
    memset(&aud_hfp, 0, sizeof(aud_hfp));
    aud_hfp_list_init(&aud_hfp.readq);
    aud_hfp_list_init(&aud_hfp.writeq);
    aud_hfp.acl = HCI_CON_HANDLE_INVALID;
    aud_hfp.sco = HCI_CON_HANDLE_INVALID;
    aud_hfp.spk_gain = 8;
    aud_hfp.mic_gain = 8;
    aud_hfp.codec = BTCODEC_CVSD;
    btstack_run_loop_set_timer_handler(&aud_hfp.timer, aud_hfp_timeout);
}

void aud_hfp_update_codecs(void)
{
    uint8_t codecs[2];
    uint8_t n = 0;

    codecs[n++] = HFP_CODEC_CVSD;
    if (cfg_get()->bc_Wideband && !(aud_hfp.flags & HFF_FORCE_CVSD) &&
        hci_extended_sco_link_supported())
        codecs[n++] = HFP_CODEC_MSBC;
    hfp_ag_init_codecs(n, codecs);
}

void aud_hfp_shutdown(void)
{
    aud_hfp_timer_stop();
    aud_hfp_flush_pipes(BTERR_NOTCONNECTED);
    if (aud_hfp.acl != HCI_CON_HANDLE_INVALID) {
        if (aud_hfp_audio_on())
            hfp_ag_release_audio_connection(aud_hfp.acl);
        if (aud_hfp_slc_alive())
            hfp_ag_release_service_level_connection(aud_hfp.acl);
    }
    aud_hfp_sco_down();
}

/* ---------------------------------------------------------------------- */
/* Audio connection                                                         */
/* ---------------------------------------------------------------------- */

static BOOL aud_hfp_a2dp_busy(void)
{
    return aud_a2dp.state == A2S_STREAMING || aud_a2dp.state == A2S_STARTING ||
           aud_a2dp.state == A2S_SUSPENDING;
}

static void aud_hfp_establish_audio(void)
{
    uint8_t status;

    aud_hfp.state = HFS_AUDIO_CONNECTING;
    status = hfp_ag_establish_audio_connection(aud_hfp.acl);
    if (status != ERROR_CODE_SUCCESS) {
        AUD_LOG(BTLOG_WARN, "HFP audio request failed, status 0x%02x", status);
        aud_hfp.state = HFS_SLC_UP;
        if (aud_streams[HFP_SLOT].open_req != NULL)
            aud_stream_complete_open(HFP_SLOT, err_from_status(status));
        aud_a2dp_preempt(FALSE);
    }
    aud_hfp_sync_state(BT_OK);
}

/* HFP audio takes the link: A2DP on the same device is suspended first. */
static void aud_hfp_begin_audio(void)
{
    if (aud_hfp_same_device_as_a2dp()) {
        aud_a2dp_preempt(TRUE);
        if (aud_hfp_a2dp_busy()) {
            aud_hfp.state = HFS_WAIT_A2DP_SUSPEND;
            aud_hfp.established_ms = btstack_run_loop_get_time_ms();
            aud_hfp_timer_start(HFP_A2DP_POLL_MS);
            aud_hfp_sync_state(BT_OK);
            return;
        }
    }
    aud_hfp_establish_audio();
}

static void aud_hfp_reset(BTErr err, BOOL keep_wait)
{
    aud_hfp_timer_stop();
    aud_hfp_sco_down();
    aud_hfp_flush_pipes(BTERR_NOTCONNECTED);
    aud_hfp.state = HFS_IDLE;
    aud_hfp.acl = HCI_CON_HANDLE_INVALID;
    aud_hfp.flags = 0;
    aud_hfp.codec = BTCODEC_CVSD;
    aud_hfp_update_codecs();
    aud_a2dp_preempt(FALSE);
    if (aud_streams[HFP_SLOT].kind != 0) {
        struct IOBTReq *req = aud_streams[HFP_SLOT].open_req;

        if (req != NULL && !(aud_streams[HFP_SLOT].open_flags & BTSOF_WAIT)) {
            aud_stream_complete_open(HFP_SLOT, (err != BT_OK) ? err : BTERR_NOTCONNECTED);
        } else if (req != NULL && keep_wait) {
            aud_hfp_sync_state(BT_OK);       /* back to CONNECTING, keep waiting */
        } else {
            aud_stream_set_state(HFP_SLOT, BTSS_LOST, err);
        }
    }
}

static void aud_hfp_timeout(btstack_timer_source_t *ts)
{
    UNUSED(ts);
    switch (aud_hfp.state) {
    case HFS_WAIT_A2DP_SUSPEND:
        if (!aud_hfp_a2dp_busy() ||
            (btstack_run_loop_get_time_ms() - aud_hfp.established_ms) >= AUD_HFP_A2DP_WAIT_MS) {
            if (aud_streams[HFP_SLOT].open_req != NULL)
                aud_hfp_timer_start(AUD_HFP_OPEN_MS);
            aud_hfp_establish_audio();
        } else {
            aud_hfp_timer_start(HFP_A2DP_POLL_MS);
        }
        break;

    case HFS_AUDIO_ON:
        if (aud_streams[HFP_SLOT].kind == 0) {
            aud_hfp.state = HFS_AUDIO_RELEASING;
            hfp_ag_release_audio_connection(aud_hfp.acl);
        }
        break;

    default:
        if (aud_streams[HFP_SLOT].open_req == NULL)
            break;
        AUD_LOG(BTLOG_WARN, "HFP open timed out (state %u)", aud_hfp.state);
        if (aud_hfp.state == HFS_SLC_CONNECTING) {
            aud_hfp.state = HFS_IDLE;
            aud_stream_complete_open(HFP_SLOT, BTERR_TIMEOUT);
        } else {
            if (aud_hfp.state == HFS_AUDIO_CONNECTING && aud_hfp.acl != HCI_CON_HANDLE_INVALID)
                hfp_ag_release_audio_connection(aud_hfp.acl);
            aud_hfp.state = aud_hfp_slc_alive() || aud_hfp.acl != HCI_CON_HANDLE_INVALID ? HFS_SLC_UP : HFS_IDLE;
            aud_a2dp_preempt(FALSE);
            aud_stream_complete_open(HFP_SLOT, BTERR_TIMEOUT);
        }
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Open / close                                                             */
/* ---------------------------------------------------------------------- */

BTErr aud_hfp_open(struct AudStream *s, const bd_addr_t addr, UBYTE flags)
{
    uint8_t status;

    UNUSED(s);
    if (aud_hfp.state == HFS_IDLE) {
        if (aud_addr_zero(addr)) {
            if (flags & BTSOF_WAIT)
                return DEV_HELD;
            return BTERR_NOTFOUND;
        }
        if (!(flags & BTSOF_CONNECT)) {
            if (flags & BTSOF_WAIT)
                return DEV_HELD;
            return BTERR_NOTCONNECTED;
        }
        status = hfp_ag_establish_service_level_connection((uint8_t *)addr);
        if (status != ERROR_CODE_SUCCESS)
            return err_from_status(status);
        bd_addr_copy(aud_hfp.addr, addr);
        aud_hfp.state = HFS_SLC_CONNECTING;
        if (!(flags & BTSOF_WAIT))
            aud_hfp_timer_start(AUD_HFP_OPEN_MS);
        return DEV_HELD;
    }
    if (!aud_addr_zero(addr) && bd_addr_cmp(aud_hfp.addr, addr) != 0)
        return BTERR_BUSY;

    aud_hfp.flags &= (UBYTE)~(HFF_RETRIED | HFF_VR_FALLBACK_TRIED);
    switch (aud_hfp.state) {
    case HFS_SLC_CONNECTING:
        if (!(flags & BTSOF_WAIT))
            aud_hfp_timer_start(AUD_HFP_OPEN_MS);
        return DEV_HELD;

    case HFS_SLC_UP:
        aud_hfp_timer_start(AUD_HFP_OPEN_MS);
        aud_hfp_begin_audio();
        return DEV_HELD;

    case HFS_AUDIO_ON:
        /* the headset started it (voice recognition): the caller takes it over */
        aud_hfp.flags &= (UBYTE)~HFF_VR_HEADSET;
        aud_hfp_timer_stop();
        return BT_OK;

    case HFS_SLC_RELEASING:
        return BTERR_BUSY;

    default:    /* WAIT_A2DP_SUSPEND, AUDIO_CONNECTING, AUDIO_RELEASING */
        aud_hfp.flags &= (UBYTE)~HFF_VR_HEADSET;
        aud_hfp_timer_start(AUD_HFP_OPEN_MS);
        return DEV_HELD;
    }
}

void aud_hfp_close(void)
{
    /* The handle is closed: audio ends, the service level connection stays. */
    aud_hfp.flags &= (UBYTE)~(HFF_FORCE_CVSD | HFF_VR_HEADSET | HFF_VR_FALLBACK_TRIED | HFF_RETRIED);
    aud_hfp_timer_stop();
    aud_hfp_update_codecs();
    aud_hfp_flush_pipes(BTERR_ABORTED);
    switch (aud_hfp.state) {
    case HFS_AUDIO_ON:
    case HFS_AUDIO_CONNECTING:
        aud_hfp.state = HFS_AUDIO_RELEASING;
        hfp_ag_release_audio_connection(aud_hfp.acl);
        break;
    case HFS_WAIT_A2DP_SUSPEND:
        aud_hfp.state = HFS_SLC_UP;
        aud_a2dp_preempt(FALSE);
        break;
    default:
        break;
    }
}

void aud_hfp_force_cvsd(void)
{
    aud_hfp.flags |= HFF_FORCE_CVSD;
    aud_hfp_update_codecs();
    if (aud_hfp.state == HFS_AUDIO_ON && aud_hfp.acl != HCI_CON_HANDLE_INVALID) {
        aud_hfp.state = HFS_AUDIO_RELEASING;
        hfp_ag_release_audio_connection(aud_hfp.acl);
        aud_hfp_sync_state(BT_OK);
    }
}

/* ---------------------------------------------------------------------- */
/* Gains                                                                    */
/* ---------------------------------------------------------------------- */

void aud_hfp_set_gain(UBYTE spk, UBYTE mic)
{
    if (spk > HFP_GAIN_MAX)
        spk = HFP_GAIN_MAX;
    if (mic > HFP_GAIN_MAX)
        mic = HFP_GAIN_MAX;
    if (aud_hfp.acl != HCI_CON_HANDLE_INVALID && aud_hfp_slc_alive()) {
        if (spk != aud_hfp.spk_gain)
            hfp_ag_set_speaker_gain(aud_hfp.acl, spk);
        if (mic != aud_hfp.mic_gain)
            hfp_ag_set_microphone_gain(aud_hfp.acl, mic);
    }
    aud_hfp.spk_gain = spk;
    aud_hfp.mic_gain = mic;
}

/* ---------------------------------------------------------------------- */
/* Write / read pipes                                                       */
/* ---------------------------------------------------------------------- */

static void aud_hfp_try_tx(void)
{
    if (!aud_hfp_audio_on() || (aud_hfp.flags & HFF_TX_WAIT) || aud_hfp.sco_payload == 0)
        return;
    if (ring_used(aud_hfp.tx_rd, aud_hfp.tx_wr, AUD_HFP_TX_RING) < aud_hfp.sco_payload)
        return;
    aud_hfp.flags |= HFF_TX_WAIT;
    hci_request_sco_can_send_now_event_for_con_handle(aud_hfp.sco);
}

/* Moves bytes of held writes into the TX ring; replies the finished ones. */
static void aud_hfp_drain_writes(void)
{
    struct IOBTReq *io;

    while ((io = aud_req_head(&aud_hfp.writeq)) != NULL) {
        ULONG left = io->iobt_Req.io_Length - io->iobt_Req.io_Actual;
        uint16_t room = ring_free(aud_hfp.tx_rd, aud_hfp.tx_wr, AUD_HFP_TX_RING);
        uint16_t n = (left < room) ? (uint16_t)left : room;

        if (n != 0) {
            ring_put(aud_hfp.tx, AUD_HFP_TX_RING, &aud_hfp.tx_wr,
                     (const UBYTE *)io->iobt_Req.io_Data + io->iobt_Req.io_Actual, n);
            io->iobt_Req.io_Actual += n;
        }
        if (io->iobt_Req.io_Actual < io->iobt_Req.io_Length)
            break;
        aud_req_remove(io);
        dev_reply(io, BT_OK);
    }
}

void aud_hfp_write(struct IOBTReq *io)
{
    if (!aud_hfp_audio_on()) {
        io->iobt_Req.io_Actual = 0;
        dev_reply(io, (aud_hfp.state == HFS_AUDIO_CONNECTING || aud_hfp.state == HFS_WAIT_A2DP_SUSPEND)
                      ? BTERR_NOTREADY : BTERR_NOTCONNECTED);
        return;
    }
    io->iobt_Req.io_Actual = 0;
    aud_req_add_tail(&aud_hfp.writeq, io);
    aud_hfp_drain_writes();
    aud_hfp_try_tx();
}

void aud_hfp_send_sco(hci_con_handle_t sco)
{
    uint8_t *p;
    uint16_t len = aud_hfp.sco_payload;

    aud_hfp.flags &= (UBYTE)~HFF_TX_WAIT;
    if (!aud_hfp_audio_on() || sco != aud_hfp.sco || len == 0)
        return;
    if (ring_used(aud_hfp.tx_rd, aud_hfp.tx_wr, AUD_HFP_TX_RING) < len)
        return;
    hci_reserve_packet_buffer();
    p = hci_get_outgoing_packet_buffer();
    ring_get(aud_hfp.tx, AUD_HFP_TX_RING, &aud_hfp.tx_rd, p + 3, len);
    little_endian_store_16(p, 0, sco);
    p[2] = (uint8_t)len;
    hci_send_sco_packet_buffer(len + 3);
    aud_hfp.sco_tx++;
    aud_hfp_drain_writes();
    aud_hfp_try_tx();
}

/* Copies whole records into the request's buffer.
   0 = nothing to give, 1 = filled (*got bytes), 2 = first record too big. */
static int aud_hfp_fill_read(struct IOBTReq *io, ULONG *got)
{
    UBYTE *dst = (UBYTE *)io->iobt_Req.io_Data;
    ULONG cap = io->iobt_Req.io_Length, done = 0;
    UBYTE hdr[2];

    while (ring_used(aud_hfp.rx_rd, aud_hfp.rx_wr, AUD_HFP_RX_RING) >= BTSCOREC_HDRSIZE) {
        uint16_t rec;

        ring_peek(aud_hfp.rx, AUD_HFP_RX_RING, aud_hfp.rx_rd, hdr, 2);
        rec = (uint16_t)(BTSCOREC_HDRSIZE + hdr[1]);
        if (done + rec > cap)
            break;
        ring_get(aud_hfp.rx, AUD_HFP_RX_RING, &aud_hfp.rx_rd, dst + done, rec);
        done += rec;
    }
    *got = done;
    if (done != 0)
        return 1;
    if (ring_used(aud_hfp.rx_rd, aud_hfp.rx_wr, AUD_HFP_RX_RING) >= BTSCOREC_HDRSIZE)
        return 2;
    return 0;
}

static void aud_hfp_serve_reads(void)
{
    struct IOBTReq *io;

    while ((io = aud_req_head(&aud_hfp.readq)) != NULL) {
        ULONG got = 0;
        int r = aud_hfp_fill_read(io, &got);

        if (r == 0)
            break;
        aud_req_remove(io);
        io->iobt_Req.io_Actual = (r == 1) ? got : 0;
        dev_reply(io, (r == 1) ? BT_OK : BTERR_BADLENGTH);
    }
}

void aud_hfp_read(struct IOBTReq *io)
{
    if (!aud_hfp_audio_on()) {
        io->iobt_Req.io_Actual = 0;
        dev_reply(io, (aud_hfp.state == HFS_AUDIO_CONNECTING || aud_hfp.state == HFS_WAIT_A2DP_SUSPEND)
                      ? BTERR_NOTREADY : BTERR_NOTCONNECTED);
        return;
    }
    aud_req_add_tail(&aud_hfp.readq, io);
    aud_hfp_serve_reads();
}

void aud_hfp_abort(struct IOBTReq *io)
{
    struct MinNode *n;
    struct MinList *lists[2];
    int i;

    lists[0] = &aud_hfp.readq;
    lists[1] = &aud_hfp.writeq;
    for (i = 0; i < 2; i++) {
        for (n = lists[i]->mlh_Head; n->mln_Succ != NULL; n = n->mln_Succ) {
            if (AUD_NODE_REQ(n) == io) {
                aud_req_remove(io);
                if (i == 0)
                    io->iobt_Req.io_Actual = 0;
                dev_reply(io, BTERR_ABORTED);
                return;
            }
        }
    }
}

/* ---------------------------------------------------------------------- */
/* SCO packets                                                              */
/* ---------------------------------------------------------------------- */

static void aud_hfp_rx_packet(const uint8_t *pkt, uint16_t n)
{
    uint8_t status, len;
    uint16_t need;
    UBYTE hdr[2];

    if (!aud_hfp_audio_on() || n < 3)
        return;
    if ((little_endian_read_16(pkt, 0) & 0x0FFF) != aud_hfp.sco)
        return;
    len = pkt[2];
    if ((uint16_t)len + 3 > n)
        len = (uint8_t)(n - 3);
    status = (uint8_t)((pkt[1] >> 4) & 3);
    aud_hfp.sco_rx++;
    if (status != 0)
        aud_hfp.sco_rx_bad++;
    need = (uint16_t)(BTSCOREC_HDRSIZE + len);
    if (ring_free(aud_hfp.rx_rd, aud_hfp.rx_wr, AUD_HFP_RX_RING) < need) {
        aud_hfp.overruns++;
    } else {
        hdr[0] = status;
        hdr[1] = len;
        ring_put(aud_hfp.rx, AUD_HFP_RX_RING, &aud_hfp.rx_wr, hdr, 2);
        ring_put(aud_hfp.rx, AUD_HFP_RX_RING, &aud_hfp.rx_wr, pkt + 3, len);
        aud_hfp_serve_reads();
    }
    /* every received packet is a tick of the SCO clock: use it to send */
    aud_hfp_try_tx();
}

void aud_hfp_sco_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    UNUSED(channel);
    if (type == HCI_SCO_DATA_PACKET) {
        aud_hfp_rx_packet(p, size);
    } else if (type == HCI_EVENT_PACKET && hci_event_packet_get_type(p) == HCI_EVENT_SCO_CAN_SEND_NOW) {
        aud_hfp_send_sco((hci_con_handle_t)little_endian_read_16(p, 2));
    }
}

/* ---------------------------------------------------------------------- */
/* HFP events                                                               */
/* ---------------------------------------------------------------------- */

static void aud_hfp_slc_established(const uint8_t *p)
{
    uint8_t status = hfp_subevent_service_level_connection_established_get_status(p);
    bd_addr_t addr;
    BOOL incoming = (aud_hfp.state == HFS_IDLE);

    hfp_subevent_service_level_connection_established_get_bd_addr(p, addr);
    if (status != ERROR_CODE_SUCCESS) {
        AUD_LOG(BTLOG_INFO, "HFP service level connection failed, status 0x%02x", status);
        if (!incoming)
            core_profile_state(&aud_profile_hfp, aud_hfp.addr, BD_ADDR_TYPE_ACL,
                               CORE_PSTATE_FAILED, err_from_status(status));
        aud_hfp_timer_stop();
        aud_hfp.state = HFS_IDLE;
        aud_hfp.acl = HCI_CON_HANDLE_INVALID;
        if (aud_streams[HFP_SLOT].open_req != NULL && aud_hfp_open_wants(addr))
            aud_stream_complete_open(HFP_SLOT, err_from_status(status));
        return;
    }
    aud_hfp.acl = hfp_subevent_service_level_connection_established_get_acl_handle(p);
    if (incoming) {
        if (!core_profile_accept(&aud_profile_hfp, addr, BD_ADDR_TYPE_ACL)) {
            AUD_LOG(BTLOG_INFO, "HFP connection refused (device not trusted)");
            bd_addr_copy(aud_hfp.addr, addr);
            aud_hfp.state = HFS_SLC_RELEASING;
            hfp_ag_release_service_level_connection(aud_hfp.acl);
            return;
        }
        bd_addr_copy(aud_hfp.addr, addr);
    }
    aud_hfp.state = HFS_SLC_UP;
    hfp_ag_set_speaker_gain(aud_hfp.acl, aud_hfp.spk_gain);
    hfp_ag_set_microphone_gain(aud_hfp.acl, aud_hfp.mic_gain);
    core_profile_state(&aud_profile_hfp, aud_hfp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_CONNECTED, BT_OK);
    if (aud_streams[HFP_SLOT].open_req != NULL && aud_hfp_open_wants(addr)) {
        aud_hfp_timer_start(AUD_HFP_OPEN_MS);
        aud_hfp_begin_audio();
    } else {
        aud_hfp_sync_state(BT_OK);
    }
}

static void aud_hfp_audio_established(const uint8_t *p)
{
    uint8_t status = hfp_subevent_audio_connection_established_get_status(p);
    hci_con_handle_t sco;

    if (status != ERROR_CODE_SUCCESS) {
        BOOL wide = cfg_get()->bc_Wideband && !(aud_hfp.flags & HFF_FORCE_CVSD);

        AUD_LOG(BTLOG_INFO, "HFP audio connection failed, status 0x%02x", status);
        if (aud_hfp.state != HFS_AUDIO_CONNECTING)
            return;
        if (!(aud_hfp.flags & HFF_RETRIED) && aud_streams[HFP_SLOT].kind != 0) {
            aud_hfp.flags |= HFF_RETRIED;
            if (wide) {
                aud_hfp.flags |= HFF_FORCE_CVSD;      /* mSBC did not work: narrow band */
                aud_hfp_update_codecs();
            }
            aud_hfp_establish_audio();
            return;
        }
        aud_hfp.state = HFS_SLC_UP;
        aud_hfp_timer_stop();
        aud_a2dp_preempt(FALSE);
        if (aud_streams[HFP_SLOT].open_req != NULL)
            aud_stream_complete_open(HFP_SLOT, BTERR_CONNFAIL);
        aud_hfp_sync_state(BT_OK);
        return;
    }

    sco = hfp_subevent_audio_connection_established_get_sco_handle(p);
    aud_hfp.codec = (hfp_subevent_audio_connection_established_get_negotiated_codec(p) == HFP_CODEC_MSBC)
                    ? BTCODEC_MSBC : BTCODEC_CVSD;
    {
        uint16_t plen = hci_get_sco_packet_length_for_connection(sco);

        aud_hfp.sco_payload = (plen > 3 && plen <= 3 + 255) ? (uint16_t)(plen - 3) : 60;
    }
    aud_hfp.tx_rd = aud_hfp.tx_wr = 0;
    aud_hfp.rx_rd = aud_hfp.rx_wr = 0;
    aud_hfp.flags &= (UBYTE)~HFF_TX_WAIT;
    aud_hfp.established_ms = btstack_run_loop_get_time_ms();
    aud_hfp_timer_stop();
    if (!aud_hfp_audio_on())
        port_set_realtime(TRUE);
    aud_hfp.sco = sco;
    if (aud_hfp_same_device_as_a2dp())
        aud_a2dp_preempt(TRUE);
    if (aud_hfp.acl != HCI_CON_HANDLE_INVALID)
        core_link_power_mode(&aud_profile_hfp, aud_hfp.acl, CORE_LPM_ACTIVE);
    aud_hfp.state = HFS_AUDIO_ON;
    AUD_LOG(BTLOG_INFO, "HFP audio up: %s, %u bytes per SCO packet",
            aud_hfp.codec == BTCODEC_MSBC ? "mSBC" : "CVSD", aud_hfp.sco_payload);
    aud_hfp_sync_state(BT_OK);
    if (aud_streams[HFP_SLOT].open_req != NULL)
        aud_stream_complete_open(HFP_SLOT, BT_OK);
    else if (aud_streams[HFP_SLOT].kind == 0)
        aud_hfp_timer_start(AUD_HFP_VR_RELEASE_MS);   /* nobody opened it: only kept for a moment */
    aud_hfp_try_tx();
}

static void aud_hfp_audio_released(void)
{
    uint32_t alive_ms = btstack_run_loop_get_time_ms() - aud_hfp.established_ms;
    BOOL was_on = aud_hfp_audio_on();
    BOOL ours = (aud_hfp.state == HFS_AUDIO_RELEASING);
    UBYTE kind = aud_streams[HFP_SLOT].kind;

    aud_hfp_timer_stop();
    aud_hfp_sco_down();
    aud_hfp_flush_pipes(BTERR_NOTCONNECTED);

    if (aud_hfp.acl == HCI_CON_HANDLE_INVALID) {
        aud_hfp.state = HFS_IDLE;
        return;
    }
    if (ours && (aud_hfp.flags & HFF_FORCE_CVSD) && kind != 0) {
        aud_hfp_establish_audio();            /* renegotiate with CVSD only */
        return;
    }
    if (was_on && !ours && kind != 0 && alive_ms < AUD_HFP_VR_WATCH_MS &&
        !(aud_hfp.flags & HFF_VR_FALLBACK_TRIED)) {
        /* Some headsets only keep audio while voice recognition is active. */
        aud_hfp.flags |= HFF_VR_FALLBACK_TRIED;
        aud_hfp.state = HFS_AUDIO_CONNECTING;
        hfp_ag_activate_voice_recognition(aud_hfp.acl);
        aud_hfp_sync_state(BT_OK);
        return;
    }
    aud_hfp.state = (aud_hfp.state == HFS_SLC_RELEASING) ? HFS_SLC_RELEASING : HFS_SLC_UP;
    aud_hfp.flags &= (UBYTE)~HFF_VR_HEADSET;
    aud_a2dp_preempt(FALSE);
    if (aud_streams[HFP_SLOT].open_req != NULL)
        aud_stream_complete_open(HFP_SLOT, BTERR_CONNFAIL);
    aud_hfp_sync_state(BT_OK);
}

static void aud_hfp_slc_released(void)
{
    if (aud_hfp.acl == HCI_CON_HANDLE_INVALID && aud_hfp.state == HFS_IDLE)
        return;
    core_profile_state(&aud_profile_hfp, aud_hfp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_DISCONNECTED, BT_OK);
    aud_hfp_reset(BTERR_NOTCONNECTED, TRUE);
}

void aud_hfp_link_lost(void)
{
    if (aud_hfp.state == HFS_IDLE)
        return;
    core_profile_state(&aud_profile_hfp, aud_hfp.addr, BD_ADDR_TYPE_ACL, CORE_PSTATE_DISCONNECTED, BT_OK);
    aud_hfp_reset(BTERR_CONNFAIL, FALSE);
}

static void aud_hfp_action_event(UBYTE what, UBYTE arg)
{
    aud_post_hfp_action(aud_hfp.addr, what, arg);
}

void aud_hfp_packet_handler(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    uint8_t v;

    UNUSED(channel);
    UNUSED(size);
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(p) != HCI_EVENT_HFP_META)
        return;

    switch (p[2]) {
    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_ESTABLISHED:
        aud_hfp_slc_established(p);
        break;

    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_RELEASED:
        aud_hfp_slc_released();
        break;

    case HFP_SUBEVENT_AUDIO_CONNECTION_ESTABLISHED:
        aud_hfp_audio_established(p);
        break;

    case HFP_SUBEVENT_AUDIO_CONNECTION_RELEASED:
        aud_hfp_audio_released();
        break;

    case HFP_SUBEVENT_SPEAKER_VOLUME:
        v = hfp_subevent_speaker_volume_get_gain(p);
        if (v > HFP_GAIN_MAX)
            v = HFP_GAIN_MAX;
        aud_hfp.spk_gain = v;
        aud_post_volume(HFP_SLOT, 0, v, HFP_GAIN_MAX);
        aud_stream_wake_waiters(HFP_SLOT);
        break;

    case HFP_SUBEVENT_MICROPHONE_VOLUME:
        v = hfp_subevent_microphone_volume_get_gain(p);
        if (v > HFP_GAIN_MAX)
            v = HFP_GAIN_MAX;
        aud_hfp.mic_gain = v;
        aud_post_volume(HFP_SLOT, 1, v, HFP_GAIN_MAX);
        aud_stream_wake_waiters(HFP_SLOT);
        break;

    case HFP_SUBEVENT_HF_INDICATOR:
        if (hfp_subevent_hf_indicator_get_uuid(p) == AUD_HF_IND_BATTERY) {
            v = hfp_subevent_hf_indicator_get_value(p);
            if (v > 100)
                v = 100;
            aud_post_battery(aud_hfp.addr, v, BTBATT_HFP);
        }
        break;

    case HFP_SUBEVENT_APPLE_BATTERY_LEVEL:
        v = hfp_subevent_apple_battery_level_get_battery_level(p);
        if (v > 9)
            v = 9;
        aud_post_battery(aud_hfp.addr, (UBYTE)((v * 100 + 4) / 9), BTBATT_APPLE);
        break;

    case HFP_SUBEVENT_VOICE_RECOGNITION_ACTIVATED:
        if (hfp_subevent_voice_recognition_activated_get_status(p) != ERROR_CODE_SUCCESS)
            break;
        aud_hfp_action_event(BTHFP_VR_ON, 0);
        if (aud_streams[HFP_SLOT].kind != 0) {
            /* our own fallback, or the headset while a handle is open: audio follows */
            if (aud_hfp.state == HFS_AUDIO_CONNECTING && !aud_hfp_audio_on())
                aud_hfp_establish_audio();
            else if (aud_hfp.state == HFS_SLC_UP)
                aud_hfp_begin_audio();
        } else {
            aud_hfp.flags |= HFF_VR_HEADSET;
            if (aud_hfp.state == HFS_SLC_UP)
                aud_hfp_begin_audio();
        }
        break;

    case HFP_SUBEVENT_VOICE_RECOGNITION_DEACTIVATED:
        aud_hfp_action_event(BTHFP_VR_OFF, 0);
        aud_hfp.flags &= (UBYTE)~HFF_VR_HEADSET;
        if (aud_streams[HFP_SLOT].kind == 0 && aud_hfp.state == HFS_AUDIO_ON) {
            aud_hfp.state = HFS_AUDIO_RELEASING;
            hfp_ag_release_audio_connection(aud_hfp.acl);
        }
        break;

    case HFP_SUBEVENT_CALL_ANSWERED:
        aud_hfp_action_event(BTHFP_ANSWER, 0);
        break;

    case HFP_SUBEVENT_CALL_TERMINATED:
        aud_hfp_action_event(BTHFP_HANGUP, 0);
        break;

    case HFP_SUBEVENT_PLACE_CALL_WITH_NUMBER:
        aud_hfp_action_event(BTHFP_DIAL, 0);
        hfp_ag_outgoing_call_rejected();       /* there is no telephone network */
        break;

    case HFP_SUBEVENT_TRANSMIT_DTMF_CODES: {
        const char *d = hfp_subevent_transmit_dtmf_codes_get_dtmf(p);

        aud_hfp_action_event(BTHFP_DTMF, (UBYTE)d[0]);
        hfp_ag_send_dtmf_code_done(aud_hfp.acl);
        break;
    }

    default:
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Info                                                                     */
/* ---------------------------------------------------------------------- */

void aud_hfp_fill_info(struct AudInfo *out)
{
    out->sco_rx = aud_hfp.sco_rx;
    out->sco_tx = aud_hfp.sco_tx;
    out->sco_rx_bad = aud_hfp.sco_rx_bad;
    out->sco_overruns = aud_hfp.overruns;
    if (aud_hfp.state == HFS_AUDIO_ON)
        out->codec = aud_hfp.codec;
}
