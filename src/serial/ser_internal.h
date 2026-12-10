/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_SER_INTERNAL_H
#define BT_SER_INTERNAL_H

#include <exec/types.h>
#include <exec/lists.h>
#include <exec/io.h>

#include "btstack_defines.h"
#include "bluetooth.h"
#include "btstack_run_loop.h"
#include "classic/rfcomm.h"
#include "classic/sdp_client.h"
#include "classic/sdp_client_rfcomm.h"
#include "classic/spp_server.h"
#include "hci.h"

#include <devices/boingtooth.h>
#include "common/errors.h"
#include "common/log.h"
#include "device/dispatch.h"
#include "core/core.h"
#include "serial/ser.h"
#include "serial/ser_ring.h"

/*
 * Private to src/serial/ (boingtooth.device, BT task only). No locking: every
 * list and structure below is touched only on the BT task.
 *
 * Pending requests (listeners, reads, writes, waits) are linked through
 * io_Message.mn_Node: the request already left P7's port when a handler holds
 * it (DEV_HELD), so the node is free.
 */

#define SER_MAX_CHANNELS        8      /* 7 devices + 1: two ports to one device allowed */
#define SER_SPP_SERVER_CHANNEL  CORE_RFCOMM_CHANNEL_SPP   /* 1 */
#define SER_SPP_SERVICE_NAME    "BoingTooth Serial"
#define SER_SPP_UUID16          0x1101
#define SER_INITIAL_CREDITS     1      /* granted by BTstack before max_frame_size is known */
#define SER_MAX_CREDITS         32     /* cap on credits outstanding at the remote */
#define SER_CREDIT_BATCH        2      /* grant only in batches >= 2 (or when the remote has 0) */
#define SER_RXBUF_DEFAULT       16384
#define SER_RXBUF_MIN           2048
#define SER_RXBUF_MAX           65536
#define SER_TX_FRAME_MAX        1025   /* rfcomm.c outgoing buffer (1030) minus 5 */
#define SER_OPEN_TIMEOUT_MS     30000  /* default outgoing connect timeout (SDP + page + pairing) */
#define SER_PARK_TIMEOUT_MS     30000  /* incoming channel kept without an owner */
#define SER_DRAIN_TIMEOUT_MS    2000   /* RFCCLOSE waits this long for queued writes */
#define SER_LISTEN_TICK_MS      1000   /* shared timer that expires listen RFCOPENs */
#define SER_MAX_PARKED          2      /* incoming channels parked at once */
#define SER_NAME_LEN            32     /* = sizeof(ro_ServiceName) */
#define SER_SDP_RECORD_SIZE     150    /* SPP record buffer, as BTstack's spp_counter.c */
#define SER_LINE_NONE           0xFF   /* line_out_pending: nothing to send */
#define SER_MS_MASK_OUT         (BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_IC | BTRFC_MS_DV)
#define SER_MS_MASK_IN          (BTRFC_MS_FC | BTRFC_MS_RTC | BTRFC_MS_RTR | BTRFC_MS_IC | BTRFC_MS_DV)
#define SER_MSC_EA              0x01   /* MSC extension bit, added when sending */

/* Services (second cycle, P5 section 16). SerChannel.service; 0 = SPP so that
   zeroed slots stay SPP. Channel 4 / FTP is reserved, not implemented. */
#define SER_SVC_SPP             0
#define SER_SVC_OPP             1
#define SER_OPP_SERVER_CHANNEL  CORE_RFCOMM_CHANNEL_OPP   /* 3 */
#define SER_OPP_UUID16          0x1105
#define SER_OPP_SERVICE_NAME    "BoingTooth Object Push"
#define SER_OPP_VERSION         0x0101 /* OPP 1.1: GOEP 1.1 over RFCOMM, no L2CAP PSM */
#define SER_COD_OBJECT_TRANSFER 0x00100000UL

/*
 * Handles are 16 bits (iobt_Handle, BT_NO_HANDLE = 0xFFFF): generation in the
 * high byte (1..254, never 0 or 255), slot + 1 (1..8) in the low byte, so a
 * valid handle is never 0 or BT_NO_HANDLE.
 */
