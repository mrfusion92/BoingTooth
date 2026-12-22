/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_AUDIO_AUD_INTERNAL_H
#define BT_AUDIO_AUD_INTERNAL_H

#include <exec/types.h>
#include <exec/lists.h>
#include <devices/boingtooth.h>

#include "bluetooth.h"
#include "btstack_run_loop.h"
#include "hci.h"
#include "classic/a2dp_source.h"
#include "classic/avrcp.h"
#include "classic/hfp.h"
#include "classic/hfp_ag.h"

#include "common/compiler.h"
#include "common/errors.h"
#include "common/log.h"
#include "device/dispatch.h"
#include "core/core.h"
#include "port/port.h"
#include "audio/audio.h"

/*
 * Structures and functions shared by the aud_*.c files. Private to
 * src/audio/: no other package includes this header.
 *
 * All state is static and sized at load time; nothing is allocated on the
 * BT task while streaming. IOBTReq objects held by this package are linked
 * through io_Message.mn_Node (P7's dispatch does not touch a held request
 * until dev_reply()).
 */

#define AUD_OP_BCM_ACL_PRIORITY 0xFC57 /* Broadcom Write_High_Priority_Connection */

#define AUD_LOG(level, ...)  BT_LOG((level), BTMOD_AUD, __VA_ARGS__)

/* ---------------------------------------------------------------------- */
/* Constants                                                                */
/* ---------------------------------------------------------------------- */

#define AUD_A2DP_QUEUE_MAX     8      /* chunks queued in the device */
#define AUD_A2DP_LATE_CHUNKS   4      /* queue empty for this many chunks of time = underrun */
#define AUD_A2DP_CATCHUP_MS    300    /* real-time credit kept over a radio stall, sent as a burst after it */
#define AUD_A2DP_TICK_MS       5      /* pacing timer period */
#define AUD_A2DP_CONGEST_MS    40     /* send request outstanding longer than this = congested */
#define AUD_A2DP_PRIO_RETRY_MS 20     /* HCI busy: try the link priority command again */
#define AUD_A2DP_CONGEST_Q     4      /* queued chunks above this = congested */
#define AUD_SBC_SAMPLES_FRAME  128    /* PCM frames in one SBC frame (16 blocks x 8 subbands) */
#define AUD_HFP_TX_RING        1024   /* bytes, power of two */
#define AUD_HFP_RX_RING        2048   /* bytes of records, power of two */
#define AUD_IDLE_SUSPEND_MS    0      /* the driver decides idle suspend; the device suspends only on request */

/* Timeouts, ms */
#define AUD_A2DP_CONNECT_MS    15000  /* establish stream */
#define AUD_A2DP_CTRL_MS       3000   /* START / SUSPEND answer */
#define AUD_AVRCP_DELAY_MS     2000   /* connect AVRCP if the sink did not */
#define AUD_HFP_OPEN_MS        10000  /* whole STREAMOPEN of an HFP stream */
#define AUD_HFP_A2DP_WAIT_MS   1000   /* wait for A2DP to suspend before SCO setup */
#define AUD_HFP_VR_WATCH_MS    2000   /* audio released this soon after setup: try voice recognition */
#define AUD_HFP_VR_RELEASE_MS  1000   /* headset-initiated VR with no handle: release audio after this */

/* A2DP bandwidth budget (design 6.1). UART baud below the minimum: STREAMOPEN
   of A2DP fails with BTERR_LIMIT. */
#define AUD_MIN_BAUD           460800UL
#define AUD_BP_ABS_MAX         53     /* A2DP "high quality" at 44.1 kHz */
#define AUD_BP_ABS_MAX_48K     51     /* high quality at 48 kHz */
#define AUD_BP_STANDARD        35     /* BTAQ_STANDARD cap */
#define AUD_BP_LOW             24     /* BTAQ_LOW cap */
#define AUD_BP_MIN_CAPS        2      /* minimum bitpool advertised in the SBC capabilities */
#define AUD_OVERHEAD_PERMILLE  1030   /* media packet overhead: 3 % */

