/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BTA_INTERNAL_H
#define BTA_INTERNAL_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/semaphores.h>
#include <exec/execbase.h>
#include <exec/tasks.h>
#include <exec/ports.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>

/* AHI SDK (Bebbo's toolchain, "make sdk=ahi"): AHI constants and structures
   come only from these headers. */
#include <devices/ahi.h>
#include <libraries/ahi_sub.h>

#include <devices/boingtooth.h>

#include "common/compiler.h"
#include "common/config.h"
#include "common/errors.h"

/* BTstack codec files (never modified). */
#include "classic/btstack_sbc.h"
#include "classic/btstack_sbc_bluedroid.h"
#include "classic/btstack_cvsd_plc.h"
#include "classic/hfp_codec.h"

/*
 * boingtooth.audio, the AHI driver (P6, prefix bta_). Private structures and
 * functions shared by the bta_*.c files. The driver is a separate binary:
 * it keeps its own library bases and does not include boingtooth.device's
 * headers other than the public one.
 *
 * Threading: AHIsub_* functions run in the caller's context (AHI, possibly an
 * interrupt for Update/HardwareControl) and only set flags and Signal() the
 * driver task. Everything else - the device I/O, the codecs, the AHI hooks -
 * runs on the driver task. Floating point (PLC, decoder) is used on the task
 * only, never in an interrupt.
 */

/* ---------------------------------------------------------------------- */
/* Constants                                                                */
/* ---------------------------------------------------------------------- */

#define BTA_LIB_NAME         "boingtooth.audio"
#define BTA_LIB_VERSION      4            /* the AHI version whose features are used (PreTimer/PostTimer) */
#define BTA_LIB_REVISION     BT_REVISION  /* build number, from common/config.h via the build */
#define BTA_UTILITY_VERSION  37
#define BTA_TASK_NAME        "boingtooth.audio"
#define BTA_TASK_PRI         5
#define BTA_TASK_STACK       16384

/* AHI mode IDs (the upper word 0x0B70 is a project choice, to be confirmed
   with the AHI maintainers before release). The mode file defines the same. */
#define BTA_AUDIO_ID_HIFI    0x0B700001UL   /* "BoingTooth:HiFi 16 bit stereo++" */
#define BTA_AUDIO_ID_16BIT   0x0B700002UL   /* "BoingTooth:16 bit stereo++" */

/* Supported mixing rates (AHIDB_Frequencies table), ascending. */
#define BTA_NUM_RATES        7
extern const ULONG bta_rates[BTA_NUM_RATES];   /* 8000 .. 48000 */

#define BTA_NUM_CHUNKS       4        /* A2DP chunk buffers */
#define BTA_CHUNKS_MAX_OUT   3        /* chunks outstanding at the device */
#define BTA_CHUNK_DATA_MAX   1024     /* SBC bytes per chunk buffer */
#define BTA_NUM_SCO          3        /* SCO RX and TX buffers each */
#define BTA_SCO_BUF_SIZE     512
#define BTA_REC_FRAMES       2048     /* record buffer, sample frames */
#define BTA_REC_DELIVER      512      /* deliver to SamplerFunc at this many frames */
#define BTA_FIFO_FRAMES      4096     /* PCM FIFO, stereo sample frames at MixFreq */
#define BTA_NULL_PERIOD_MS   20       /* null sink and silence pacing */
#define BTA_IDLE_SUSPEND_MS  5000     /* playback stopped this long: BTSCTL_SUSPEND */
#define BTA_STATS_PERIOD_MS  10000    /* BTSCTL_REPORTSTATS period */
#define BTA_HFP_RETRY_MS     10000    /* retry of a failed HFP open while recording */
#define BTA_BP_MIN_FLOOR     18       /* driver's lowest bitpool */
#define BTA_BP_DOWN_STEP     4
#define BTA_BP_UP_STEP       2
#define BTA_BP_DOWN_MIN_MS   1000     /* at most one reduction per second */
#define BTA_BP_UP_AFTER_MS   5000     /* no congestion this long: raise again */
#define BTA_MSBC_CHECK_MS    2000     /* quality check window after mSBC starts */
#define BTA_MSBC_BAD_PERCENT 90       /* more bad frames than this: BTSCTL_FORCECVSD */
#define BTA_MAX_RECORD_SAMPLES 2048   /* AHIDB_MaxRecordSamples */
#define BTA_MSBC_FRAME_SAMPLES 120    /* PCM samples per mSBC frame */
#define BTA_MSBC_FRAME_BYTES   60     /* H2-framed mSBC frame on HCI */