#define SER_HANDLE_GEN_MAX      0xFE
#define SER_HANDLE_MAKE(gen, slot)  ((UWORD)((((UWORD)(gen)) << 8) | ((UWORD)(slot) + 1)))
#define SER_HANDLE_SLOT(h)          ((LONG)((h) & 0xFF) - 1)
#define SER_HANDLE_GEN(h)           ((UBYTE)((h) >> 8))

enum SerChanState {
    SER_CS_FREE = 0,
    SER_CS_SDP_WAIT,      /* registered with sdp_client_register_query_callback */
    SER_CS_SDP_QUERY,     /* our SDP query is running */
    SER_CS_CONNECTING,    /* rfcomm_create_channel_with_initial_credits issued */
    SER_CS_ACCEPTING,     /* incoming: rfcomm_accept_connection issued */
    SER_CS_OPEN,          /* data flows; owner may be NULL ("parked") */
    SER_CS_DRAINING,      /* RFCCLOSE: sending queued writes before disconnect */
    SER_CS_CLOSING,       /* rfcomm_disconnect issued, waiting for RFCOMM_EVENT_CHANNEL_CLOSED */
    SER_CS_CLOSED,        /* link gone, handle still held by its owner */
    SER_CS_ZOMBIE         /* no owner, waiting for a BTstack callback before FREE */
};

struct SerChannel {
    enum SerChanState state;
    UBYTE    slot;                 /* index in the table */
    UBYTE    gen;                  /* generation, part of the handle, 1..SER_HANDLE_GEN_MAX */
    UWORD    handle;               /* SER_HANDLE_MAKE(gen, slot) */
    APTR     owner;                /* P7 opener identity (dev_opener); NULL = parked / ownerless */
    bd_addr_t addr;
    UBYTE    server_channel;       /* remote (outgoing) or ours (incoming) */
    UBYTE    incoming;             /* 1 = accepted from our SPP server */
    UWORD    rfcomm_cid;           /* 0 until known */
    UWORD    max_frame;            /* from RFCOMM_EVENT_CHANNEL_OPENED */
    UWORD    uuid16;               /* outgoing SDP search; 0 if uuid128 is used */
    UBYTE    uuid128[16];
    UBYTE    use_uuid128;
    char     service_name[SER_NAME_LEN];  /* from SDP or "" */

    struct SerRing rx;             /* received bytes not yet read */
    UBYTE    credits_out;          /* credits the remote still holds (our accounting) */
    UBYTE    rx_paused;            /* BTRFCP_RXPAUSE: grant no credits */
    UBYTE    can_send_requested;   /* rfcomm_request_can_send_now_event outstanding */
    UBYTE    service;              /* SER_SVC_* */

    UBYTE    modem_out;            /* our MSC signals (BTRFC_MS_*) */
    UBYTE    modem_in;             /* last remote MSC */
    UBYTE    line_in;              /* sticky remote RLS bits + local overrun; cleared on report */
    UBYTE    line_out_pending;     /* RLS to send when BTstack is free (SER_LINE_NONE = none) */
    struct BTRfcPortCfg peer_cfg;  /* last RPN seen (either direction) */
    UWORD    seq;                  /* change sequence for BTRFCP_WAIT, never 0 */
    UWORD    pad1;

    struct List reads;             /* pending CMD_READ (IOBTReq) */
    struct List writes;            /* pending CMD_WRITE; the head may be partly sent */
    struct List waits;             /* pending RFCSETPARAMS with BTRFCP_WAIT */
    struct IOBTReq *open_req;      /* pending RFCOPEN (outgoing or adopted listen) */
    struct IOBTReq *close_req;     /* pending RFCCLOSE */
    ULONG    tx_offset;            /* bytes of the head write already sent */
    ULONG    rx_bytes, tx_bytes;   /* counters for status and INFO */