/* HFP */
#define AUD_HFP_AG_FEATURES \
    ((1UL << HFP_AGSF_ESCO_S4) | (1UL << HFP_AGSF_CODEC_NEGOTIATION) | \
     (1UL << HFP_AGSF_HF_INDICATORS) | \
     (1UL << HFP_AGSF_EXTENDED_ERROR_RESULT_CODES) | \
     (1UL << HFP_AGSF_VOICE_RECOGNITION_FUNCTION))
#define AUD_HFP_SCO_VOICE_SETTING  0x0060   /* 16-bit linear, 2's complement, transparent */
#define AUD_HFP_N_AG_INDICATORS    7
#define AUD_HFP_N_HF_INDICATORS    2        /* 1 enhanced safety, 2 battery level */
#define AUD_HF_IND_BATTERY         2

/* Stream slots */
#define AUD_SLOT_A2DP          0
#define AUD_SLOT_HFP           1
#define AUD_NUM_SLOTS          2

/* Handle = (generation << 8) | slot; the generation is 8 bits, never 0xFF
   in a way that makes the handle equal BT_NO_HANDLE (0xFFFF is skipped). */
#define AUD_HANDLE(gen, slot)  ((UWORD)((((UWORD)(gen) & 0xFF) << 8) | (UBYTE)(slot)))
#define AUD_HANDLE_SLOT(h)     ((UBYTE)((h) & 0xFF))
#define AUD_HANDLE_GEN(h)      ((UBYTE)(((h) >> 8) & 0xFF))

/* Requests are linked through the Node of the Exec message, which sits at
   offset 0 of IOBTReq (iobt_Req.io_Message.mn_Node). */
#define AUD_REQ_NODE(io)       ((struct MinNode *)&(io)->iobt_Req.io_Message.mn_Node)
#define AUD_NODE_REQ(n)        ((struct IOBTReq *)(n))

/* ---------------------------------------------------------------------- */
/* States and flags                                                         */
/* ---------------------------------------------------------------------- */

enum AudA2dpState {
    A2S_IDLE, A2S_CONNECTING, A2S_CONFIGURED, A2S_STARTING, A2S_STREAMING,
    A2S_SUSPENDING, A2S_RECONFIGURING, A2S_RELEASING
};

enum AudHfpState {
    HFS_IDLE, HFS_SLC_CONNECTING, HFS_SLC_UP, HFS_WAIT_A2DP_SUSPEND,
    HFS_AUDIO_CONNECTING, HFS_AUDIO_ON, HFS_AUDIO_RELEASING, HFS_SLC_RELEASING
};

/* AudA2dp.flags */
#define A2F_PREEMPTED          0x01   /* suspended because HFP audio is active on the device */
#define A2F_REMOTE_SUSPENDED   0x02   /* the sink suspended the stream */
#define A2F_RESUME_AFTER_HFP   0x04   /* restart when the HFP audio connection ends */
#define A2F_SEND_REQUESTED     0x08   /* a can-send-now request is outstanding */
#define A2F_RECONF_WANTED      0x10   /* a rate change is waiting for the stream to be idle */
#define A2F_MARKER_NEXT        0x20   /* the next media packet gets the RTP marker bit */
#define A2F_SUSPEND_AT_START   0x40   /* handle closed while starting: suspend when STREAM_STARTED arrives */

/* AudHfp.flags */
#define HFF_FORCE_CVSD         0x01   /* CVSD only until the handle closes */
#define HFF_VR_FALLBACK_TRIED  0x02   /* voice recognition already used to open the microphone */
#define HFF_TX_WAIT            0x04   /* a SCO can-send-now request is outstanding */
#define HFF_VR_HEADSET         0x08   /* voice recognition started by the headset, no handle open */
#define HFF_RETRIED            0x10   /* audio connection retried once after a failure */