/* BtaDriver.req_flags: set by AHIsub_* (any context), consumed by the task. */
#define BTA_REQ_PLAY_ON      0x0001
#define BTA_REQ_PLAY_OFF     0x0002
#define BTA_REQ_REC_ON       0x0004
#define BTA_REQ_REC_OFF      0x0008
#define BTA_REQ_UPDATE       0x0010
#define BTA_REQ_VOLUME       0x0020
#define BTA_REQ_GAIN         0x0040
#define BTA_REQ_QUIT         0x0080

/* ---------------------------------------------------------------------- */
/* Types                                                                    */
/* ---------------------------------------------------------------------- */

enum BtaRoute  { BR_NULL, BR_A2DP, BR_HFP };    /* where playback goes now */

enum BtaDevState {
    BD_OFFLINE, BD_OPENING, BD_WAITING, BD_OPEN, BD_STARTING, BD_STREAMING,
    BD_SUSPENDED, BD_PREEMPTED
};

/* Library base. */
struct BTALibBase {
    struct Library          lib;
    BPTR                    seglist;
    struct ExecBase        *sys;
    struct Library         *utility;
    struct SignalSemaphore  lock;
    UBYTE                   alloc_count;     /* 0 or 1: one AllocAudio at a time */
    UBYTE                   pad[3];
};

/* Resampler: linear interpolation, 16.16 step, optional low-pass before it
   when downsampling (biquad, Q14 coefficients, cutoff 0.45 x out rate). */
struct BtaResampler {
    ULONG  in_rate, out_rate;
    ULONG  step;                 /* in/out, 16.16 fixed point */
    ULONG  phase;                /* 16.16 position inside the current input pair */
    UBYTE  channels;             /* 1 or 2 */
    UBYTE  identity;             /* in == out and no filter: plain copy */
    UBYTE  lowpass;
    UBYTE  primed;               /* 'last' holds a real sample */
    WORD   last[2];              /* previous input frame */
    LONG   b0, b1, b2, a1, a2;   /* Q14 */
    LONG   z1[2], z2[2];         /* filter state per channel */
};

struct BtaChunkBuf {
    struct IOBTReq io;
    UBYTE          busy;
    UBYTE          pad;
    UBYTE          data[BTCHUNK_HDRSIZE + BTA_CHUNK_DATA_MAX];   /* struct BTAudioChunk + SBC frames */
};

struct BtaScoBuf {
    struct IOBTReq io;
    UBYTE          busy;
    UBYTE          pad;
    UBYTE          data[BTA_SCO_BUF_SIZE];
};

/* ahiac_DriverData. */
struct BtaDriver {
    struct AHIAudioCtrlDrv *ac;
    struct BTALibBase      *base;
    struct Task            *task;
    struct Task            *creator;
    BYTE                    sig_ctl;           /* Start/Stop/Update/HardwareControl -> task */
    BYTE                    sig_ack;           /* task -> creator: start-up, Stop ack, exit */
    UBYTE                   task_ok;
    UBYTE                   pad0;
    struct SignalSemaphore  hooklock;          /* AHIsub_Disable/Enable; held while an AHI hook runs */
    volatile UWORD          req_flags;         /* BTA_REQ_* */
    volatile UWORD          active;            /* AHISF_PLAY | AHISF_RECORD as running */
    volatile ULONG          out_volume;        /* Fixed 16.16, from HardwareControl */
    volatile ULONG          in_gain;           /* Fixed 16.16 */

