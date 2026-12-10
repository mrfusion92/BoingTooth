/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P5, boingtooth.device side: the SPP server (RFCOMM service, SDP record,
 * CoreProfile), the incoming-connection policy with parking, and outgoing
 * connections (SDP lookup of the server channel, then RFCOMM). BT task only.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <string.h>

#include "btstack_event.h"
#include "btstack_util.h"
#include "classic/sdp_util.h"
#include "device/cfg.h"
#include "serial/ser_internal.h"

static const UWORD ser_spp_uuids[] = { SER_SPP_UUID16, 0 };

const struct CoreProfile ser_spp_profile = {
    .name            = "SPP",
    .mask            = BTPROF_SPP,
    .flags           = 0,                       /* no auto-reconnect: btserial owns it */
    .transport       = CORE_TRANSPORT_CLASSIC,
    .priority        = 0,
    .cod_service     = 0,
    .sdp_record_size = SER_SDP_RECORD_SIZE,
    .sdp_records     = 1,
    .reserved        = 0,
    .remote_uuids    = ser_spp_uuids,
    .create_sdp_record = ser_spp_create_sdp_record,
    .connect         = ser_spp_profile_connect,
    .disconnect      = ser_spp_profile_disconnect,
    .unpairing       = NULL,
    .device_removed  = NULL,
    .power           = NULL,
};

static UBYTE s_enabled;                         /* SDP record and incoming connections on */

/* Failures inside ser_spp_connect() are returned, not replied: the request
   being handled must not be completed from under its handler. */
static struct SerChannel *s_sync_ch;
static BTErr              s_sync_err;

static void ser_spp_sdp_ready(void *context);
static void ser_spp_sdp_handler(uint8_t type, uint16_t chn, uint8_t *packet, uint16_t size);

/* ---- service and profile -------------------------------------------------- */

BTErr ser_spp_init(void)
{
    uint8_t st;
    BTErr err;

    st = rfcomm_register_service_with_initial_credits(ser_packet_handler, SER_SPP_SERVER_CHANNEL,
                                                      0xffff, SER_INITIAL_CREDITS);
    if (st == RFCOMM_CHANNEL_ALREADY_REGISTERED) {
        BT_LOG(BTLOG_ERROR, BTMOD_SER, "RFCOMM channel %u already registered", SER_SPP_SERVER_CHANNEL);
        return BTERR_BUSY;
    }
    if (st != ERROR_CODE_SUCCESS)
        return (st == BTSTACK_MEMORY_ALLOC_FAILED) ? BTERR_NOMEM : err_from_status(st);

    ser_g.service_registered = 1;
    s_enabled = 1;

    err = core_register_profile(&ser_spp_profile);
    if (err != BT_OK) {
        ser_spp_shutdown();
        return err;
    }

    if (cfg_get()->bc_SerialService == 0) {
        s_enabled = 0;
        core_profile_enable(&ser_spp_profile, FALSE);
    }
    return BT_OK;
}

void ser_spp_shutdown(void)
{
    if (ser_g.service_registered) {
        rfcomm_unregister_service(SER_SPP_SERVER_CHANNEL);
        ser_g.service_registered = 0;
    }
}

void ser_config_changed(void)
{
    UBYTE want = (cfg_get()->bc_SerialService != 0) ? 1 : 0;

    if (!ser_g.service_registered || want == s_enabled)
        return;

    s_enabled = want;
    core_profile_enable(&ser_spp_profile, want ? TRUE : FALSE);
    BT_LOG(BTLOG_INFO, BTMOD_SER, "serial port service %s", want ? "on" : "off");
}

UWORD ser_spp_create_sdp_record(UBYTE *buffer, UWORD size, UBYTE index, ULONG record_handle)
{
    ULONG len;

    if (index != 0)
        return 0;

    memset(ser_g.sdp_record, 0, sizeof(ser_g.sdp_record));
    spp_create_sdp_record(ser_g.sdp_record, record_handle, SER_SPP_SERVER_CHANNEL, SER_SPP_SERVICE_NAME);

    len = de_get_len(ser_g.sdp_record);
    if (len > size || len > sizeof(ser_g.sdp_record))
        return 0;

    memcpy(buffer, ser_g.sdp_record, len);
    return (UWORD)len;
}

BTErr ser_spp_profile_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    UNUSED(addr);
    UNUSED(addr_type);
    UNUSED(connf);

    /* A channel without an owner is useless: serial links are opened with
       BTCMD_RFCOPEN. */
    return BTERR_UNSUPPORTED;
}

void ser_spp_profile_disconnect(const bd_addr_t addr, UBYTE addr_type)
{
    UBYTE i;

    UNUSED(addr_type);

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_FREE || ch->service != SER_SVC_SPP || memcmp(ch->addr, addr, 6) != 0)
            continue;

        switch (ch->state) {
        case SER_CS_OPEN:
        case SER_CS_DRAINING:
            ch->close_reason = BTERR_NOTCONNECTED;
            ser_chan_disconnect(ch);
            break;
        case SER_CS_SDP_WAIT:
        case SER_CS_SDP_QUERY:
        case SER_CS_CONNECTING:
        case SER_CS_ACCEPTING:
            ser_chan_cancel(ch, BTERR_CANCELLED);
            break;
        default:
            break;
        }
    }
}

