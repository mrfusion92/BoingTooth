/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * P5 section 16, boingtooth.device side: the OBEX Object Push server channel
 * (RFCOMM service 3, the OPP profile and its SDP record), the claim that turns
 * it on, BTCMD_RFCSERVICE and the per-service helpers. The OBEX protocol itself
 * runs in C:BTObex; for P5 an OPP channel is an ordinary RFCOMM channel. BT
 * task only.
 */

#include <exec/types.h>
#include <exec/lists.h>
#include <proto/exec.h>
#include <string.h>

#include "btstack_util.h"
#include "bluetooth_sdp.h"
#include "classic/sdp_util.h"
#include "serial/ser_internal.h"

#define RQ(io)          ((io)->iobt_Req)
#define LIST_EMPTY(l)   ((l)->lh_TailPred == (struct Node *)(l))
#define LIST_FIRST(l)   (LIST_EMPTY(l) ? NULL : (struct IOBTReq *)(l)->lh_Head)
#define NODE_NEXT(io)   ((io)->iobt_Req.io_Message.mn_Node.ln_Succ->ln_Succ == NULL ? \
                         NULL : (struct IOBTReq *)(io)->iobt_Req.io_Message.mn_Node.ln_Succ)

static const UWORD ser_opp_uuids[] = { SER_OPP_UUID16, 0 };

const struct CoreProfile ser_opp_profile = {
    .name            = "OPP",
    .mask            = BTPROF_OPP,
    .flags           = 0,
    .transport       = CORE_TRANSPORT_CLASSIC,
    .priority        = 3,
    .cod_service     = SER_COD_OBJECT_TRANSFER,
    .sdp_record_size = SER_SDP_RECORD_SIZE,
    .sdp_records     = 1,
    .reserved        = 0,
    .remote_uuids    = ser_opp_uuids,
    .create_sdp_record = ser_opp_create_sdp_record,
    .connect         = ser_obex_profile_connect,
    .disconnect      = ser_opp_profile_disconnect,
    .unpairing       = NULL,
    .device_removed  = NULL,
    .power           = NULL,
};

/* ---- service and claim ---------------------------------------------------- */

BTErr ser_obex_init(void)
{
    uint8_t st;
    BTErr err;

    st = rfcomm_register_service_with_initial_credits(ser_packet_handler, SER_OPP_SERVER_CHANNEL,
                                                      0xffff, SER_INITIAL_CREDITS);
    if (st == RFCOMM_CHANNEL_ALREADY_REGISTERED) {
        BT_LOG(BTLOG_ERROR, BTMOD_SER, "RFCOMM channel %u already registered", SER_OPP_SERVER_CHANNEL);
        return BTERR_BUSY;
    }
    if (st != ERROR_CODE_SUCCESS)
        return (st == BTSTACK_MEMORY_ALLOC_FAILED) ? BTERR_NOMEM : err_from_status(st);

    ser_g.opp_registered = 1;

    err = core_register_profile(&ser_opp_profile);
    if (err != BT_OK) {
        ser_obex_shutdown();
        return err;
    }

    /* Off until C:BTObex claims the channel. */
    core_profile_enable(&ser_opp_profile, FALSE);
    return BT_OK;
}

void ser_obex_shutdown(void)
{
    if (ser_g.opp_registered) {
        rfcomm_unregister_service(SER_OPP_SERVER_CHANNEL);
        ser_g.opp_registered = 0;
    }
    ser_g.opp_owner = NULL;
}

static void ser_obex_release(void)
{
    struct IOBTReq *io, *next;

    core_profile_enable(&ser_opp_profile, FALSE);

    for (io = LIST_FIRST(&ser_g.listeners); io != NULL; io = next) {
        const struct BTRfcOpen *ro = (const struct BTRfcOpen *)RQ(io).io_Data;

        next = NODE_NEXT(io);
        if ((ro->ro_Flags & BTRFCF_SERVER) && ro->ro_Channel == SER_OPP_SERVER_CHANNEL) {
            ser_cmd_listener_remove(io);
            ser_reply(io, BTERR_ABORTED);
        }
    }

    /* Open OPP channels stay: their owner closes them. */
    ser_g.opp_owner = NULL;
    BT_LOG(BTLOG_INFO, BTMOD_SER, "OPP channel released");
}

LONG ser_cmd_service(struct IOBTReq *io)
{
    APTR me = dev_opener(io);

    if (io->iobt_Arg1 != BTRFC_SERVER_OPP)
        return BTERR_BADPARAM;
    if (io->iobt_Arg2 != 0 && io->iobt_Arg2 != 1)
        return BTERR_BADPARAM;

    if (io->iobt_Arg2 == 1) {
        if (ser_g.opp_owner == NULL) {
            ser_g.opp_owner = me;
            core_profile_enable(&ser_opp_profile, TRUE);
            BT_LOG(BTLOG_INFO, BTMOD_SER, "OPP channel claimed");
            return BT_OK;
        }
        return (ser_g.opp_owner == me) ? BT_OK : BTERR_INUSE;
    }

    if (ser_g.opp_owner == NULL)
        return BT_OK;
    if (ser_g.opp_owner != me)
        return BTERR_INUSE;
    ser_obex_release();
    return BT_OK;
}

void ser_obex_opener_gone(APTR opener)
{
    if (opener != NULL && ser_g.opp_owner == opener)
        ser_obex_release();
}

APTR ser_obex_owner(void)
{
    return ser_g.opp_owner;
}