/* ---------------------------------------------------------------------- */
/* Data                                                                     */
/* ---------------------------------------------------------------------- */

#define AUD_VOLUME_FULL        127    /* also what we assume of a sink without absolute volume */
#define AUD_VOLUME_NONE        0xFF
#define AUD_VOLUME_RETRY_MS    50

struct AudA2dp {
    UBYTE            state;            /* AudA2dpState */
    UBYTE            flags;            /* A2F_* */
    uint16_t         a2dp_cid;
    uint8_t          local_seid, remote_seid;
    bd_addr_t        addr;
    hci_con_handle_t acl;
    /* negotiated SBC configuration (channel mode as BTSBC_*) */
    uint32_t         rate;
    uint8_t          channel_mode, blocks, subbands, allocation, min_bp, max_bp;
    uint8_t          start_bp, frames_per_chunk;
    uint16_t         max_payload;      /* a2dp_max_media_payload_size() */
    /* pacing */
    btstack_timer_source_t tick;
    uint32_t         last_ms;
    uint32_t         credit;           /* real-time credit in PCM sample frames */
    uint32_t         credit_frac;      /* remainder, sample frames * 1000 */
    uint32_t         empty_ms;         /* time the queue has been empty */
    uint32_t         rtp_ts;
    uint32_t         send_req_ms;      /* time of the outstanding can-send-now request */
    struct MinList   writeq;           /* queued STREAMWRITE IOBTReqs */
    uint16_t         queued_samples;
    uint8_t          queued_chunks;
    ULONG            status_bits;      /* BTWS_* accumulated until the next reply */
    /* AVRCP */
    uint16_t         avrcp_cid;
    uint8_t          abs_volume_supported;   /* the sink has told its volume */
    uint8_t          volume;           /* 0..127; AUD_VOLUME_FULL while not supported */
    uint8_t          volume_sink;      /* last value confirmed by the sink */
    uint8_t          volume_want;      /* set by a user or program, not sent yet; AUD_VOLUME_NONE */
    btstack_timer_source_t volume_timer;   /* AVRCP was busy: try again */
    btstack_timer_source_t avrcp_connect_timer;
    uint16_t         delay_100us;
    uint8_t          delay_reporting;  /* sink supports delay reports */
    /* statistics */
    ULONG            packets_sent, underruns, drops, congestion;
    uint32_t         req_since_ms;     /* first request for the chunk at the head */
    uint32_t         wait_max_ms;      /* longest wait for the controller since the last report */
    /* radio priority of the link (Broadcom) */
    hci_con_handle_t prio_handle;
    uint8_t          prio_want;        /* 1 while streaming */
    btstack_timer_source_t prio_timer; /* HCI was busy: try again */
    /* pending control (START / SUSPEND waiting for AVDTP) */
    struct IOBTReq  *ctrl_pending;
    btstack_timer_source_t ctrl_timer;
    btstack_timer_source_t open_timer; /* establish-stream timeout */
};

struct AudHfp {
    UBYTE            state;            /* AudHfpState */
    UBYTE            codec;            /* BTCODEC_CVSD / BTCODEC_MSBC */
    UBYTE            flags;            /* HFF_* */
    bd_addr_t        addr;
    hci_con_handle_t acl, sco;
    uint16_t         sco_payload;      /* bytes per SCO packet */
    uint8_t          spk_gain, mic_gain;   /* 0..15 */
    UBYTE            tx[AUD_HFP_TX_RING];
    uint16_t         tx_rd, tx_wr;
    UBYTE            rx[AUD_HFP_RX_RING];
    uint16_t         rx_rd, rx_wr;
    struct MinList   readq, writeq;
    btstack_timer_source_t timer;      /* open timeout, VR fallback, A2DP suspend wait */
    uint32_t         established_ms;   /* time the SCO connection came up */
    ULONG            sco_rx, sco_tx, sco_rx_bad, overruns;
};