/* ---- incoming ------------------------------------------------------------- */

struct SerChannel *ser_spp_find_parked(const bd_addr_t addr)
{
    UBYTE i;

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_OPEN && ch->owner == NULL && ch->incoming && ch->service == SER_SVC_SPP &&
            (addr == NULL || memcmp(ch->addr, addr, 6) == 0))
            return ch;
    }
    return NULL;
}

UBYTE ser_spp_parked_count(void)
{
    UBYTE i, n = 0;

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        const struct SerChannel *ch = &ser_g.chan[i];

        if ((ch->state == SER_CS_OPEN || ch->state == SER_CS_ACCEPTING) && ch->owner == NULL &&
            ch->incoming && ch->service == SER_SVC_SPP)
            n++;
    }
    return n;
}

void ser_spp_on_incoming(const UBYTE *packet)
{
    bd_addr_t addr;
    uint16_t cid = rfcomm_event_incoming_connection_get_rfcomm_cid(packet);
    uint8_t channel = rfcomm_event_incoming_connection_get_server_channel(packet);
    struct IOBTReq *listener = NULL;
    struct SerChannel *ch;
    ULONG rxbuf = SER_RXBUF_DEFAULT;
    UBYTE svc = ser_service_of_channel(channel);

    rfcomm_event_incoming_connection_get_bd_addr(packet, addr);

    if (svc == SER_SVC_OPP) {
        /* Only the claimer's listener takes it: never parked, no event, no trust
           check here (the OBEX server applies the user's policy). */
        if (ser_obex_owner() == NULL) {
            BT_LOG(BTLOG_INFO, BTMOD_SER, "OPP from %s declined: not claimed", bd_addr_to_str(addr));
            (void)rfcomm_decline_connection(cid);
            return;
        }
        listener = ser_cmd_find_listener(addr, channel);
        if (listener == NULL) {
            BT_LOG(BTLOG_INFO, BTMOD_SER, "OPP from %s declined: no listener", bd_addr_to_str(addr));
            (void)rfcomm_decline_connection(cid);
            return;
        }
    } else if (!s_enabled) {
        BT_LOG(BTLOG_INFO, BTMOD_SER, "incoming from %s declined: service off", bd_addr_to_str(addr));
        (void)rfcomm_decline_connection(cid);
        return;
    }

    /* A waiting listener takes the connection; without one only a paired and
       trusted device may leave a parked channel, a few at a time. */
    if (svc == SER_SVC_SPP)
        listener = ser_cmd_find_listener(addr, channel);
    if (svc == SER_SVC_SPP && listener == NULL &&
        (ser_spp_parked_count() >= SER_MAX_PARKED ||
         !core_profile_accept(&ser_spp_profile, addr, BD_ADDR_TYPE_ACL))) {
        BT_LOG(BTLOG_INFO, BTMOD_SER, "incoming from %s declined", bd_addr_to_str(addr));
        (void)rfcomm_decline_connection(cid);
        return;
    }

    ch = ser_chan_alloc();
    if (ch == NULL) {
        BT_LOG(BTLOG_WARN, BTMOD_SER, "incoming from %s declined: no free channel", bd_addr_to_str(addr));
        (void)rfcomm_decline_connection(cid);
        return;
    }

    if (listener != NULL) {
        const struct BTRfcOpen *ro = (const struct BTRfcOpen *)listener->iobt_Req.io_Data;

        if (ro->ro_RxBufSize != 0)
            rxbuf = ro->ro_RxBufSize;
    }
    if (rxbuf < SER_RXBUF_MIN)
        rxbuf = SER_RXBUF_MIN;
    if (rxbuf > SER_RXBUF_MAX)
        rxbuf = SER_RXBUF_MAX;

    if (!ser_ring_alloc(&ch->rx, rxbuf)) {
        ser_chan_free(ch);
        (void)rfcomm_decline_connection(cid);
        return;
    }

    if (rfcomm_accept_connection(cid) != ERROR_CODE_SUCCESS) {
        ser_chan_free(ch);
        (void)rfcomm_decline_connection(cid);
        return;
    }

    memcpy(ch->addr, addr, 6);
    ch->server_channel = channel;
    ch->incoming = 1;
    ch->service = svc;
    ch->rfcomm_cid = cid;
    ch->state = SER_CS_ACCEPTING;
    if (listener != NULL) {
        ser_cmd_listener_remove(listener);
        ch->owner = dev_opener(listener);
        ch->open_req = listener;
    }
    ser_chan_timer_start(ch, SER_OPEN_TIMEOUT_MS);

    BT_LOG(BTLOG_INFO, BTMOD_SER, "incoming from %s accepted (%s)", bd_addr_to_str(addr),
           listener != NULL ? "listener" : "parked");
}

