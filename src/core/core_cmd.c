/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include "btstack_util.h"

/*
 * core_cmd.c: the device commands P3 serves (DESIGN section 5): INQUIRY,
 * CANCELINQUIRY, PAIR, UNPAIR, LISTPAIRED, CONNECT, DISCONNECT,
 * SETDEVICECONFIG and PAIRREPLY.
 *
 * Handlers run on the BT task. They return BT_OK, a negative BTERR_* or
 * DEV_HELD; a held request is completed with core_cmd_complete().
 */

#define REQ(io)   ((io)->iobt_Req)

void core_cmd_complete(struct IOBTReq *io, BTErr err, ULONG actual)
{
    REQ(io).io_Actual = actual;
    dev_reply(io, err);
}

/* Address of the request as BTstack type; FALSE for a bad iobt_AddrType. */
static BOOL req_addr(const struct IOBTReq *io, bd_addr_t a, UBYTE *bd_type)
{
    if (io->iobt_AddrType > BTADDR_LE_RANDOM)
        return FALSE;
    memcpy(a, io->iobt_Addr, 6);
    *bd_type = core_addr_bd_type(io->iobt_AddrType);
    return TRUE;
}

/* ---- discovery ------------------------------------------------------------------ */

static LONG h_inquiry(struct IOBTReq *io)
{
    REQ(io).io_Actual = 0;
    return core_disc_start(io->iobt_Arg2, io->iobt_Arg1, io);
}

static LONG h_cancel_inquiry(struct IOBTReq *io)
{
    (void)io;
    core_disc_stop(BT_OK);                  /* completes the INQUIRY request, if any */
    return BT_OK;
}

/* ---- pairing --------------------------------------------------------------------- */

static LONG h_pair(struct IOBTReq *io)
{
    bd_addr_t a;
    UBYTE bt;

    if (!req_addr(io, a, &bt))
        return BTERR_BADPARAM;
    REQ(io).io_Actual = 0;
    io->iobt_Handle = BT_NO_HANDLE;
    return core_pair_start(a, bt, io->iobt_Arg1, io);
}

static LONG h_unpair(struct IOBTReq *io)
{
    bd_addr_t a;
    UBYTE bt;

    if (io->iobt_Arg1 & BTUNPAIRF_ALL) {
        memset(a, 0, 6);
        bt = BD_ADDR_TYPE_ACL;
    } else if (!req_addr(io, a, &bt)) {
        return BTERR_BADPARAM;
    }
    REQ(io).io_Actual = 0;
    return core_unpair(a, bt, io->iobt_Arg1, io);
}

static LONG h_pairreply(struct IOBTReq *io)
{
    return core_pair_reply(io->iobt_Addr, REQ(io).io_Offset, io->iobt_Arg1, io->iobt_Arg2,
                           (const char *)REQ(io).io_Data, REQ(io).io_Length);
}

/* ---- lists ------------------------------------------------------------------------- */

static void found_to_info(const struct CoreDiscEntry *e, struct BTDeviceInfo *out)
{
    memset(out, 0, sizeof(*out));
    memcpy(out->bd_Addr, e->addr, 6);
    out->bd_AddrType = core_addr_api_type(e->addr_type);
    out->bd_Kind = core_kind_of(e->cod, e->appearance, e->profiles);
    out->bd_ClassOfDevice = (e->transports & CORE_TRANSPORT_CLASSIC) ? e->cod : 0;
    out->bd_Appearance = e->appearance;
    out->bd_Flags = BTDF_FOUND | ((e->transports & CORE_TRANSPORT_LE) ? BTDF_LE : 0);
    out->bd_Profiles = (UWORD)e->profiles;
    out->bd_Handle = BT_NO_HANDLE;
    out->bd_Rssi = e->rssi;
    out->bd_Battery = 0xFF;
    core_utf8_to_latin1(out->bd_Name, sizeof(out->bd_Name), e->name, CORE_NAME_LEN);
}