struct AudStream {
    UBYTE            kind;             /* BTSTREAM_* or 0 = free */
    UBYTE            state;            /* BTSS_* */
    UBYTE            gen;              /* generation for handle validation */
    UBYTE            open_flags;       /* BTSOF_* of the pending/last open */
    UWORD            handle;           /* AUD_HANDLE(gen, slot) */
    UWORD            last_volume_reported;
    ULONG            pref_rate;
    APTR             opener;           /* dev_opener() of the STREAMOPEN */
    struct IOBTReq  *open_req;         /* pending STREAMOPEN */
    struct MinList   waitq;            /* pending WAITSTATE (STREAMCTRL) */
};

extern struct AudA2dp   aud_a2dp;
extern struct AudHfp    aud_hfp;
extern struct AudStream aud_streams[AUD_NUM_SLOTS];   /* slot 0 = A2DP, slot 1 = HFP */

/* ---------------------------------------------------------------------- */
/* aud_main.c                                                               */
/* ---------------------------------------------------------------------- */

/* Profiles registered with P3 (core_register_profile): A2DP (+ AVRCP target
   and controller records, indices 0..2) and HFP AG. */
extern const struct CoreProfile aud_profile_a2dp;
extern const struct CoreProfile aud_profile_hfp;

/* Resolves the device for a stream: all-zero address -> (1) the device with
   A2DP signaling (or HFP SLC) up, (2) the record flagged BTDCF_AUDIO_DEFAULT,
   (3) core_find_audio_device(). BTERR_NOTFOUND if none. *connected = TRUE if
   the profile is already connected. */
BTErr aud_resolve_device(UBYTE kind, const UBYTE addr_in[6], bd_addr_t out,
                         BOOL *connected);

/* Event helpers (dev_event_init + dev_post_event). */
void  aud_post_stream_state(UBYTE slot, BTErr reason);
void  aud_post_volume(UBYTE slot, UBYTE what, UBYTE value, UBYTE max);
void  aud_post_avrcp_key(const bd_addr_t addr, UBYTE op, UBYTE pressed);
void  aud_post_hfp_action(const bd_addr_t addr, UBYTE what, UBYTE arg);
void  aud_post_battery(const bd_addr_t addr, UBYTE percent, UBYTE source);

/* ---------------------------------------------------------------------- */
/* aud_a2dp.c                                                               */
/* ---------------------------------------------------------------------- */

void  aud_a2dp_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
uint8_t aud_a2dp_validate_config(const avdtp_stream_endpoint_t *ep, const uint8_t *ev,
                                 uint16_t size);

void  aud_a2dp_init_state(void);                 /* aud_init: lists, timers, SBC capabilities */
void  aud_a2dp_shutdown(void);

/* Start/suspend/open on behalf of a STREAMOPEN/STREAMCTRL request. */
BTErr aud_a2dp_open(struct AudStream *s, const bd_addr_t addr, UBYTE flags, ULONG pref_rate);
BTErr aud_a2dp_start(struct IOBTReq *io);        /* BT_OK, DEV_HELD or error */
BTErr aud_a2dp_suspend(struct IOBTReq *io);
void  aud_a2dp_write(struct IOBTReq *io);        /* replies itself */
void  aud_a2dp_flush(BTErr err);                 /* replies every queued write */
void  aud_a2dp_abort(struct IOBTReq *io);        /* removes from writeq / ctrl_pending, replies */
void  aud_a2dp_close(void);                      /* handle closed: stop pacing, keep the link */

/* Bitpool cap from the UART baud and bc_AudioQuality; writes the capability
   byte. Called at init, on a PORT_NOTE_BAUD notification and from
   aud_config_changed(). Returns the cap (0 = bandwidth too low for A2DP). */
UBYTE aud_a2dp_update_caps(void);
UBYTE aud_a2dp_bitpool_cap(ULONG baud, UBYTE quality, ULONG rate);