/* ---- outgoing ------------------------------------------------------------- */

/* Issues the RFCOMM connect; returns the BTErr without touching the request. */
static BTErr ser_spp_start_rfcomm(struct SerChannel *ch)
{
    uint16_t cid = 0;
    uint8_t st;

    ser_g.creating = ch;
    ch->rfcomm_cid = 0;
    ch->state = SER_CS_CONNECTING;
    st = rfcomm_create_channel_with_initial_credits(ser_packet_handler, ch->addr, ch->server_channel,
                                                    SER_INITIAL_CREDITS, &cid);
    ser_g.creating = NULL;

    if (st != ERROR_CODE_SUCCESS)
        return ser_map_status(st);

    ch->rfcomm_cid = cid;
    return BT_OK;
}

/* A failure after ser_spp_connect() returned (SDP result): the handler is
   long done, so the request can be completed. During ser_spp_connect() the
   failure is only recorded. */
static void ser_spp_fail(struct SerChannel *ch, BTErr err)
{
    if (ch == s_sync_ch) {
        s_sync_err = err;
        return;
    }
    ser_chan_finish(ch, err);
}

BTErr ser_spp_connect(struct SerChannel *ch)
{
    uint8_t st;

    if (ch->server_channel != 0)
        return ser_spp_start_rfcomm(ch);

    /* The SDP client is shared: every query starts from its callback, which
       BTstack may run before the registration returns. */
    memset(&ch->sdp_reg, 0, sizeof(ch->sdp_reg));
    ch->sdp_reg.callback = ser_spp_sdp_ready;
    ch->sdp_reg.context = ch;
    ch->state = SER_CS_SDP_WAIT;

    s_sync_ch = ch;
    s_sync_err = BT_OK;
    st = sdp_client_register_query_callback(&ch->sdp_reg);
    s_sync_ch = NULL;

    if (st != ERROR_CODE_SUCCESS)
        return ser_map_status(st);
    return s_sync_err;
}

static void ser_spp_sdp_ready(void *context)
{
    struct SerChannel *ch = (struct SerChannel *)context;
    uint8_t st;

    if (ch->state == SER_CS_ZOMBIE) {
        ser_chan_free(ch);
        return;
    }
    if (ch->state != SER_CS_SDP_WAIT)
        return;

    ser_g.sdp_active = ch;
    ser_g.sdp_found_channel = 0;
    ch->service_name[0] = 0;
    ch->state = SER_CS_SDP_QUERY;

    if (ch->use_uuid128)
        st = sdp_client_query_rfcomm_channel_and_name_for_uuid128(ser_spp_sdp_handler, ch->addr, ch->uuid128);
    else
        st = sdp_client_query_rfcomm_channel_and_name_for_service_class_uuid(ser_spp_sdp_handler, ch->addr,
                                                                             ch->uuid16);
    if (st != ERROR_CODE_SUCCESS) {
        ser_g.sdp_active = NULL;
        ser_spp_fail(ch, BTERR_CONNFAIL);
    }
}

static void ser_spp_sdp_handler(uint8_t type, uint16_t chn, uint8_t *packet, uint16_t size)
{
    struct SerChannel *ch = ser_g.sdp_active;

    UNUSED(chn);
    UNUSED(size);

    if (type != HCI_EVENT_PACKET || ch == NULL)
        return;

    switch (hci_event_packet_get_type(packet)) {
    case SDP_EVENT_QUERY_RFCOMM_SERVICE:
        if (ser_g.sdp_found_channel == 0) {           /* the first result wins */
            ser_g.sdp_found_channel = sdp_event_query_rfcomm_service_get_rfcomm_channel(packet);
            strncpy(ch->service_name, sdp_event_query_rfcomm_service_get_name(packet),
                    sizeof(ch->service_name) - 1);
            ch->service_name[sizeof(ch->service_name) - 1] = 0;
        }
        break;

    case SDP_EVENT_QUERY_COMPLETE: {
        uint8_t status = sdp_event_query_complete_get_status(packet);
        BTErr err;

        ser_g.sdp_active = NULL;
        if (ch->state == SER_CS_ZOMBIE) {
            ser_chan_free(ch);
            break;
        }
        if (status != ERROR_CODE_SUCCESS) {
            ser_chan_finish(ch, ser_map_status(status));
            break;
        }
        if (ser_g.sdp_found_channel == 0) {
            BT_LOG(BTLOG_INFO, BTMOD_SER, "no serial service on %s", bd_addr_to_str(ch->addr));
            ser_chan_finish(ch, BTERR_NOTFOUND);
            break;
        }

        ch->server_channel = ser_g.sdp_found_channel;
        err = ser_spp_start_rfcomm(ch);
        if (err != BT_OK)
            ser_chan_finish(ch, err);
        break;
    }

    default:
        break;
    }
}