    /* device */
    struct MsgPort         *port;
    struct IOBTReq         *ctl_io;            /* BTCMD_STREAMCTRL requests, one at a time */
    struct IOBTReq         *open_io, *wait_io;           /* A2DP STREAMOPEN, WAITSTATE */
    struct IOBTReq         *hfp_open_io, *hfp_wait_io;   /* HFP STREAMOPEN, WAITSTATE */
    struct Device          *btdev;             /* opened boingtooth.device */
    UWORD                   a2dp_handle, hfp_handle;
    struct BTStreamParams   a2dp_par, hfp_par;
    struct BTStreamCtrl     ctl_a2dp, ctl_hfp, ctl_cmd;   /* WAITSTATE and command arguments */
    UBYTE                   a2dp_state, hfp_state;        /* BTSS_* last seen */
    UBYTE                   route;                        /* BtaRoute */
    UBYTE                   dev_state;                    /* BtaDevState (A2DP) */
    UBYTE                   hfp_open_pending;
    UBYTE                   a2dp_suspended_by_us;
    UWORD                   pad1;

    /* timing */
    struct MsgPort         *tport;
    struct timerequest     *tr;
    UBYTE                   timer_busy;
    UBYTE                   pad2[3];
    ULONG                   now_ms;                       /* from the EClock, refreshed per loop turn */
    ULONG                   idle_since_ms;                /* for the 5 s idle suspend */
    ULONG                   hfp_retry_ms;

    /* mixing */
    APTR                    mixbuf;
    ULONG                   mixbuf_frames;     /* MaxBuffSamples; 16 or 32-bit stereo */
    WORD                   *pcm_fifo;          /* stereo S16 at MixFreq */
    ULONG                   fifo_size, fifo_rd, fifo_wr;  /* sample frames */
    struct BtaResampler     rs_play, rs_rec;

    /* A2DP */
    btstack_sbc_encoder_bluedroid_t sbc;
    const btstack_sbc_encoder_t    *sbc_if;
    UBYTE                   bitpool, bp_min, bp_max, bp_start;
    ULONG                   bp_last_change;
    ULONG                   bp_last_congestion;
    struct BtaChunkBuf      chunk[BTA_NUM_CHUNKS];
    UBYTE                   chunks_out;
    UBYTE                   pad3[3];
    WORD                   *enc_in;            /* blocks*subbands*channels samples at the A2DP rate */
    ULONG                   enc_in_samples;

    /* HFP */
    btstack_sbc_decoder_bluedroid_t msbc_dec;
    const btstack_sbc_decoder_t    *msbc_dec_if;
    btstack_sbc_encoder_bluedroid_t msbc_enc;
    hfp_codec_t             hfp_codec;
    btstack_cvsd_plc_state_t cvsd_plc;
    struct BtaScoBuf        rx[BTA_NUM_SCO], tx[BTA_NUM_SCO];
    WORD                   *hfp_pcm;           /* decoded mono at 8/16 kHz */
    ULONG                   hfp_pcm_count, hfp_pcm_size;
    WORD                   *recbuf[2];         /* AHIST_S16S at MixFreq */
    UBYTE                   rec_cur;
    UBYTE                   hfp_codec_id;      /* BTCODEC_CVSD / BTCODEC_MSBC */
    UBYTE                   pad4[2];
    ULONG                   rec_frames;
    ULONG                   msbc_good, msbc_bad, msbc_window_start;

    /* statistics */
    ULONG                   enc_eclocks, wall_eclocks, underruns;
    ULONG                   stats_last;
    ULONG                   assert_count;
};

/* ---------------------------------------------------------------------- */
/* bta_lib.c                                                                */
/* ---------------------------------------------------------------------- */

extern struct ExecBase *SysBase;
extern struct Library  *UtilityBase;

/* ---------------------------------------------------------------------- */
/* bta_sub.c: C bodies behind the register stubs of bta_lib.c               */
/* ---------------------------------------------------------------------- */

ULONG bta_AllocAudio(struct TagItem *tags, struct AHIAudioCtrlDrv *ac);
void  bta_FreeAudio(struct AHIAudioCtrlDrv *ac);
void  bta_Disable(struct AHIAudioCtrlDrv *ac);
void  bta_Enable(struct AHIAudioCtrlDrv *ac);
ULONG bta_Start(ULONG flags, struct AHIAudioCtrlDrv *ac);
void  bta_Update(ULONG flags, struct AHIAudioCtrlDrv *ac);
void  bta_Stop(ULONG flags, struct AHIAudioCtrlDrv *ac);
ULONG bta_SetVol(UWORD ch, LONG vol, LONG pan, struct AHIAudioCtrlDrv *ac, ULONG flags);
ULONG bta_SetFreq(UWORD ch, ULONG freq, struct AHIAudioCtrlDrv *ac, ULONG flags);
ULONG bta_SetSound(UWORD ch, UWORD sound, ULONG offset, LONG length,
                   struct AHIAudioCtrlDrv *ac, ULONG flags);