    btstack_timer_source_t timer;  /* open / park / drain timeout */
    UBYTE    timer_on;
    UBYTE    pad2[3];
    btstack_context_callback_registration_t sdp_reg;  /* must stay valid while queued */
    BTErr    close_reason;
};

struct SerGlobals {
    struct SerChannel chan[SER_MAX_CHANNELS];
    struct List       listeners;       /* pending RFCOPEN with BTRFCF_LISTEN */
    struct SerChannel *sdp_active;     /* the slot whose SDP query runs (BTstack runs one at a time) */
    struct SerChannel *creating;       /* slot inside rfcomm_create_channel (event-order safety) */
    btstack_timer_source_t listen_timer;   /* SER_LISTEN_TICK_MS, armed only while deadlines exist */
    UBYTE  listen_timer_on;
    UBYTE  sdp_found_channel;          /* first RFCOMM channel seen in the current query */
    UBYTE  next_gen;                   /* 1..SER_HANDLE_GEN_MAX, wraps */
    UBYTE  service_registered;
    UBYTE  sdp_record[SER_SDP_RECORD_SIZE];   /* scratch for the SPP and OPP records */
    APTR   opp_owner;                  /* claimer of the OPP channel; NULL = not claimed */
    UBYTE  opp_registered;             /* RFCOMM service 3 registered */
    UBYTE  opp_pad[3];
};

extern struct SerGlobals ser_g;
extern const struct CoreProfile ser_spp_profile;
extern const struct CoreProfile ser_opp_profile;

/* ---- ser_channel.c: table, handles, packet handler, rx/tx ---------------- */

/* The single BTstack handler of every P5 channel and of the SPP service. */
void  ser_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
BTErr ser_map_status(uint8_t status);            /* BTstack status -> BTERR_*; logs the raw value */

struct SerChannel *ser_chan_alloc(void);         /* NULL if no slot free */
void  ser_chan_free(struct SerChannel *ch);      /* frees ring, removes timer, state FREE */
struct SerChannel *ser_chan_by_handle(UWORD handle, const void *opener);  /* NULL: bad tag/slot/gen/owner */
struct SerChannel *ser_chan_by_cid(UWORD cid);
UBYTE ser_chan_public_state(const struct SerChannel *ch);   /* BTRFC_STATE_* */

void  ser_chan_finish(struct SerChannel *ch, BTErr reason);
void  ser_chan_disconnect(struct SerChannel *ch);           /* -> CLOSING (rfcomm_disconnect) */
void  ser_chan_cancel(struct SerChannel *ch, BTErr reason); /* abort of a connecting/accepting channel */
void  ser_chan_changed(struct SerChannel *ch);              /* seq++, completes waits */
void  ser_chan_timer_start(struct SerChannel *ch, ULONG ms);
void  ser_chan_timer_stop(struct SerChannel *ch);

void  ser_on_opened(const uint8_t *packet);
void  ser_on_closed(struct SerChannel *ch);
void  ser_on_data(struct SerChannel *ch, const UBYTE *data, UWORD len);
void  ser_chan_grant_credits(struct SerChannel *ch);
void  ser_chan_kick_tx(struct SerChannel *ch);
void  ser_chan_send_frame(struct SerChannel *ch);
void  ser_chan_complete_reads(struct SerChannel *ch);       /* serve pending reads from the ring */

/* RPN event -> public structure (uses rfcomm_event_port_configuration_get_*). */
void  ser_rpn_to_cfg(const uint8_t *packet, struct BTRfcPortCfg *cfg);

/* Public events (BTEV_RFC_STATE, BTEV_RFC_INCOMING). */
void  ser_post_state(const struct SerChannel *ch, UBYTE state, BTErr reason);
void  ser_post_incoming(const struct SerChannel *ch);

/*
 * Completion of requests. Every P5 completion goes through ser_reply(): BTstack
 * may call back into ser_packet_handler() while a handler is still running
 * (rfcomm_request_can_send_now_event, the SDP query registration), and a
 * handler must not dev_reply() its own request and then return DEV_HELD.
 * ser_cur_begin()/ser_cur_end() bracket each command handler: a reply issued
 * for the request being handled is turned into the handler's return value.
 */