/* ---- service helpers (a list of services: SPP, OPP) ----------------------- */

UBYTE ser_service_of_channel(UBYTE server_channel)
{
    return (server_channel == SER_OPP_SERVER_CHANNEL) ? SER_SVC_OPP : SER_SVC_SPP;
}

UBYTE ser_service_of_uuid(UWORD uuid16)
{
    return (uuid16 == SER_OPP_UUID16) ? SER_SVC_OPP : SER_SVC_SPP;
}

const struct CoreProfile *ser_profile_of(UBYTE svc)
{
    return (svc == SER_SVC_OPP) ? &ser_opp_profile : &ser_spp_profile;
}

UBYTE ser_profb_of(UBYTE svc)
{
    return (svc == SER_SVC_OPP) ? BTPROFB_OPP : BTPROFB_SPP;
}

/* ---- SDP record ----------------------------------------------------------- */

UWORD ser_opp_create_sdp_record(UBYTE *buffer, UWORD size, UBYTE index, ULONG record_handle)
{
    uint8_t *attr;
    uint8_t *proto;
    uint8_t *item;
    ULONG len;

    if (index != 0)
        return 0;

    memset(ser_g.sdp_record, 0, sizeof(ser_g.sdp_record));
    item = ser_g.sdp_record;
    de_create_sequence(item);

    /* 0x0000 ServiceRecordHandle */
    de_add_number(item, DE_UINT, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_SERVICE_RECORD_HANDLE);
    de_add_number(item, DE_UINT, DE_SIZE_32, record_handle);

    /* 0x0001 ServiceClassIDList */
    de_add_number(item, DE_UINT, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_SERVICE_CLASS_ID_LIST);
    attr = de_push_sequence(item);
    de_add_number(attr, DE_UUID, DE_SIZE_16, SER_OPP_UUID16);
    de_pop_sequence(item, attr);

    /* 0x0004 ProtocolDescriptorList: L2CAP, RFCOMM(channel), OBEX */
    de_add_number(item, DE_UINT, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_PROTOCOL_DESCRIPTOR_LIST);
    attr = de_push_sequence(item);
    {
        proto = de_push_sequence(attr);
        de_add_number(proto, DE_UUID, DE_SIZE_16, BLUETOOTH_PROTOCOL_L2CAP);
        de_pop_sequence(attr, proto);

        proto = de_push_sequence(attr);
        de_add_number(proto, DE_UUID, DE_SIZE_16, BLUETOOTH_PROTOCOL_RFCOMM);
        de_add_number(proto, DE_UINT, DE_SIZE_8, SER_OPP_SERVER_CHANNEL);
        de_pop_sequence(attr, proto);

        proto = de_push_sequence(attr);
        de_add_number(proto, DE_UUID, DE_SIZE_16, BLUETOOTH_PROTOCOL_OBEX);
        de_pop_sequence(attr, proto);
    }
    de_pop_sequence(item, attr);

    /* 0x0005 BrowseGroupList: PublicBrowseRoot */
    de_add_number(item, DE_UINT, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_BROWSE_GROUP_LIST);
    attr = de_push_sequence(item);
    de_add_number(attr, DE_UUID, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_PUBLIC_BROWSE_ROOT);
    de_pop_sequence(item, attr);

    /* 0x0009 BluetoothProfileDescriptorList */
    de_add_number(item, DE_UINT, DE_SIZE_16, BLUETOOTH_ATTRIBUTE_BLUETOOTH_PROFILE_DESCRIPTOR_LIST);
    attr = de_push_sequence(item);
    {
        proto = de_push_sequence(attr);
        de_add_number(proto, DE_UUID, DE_SIZE_16, SER_OPP_UUID16);
        de_add_number(proto, DE_UINT, DE_SIZE_16, SER_OPP_VERSION);
        de_pop_sequence(attr, proto);
    }
    de_pop_sequence(item, attr);

    /* 0x0100 ServiceName */
    de_add_number(item, DE_UINT, DE_SIZE_16, 0x0100);
    de_add_data(item, DE_STRING, (uint16_t)strlen(SER_OPP_SERVICE_NAME), (uint8_t *)SER_OPP_SERVICE_NAME);

    /* 0x0303 SupportedFormatsList: any object */
    de_add_number(item, DE_UINT, DE_SIZE_16, 0x0303);
    attr = de_push_sequence(item);
    de_add_number(attr, DE_UINT, DE_SIZE_8, 0xFF);
    de_pop_sequence(item, attr);

    len = de_get_len(ser_g.sdp_record);
    if (len > size || len > sizeof(ser_g.sdp_record) || len > SER_SDP_RECORD_SIZE)
        return 0;

    memcpy(buffer, ser_g.sdp_record, len);
    return (UWORD)len;
}

/* ---- profile callbacks ---------------------------------------------------- */

BTErr ser_obex_profile_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf)
{
    UNUSED(addr);
    UNUSED(addr_type);
    UNUSED(connf);

    /* Passive, as SPP: pushes are started by C:BTObex with BTCMD_RFCOPEN. */
    return BTERR_UNSUPPORTED;
}

void ser_opp_profile_disconnect(const bd_addr_t addr, UBYTE addr_type)
{
    UBYTE i;

    UNUSED(addr_type);

    for (i = 0; i < SER_MAX_CHANNELS; i++) {
        struct SerChannel *ch = &ser_g.chan[i];

        if (ch->state == SER_CS_FREE || ch->service != SER_SVC_OPP || memcmp(ch->addr, addr, 6) != 0)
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