void  aud_a2dp_set_volume(UBYTE v);              /* 0..127, set by a user or program */
void  aud_a2dp_preempt(BOOL on);                 /* used by HFP */
void  aud_a2dp_log_stats(void);                  /* BTSCTL_REPORTSTATS: the device side */
void  aud_a2dp_link_lost(void);                  /* ACL gone */
void  aud_a2dp_fill_info(struct AudInfo *out);

/* ---------------------------------------------------------------------- */
/* aud_avrcp.c                                                              */
/* ---------------------------------------------------------------------- */

void  aud_avrcp_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
void  aud_avrcp_target_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
void  aud_avrcp_controller_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
void  aud_avrcp_set_status(avrcp_playback_status_t status);
void  aud_avrcp_connect(const bd_addr_t addr);   /* AVRCP towards the A2DP sink */
void  aud_avrcp_shutdown(void);
void  aud_avrcp_volume_send(void);               /* sends volume_want, now or when AVRCP is free */
void  aud_avrcp_volume_reset(void);              /* the sink is gone: nothing known, nothing wanted */

/* ---------------------------------------------------------------------- */
/* aud_hfp.c                                                                */
/* ---------------------------------------------------------------------- */

void  aud_hfp_init_state(void);
void  aud_hfp_shutdown(void);

BTErr aud_hfp_open(struct AudStream *s, const bd_addr_t addr, UBYTE flags);
void  aud_hfp_packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
void  aud_hfp_sco_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size);
void  aud_hfp_send_sco(hci_con_handle_t sco);    /* on HCI_EVENT_SCO_CAN_SEND_NOW */
void  aud_hfp_write(struct IOBTReq *io);         /* replies itself */
void  aud_hfp_read(struct IOBTReq *io);          /* replies itself */
void  aud_hfp_close(void);
void  aud_hfp_abort(struct IOBTReq *io);
void  aud_hfp_set_gain(UBYTE spk, UBYTE mic);
void  aud_hfp_force_cvsd(void);
void  aud_hfp_update_codecs(void);               /* hfp_ag_init_codecs from bc_Wideband and the chip */
void  aud_hfp_link_lost(void);
void  aud_hfp_fill_info(struct AudInfo *out);

/* ---------------------------------------------------------------------- */
/* aud_stream.c                                                             */
/* ---------------------------------------------------------------------- */

/* Handlers of aud_dev_handlers[]; every one holds requests only through
   aud_abort() as dh_Abort. */
LONG  aud_cmd_open(struct IOBTReq *io);
LONG  aud_cmd_write(struct IOBTReq *io);
LONG  aud_cmd_read(struct IOBTReq *io);
LONG  aud_cmd_ctrl(struct IOBTReq *io);
LONG  aud_cmd_close(struct IOBTReq *io);
LONG  aud_cmd_volume(struct IOBTReq *io);        /* BTCMD_VOLUME, never held */
void  aud_abort(struct IOBTReq *io);

/* Updates the state, completes WAITSTATE requests of the slot, posts
   BTEV_STREAM_STATE (reason = BTErr of a loss, or BT_OK). */
void  aud_stream_set_state(UBYTE slot, UBYTE state, BTErr reason);
void  aud_stream_wake_waiters(UBYTE slot);       /* volume changed: complete WAITSTATE */
void  aud_stream_link_lost(hci_con_handle_t acl);
void  aud_stream_close_all(BTErr err);
struct AudStream *aud_stream_by_handle(UWORD handle);   /* NULL if stale */
void  aud_stream_complete_open(UBYTE slot, BTErr err);  /* replies the pending STREAMOPEN */

/* Request list helpers (FIFO, linked through AUD_REQ_NODE). */
void  aud_req_add_tail(struct MinList *l, struct IOBTReq *io);
void  aud_req_remove(struct IOBTReq *io);
struct IOBTReq *aud_req_head(struct MinList *l);          /* NULL if empty */
struct IOBTReq *aud_req_rem_head(struct MinList *l);      /* NULL if empty */

#endif /* BT_AUDIO_AUD_INTERNAL_H */