void  ser_reply(struct IOBTReq *io, BTErr err);
void  ser_cur_begin(struct IOBTReq *io);
LONG  ser_cur_end(LONG r);

/* Hands the open reply (handle, peer, channel data) to the owner of a channel
   that is OPEN with open_req set, stops its timer and posts BTEV_RFC_STATE. */
void  ser_chan_complete_open(struct SerChannel *ch);

/* ---- ser_spp.c: SPP server, incoming policy, outgoing connect ------------ */

BTErr ser_spp_init(void);                        /* registers the RFCOMM service and the profile */
void  ser_spp_shutdown(void);                    /* rfcomm_unregister_service */
void  ser_spp_on_incoming(const UBYTE *packet);  /* RFCOMM_EVENT_INCOMING_CONNECTION */
BTErr ser_spp_connect(struct SerChannel *ch);    /* SDP query or direct connect */
UWORD ser_spp_create_sdp_record(UBYTE *buffer, UWORD size, UBYTE index, ULONG record_handle);
BTErr ser_spp_profile_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf);
void  ser_spp_profile_disconnect(const bd_addr_t addr, UBYTE addr_type);
struct SerChannel *ser_spp_find_parked(const bd_addr_t addr);   /* OPEN, ownerless, matching */
UBYTE ser_spp_parked_count(void);

/* ---- ser_obex.c: OBEX server channels (OPP), claims, service helpers ----- */

BTErr ser_obex_init(void);                       /* RFCOMM service 3 + OPP profile (disabled) */
void  ser_obex_shutdown(void);                   /* unregisters service 3, drops the claim */
LONG  ser_cmd_service(struct IOBTReq *io);       /* BTCMD_RFCSERVICE, never held */
void  ser_obex_opener_gone(APTR opener);         /* releases the claim if opener owns it */
APTR  ser_obex_owner(void);                      /* NULL = OPP not claimed */
UBYTE ser_service_of_channel(UBYTE server_channel);  /* 3 -> OPP, else SPP */
UBYTE ser_service_of_uuid(UWORD uuid16);         /* 0x1105 -> OPP, else SPP */
const struct CoreProfile *ser_profile_of(UBYTE svc);
UBYTE ser_profb_of(UBYTE svc);                   /* BTPROFB_SPP / BTPROFB_OPP */
UWORD ser_opp_create_sdp_record(UBYTE *buffer, UWORD size, UBYTE index, ULONG record_handle);
BTErr ser_obex_profile_connect(const bd_addr_t addr, UBYTE addr_type, ULONG connf);
void  ser_opp_profile_disconnect(const bd_addr_t addr, UBYTE addr_type);

/* ---- ser_cmd.c: command handlers, listeners ------------------------------ */

LONG  ser_cmd_open(struct IOBTReq *io);          /* BTCMD_RFCOPEN */
LONG  ser_cmd_close(struct IOBTReq *io);         /* BTCMD_RFCCLOSE */
LONG  ser_cmd_setparams(struct IOBTReq *io);     /* BTCMD_RFCSETPARAMS */
LONG  ser_cmd_read(struct IOBTReq *io);          /* CMD_READ */
LONG  ser_cmd_write(struct IOBTReq *io);         /* CMD_WRITE */
void  ser_cmd_abort(struct IOBTReq *io);         /* dh_Abort of every entry */

void  ser_fill_status(struct SerChannel *ch, struct BTRfcParams *rp);

/* Listeners of our server channel server_channel (ro_Channel with
   BTRFCF_SERVER, else 1); exact address first, then BTRFCF_ANYADDR. */
struct IOBTReq *ser_cmd_find_listener(const bd_addr_t addr, UBYTE server_channel);  /* removes nothing */
void  ser_cmd_listener_remove(struct IOBTReq *io);
void  ser_cmd_listener_tick(void);               /* expires listeners past ro_Deadline */

#endif /* BT_SER_INTERNAL_H */