ULONG bta_SetEffect(APTR effect, struct AHIAudioCtrlDrv *ac);
ULONG bta_LoadSound(UWORD sound, ULONG type, APTR info, struct AHIAudioCtrlDrv *ac);
ULONG bta_UnloadSound(UWORD sound, struct AHIAudioCtrlDrv *ac);
LONG  bta_GetAttr(ULONG attr, LONG arg, LONG def, struct TagItem *tags,
                  struct AHIAudioCtrlDrv *ac);
LONG  bta_HardwareControl(ULONG attr, LONG arg, struct AHIAudioCtrlDrv *ac);

/* Index of the supported rate nearest to hz. */
ULONG bta_nearest_rate_index(ULONG hz);

/* ---------------------------------------------------------------------- */
/* bta_task.c                                                               */
/* ---------------------------------------------------------------------- */

void  bta_task_entry(void);                       /* slave task body (tc_UserData = BtaDriver) */

/* Milliseconds from the EClock (monotonic, wraps at 2^32). */
ULONG bta_now_ms(struct BtaDriver *d);

/* Fills the FIFO with at least 'frames' stereo S16 frames at MixFreq by
   running the AHI player and mixer hooks under hooklock (bta_task.c). Silence
   if no playback is active. */
void  bta_mix(struct BtaDriver *d, ULONG frames);

/* Reports bta_a2dp/bta_hfp results to the task loop. */
void  bta_route_changed(struct BtaDriver *d, UBYTE route);
void  bta_request_ctrl(struct BtaDriver *d, UWORD op, UWORD state, LONG value);

/* ---------------------------------------------------------------------- */
/* bta_a2dp.c                                                               */
/* ---------------------------------------------------------------------- */

BOOL  bta_a2dp_setup(struct BtaDriver *d, const struct BTStreamParams *p);
void  bta_a2dp_teardown(struct BtaDriver *d);
BOOL  bta_a2dp_fill_chunk(struct BtaDriver *d, struct BtaChunkBuf *cb);
void  bta_a2dp_on_reply(struct BtaDriver *d, struct IOBTReq *io);

/* ---------------------------------------------------------------------- */
/* bta_hfp.c                                                                */
/* ---------------------------------------------------------------------- */

BOOL  bta_hfp_setup(struct BtaDriver *d, const struct BTStreamParams *p);
void  bta_hfp_teardown(struct BtaDriver *d);
void  bta_hfp_on_read(struct BtaDriver *d, struct BtaScoBuf *sb);
void  bta_hfp_check_quality(struct BtaDriver *d);

/* ---------------------------------------------------------------------- */
/* bta_dsp.c                                                                */
/* ---------------------------------------------------------------------- */

void  bta_rs_init(struct BtaResampler *r, ULONG in_rate, ULONG out_rate,
                  UBYTE channels, BOOL lowpass);
ULONG bta_rs_process(struct BtaResampler *r, const WORD *in, ULONG in_frames,
                     WORD *out, ULONG max_out);
ULONG bta_rs_need(const struct BtaResampler *r, ULONG out_frames);
void  bta_conv32to16(const LONG *in, WORD *out, ULONG samples);
void  bta_downmix(const WORD *stereo, WORD *mono, ULONG frames);
void  bta_dup_stereo(const WORD *mono, WORD *stereo, ULONG frames);
void  bta_gain(WORD *samples, ULONG n, ULONG fixed16);   /* saturating; identity at 0x10000 */
void  bta_swap16(WORD *samples, ULONG n);                /* host <-> little endian */

/* ---------------------------------------------------------------------- */
/* bta_glue.c: the BTstack symbols the codec files need                     */
/* ---------------------------------------------------------------------- */

uint32_t btstack_min(uint32_t a, uint32_t b);
void     bta_assert_failed(const char *file, int line);
ULONG    bta_assert_failures(void);

#endif /* BTA_INTERNAL_H */