static LONG h_listpaired(struct IOBTReq *io)
{
    ULONG which = io->iobt_Arg1 ? io->iobt_Arg1 : BTLISTF_PAIRED;
    ULONG cap = REQ(io).io_Data ? REQ(io).io_Length / sizeof(struct BTDeviceInfo) : 0;
    ULONG total = 0, written = 0;
    UBYTE *dst = (UBYTE *)REQ(io).io_Data;
    struct BTDeviceInfo info;
    ULONG last_seq = 0;
    int last_idx = -1;

    /* records in pairing order: smallest (seq, index) after the previous one */
    for (;;) {
        struct CoreRecord *best = NULL;
        int i, best_idx = -1;
        BOOL take;

        for (i = 0; i < CORE_MAX_DEVICES; i++) {
            struct CoreRecord *r = &core_records[i];

            if (!r->in_use || (r->flags & CORE_RECF_PENDING))
                continue;
            if (last_idx >= 0 && (r->seq < last_seq || (r->seq == last_seq && i <= last_idx)))
                continue;
            if (!best || r->seq < best->seq) {
                best = r;
                best_idx = i;
            }
        }
        if (!best)
            break;
        last_seq = best->seq;
        last_idx = best_idx;

        take = (which & BTLISTF_PAIRED) != 0 ||
               ((which & BTLISTF_CONNECTED) && core_link_find(best->addr, best->addr_type) != NULL);
        if (!take)
            continue;
        total++;
        if (written < cap) {
            core_rec_to_info(best, &info);
            memcpy(dst + written * sizeof(info), &info, sizeof(info));
            written++;
        }
    }

    if (which & BTLISTF_FOUND) {
        ULONG n = core_disc_count(), k;

        for (k = 0; k < n; k++) {
            const struct CoreDiscEntry *e = core_disc_entry(k);

            if (!e)
                break;
            total++;
            if (written < cap) {
                found_to_info(e, &info);
                memcpy(dst + written * sizeof(info), &info, sizeof(info));
                written++;
            }
        }
    }
    REQ(io).io_Actual = written * sizeof(struct BTDeviceInfo);
    io->iobt_Arg2 = total;
    return BT_OK;
}

/* ---- links -------------------------------------------------------------------------- */

static LONG h_connect(struct IOBTReq *io)
{
    bd_addr_t a;
    UBYTE bt;

    if (!req_addr(io, a, &bt))
        return BTERR_BADPARAM;
    REQ(io).io_Actual = 0;
    io->iobt_Handle = BT_NO_HANDLE;
    return core_conn_connect(a, bt, io->iobt_Arg1, JOB_USER, io);
}

static LONG h_disconnect(struct IOBTReq *io)
{
    bd_addr_t a;
    UBYTE bt;

    if (!req_addr(io, a, &bt))
        return BTERR_BADPARAM;
    REQ(io).io_Actual = 0;
    return core_conn_disconnect(a, bt, io->iobt_Arg1, io);
}

static LONG h_setdeviceconfig(struct IOBTReq *io)
{
    bd_addr_t a;
    UBYTE bt;
    struct BTDeviceConfig cfg;

    if (!req_addr(io, a, &bt))
        return BTERR_BADPARAM;
    if (!REQ(io).io_Data || REQ(io).io_Length < sizeof(cfg))
        return BTERR_BADPARAM;
    memcpy(&cfg, REQ(io).io_Data, sizeof(cfg));
    return core_rec_apply_config(a, bt, &cfg);
}

/* ---- abort ------------------------------------------------------------------------------ */

/* INQUIRY stops the search, PAIR ends the session, CONNECT cancels the job.
   UNPAIR and DISCONNECT cannot be undone: they complete normally. */
void core_cmd_abort(struct IOBTReq *io)
{
    switch (REQ(io).io_Command) {
    case BTCMD_INQUIRY:
        core_disc_stop(BTERR_ABORTED);
        break;
    case BTCMD_PAIR:
        core_pair_abort(BTERR_ABORTED);
        break;
    case BTCMD_CONNECT:
        core_conn_job_abort(io);
        break;
    default:
        break;
    }
}

const struct DevHandler core_dev_handlers[] = {
    { BTCMD_INQUIRY,         DHF_READY, h_inquiry,          core_cmd_abort },
    { BTCMD_CANCELINQUIRY,   0,         h_cancel_inquiry,   NULL },
    { BTCMD_PAIR,            DHF_READY, h_pair,             core_cmd_abort },
    { BTCMD_UNPAIR,          0,         h_unpair,           core_cmd_abort },
    { BTCMD_LISTPAIRED,      0,         h_listpaired,       NULL },
    { BTCMD_CONNECT,         DHF_READY, h_connect,          core_cmd_abort },
    { BTCMD_DISCONNECT,      DHF_READY, h_disconnect,       core_cmd_abort },
    { BTCMD_SETDEVICECONFIG, 0,         h_setdeviceconfig,  NULL },
    { BTCMD_PAIRREPLY,       0,         h_pairreply,        NULL },
    { 0, 0, NULL, NULL }
};
