/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_AUDIO_AUDIO_H
#define BT_AUDIO_AUDIO_H

#include <exec/types.h>
#include <devices/boingtooth.h>

#include "common/errors.h"
#include "device/dispatch.h"

/*
 * Audio package (P6, prefix aud_): A2DP source, AVRCP target and controller
 * (absolute volume), HFP audio gateway, and the BTCMD_STREAM* commands of
 * boingtooth.device. The device moves encoded frames only; encoding and
 * decoding happen in boingtooth.audio (AHI driver) or in the client.
 *
 * Everything runs on the BT task, except aud_get_info(). The package
 * allocates nothing while streaming: all state is static.
 */

/* Package entry points (DESIGN 6.5). Order: core_init, hid_init, ser_init,
   aud_init; shutdown in reverse. */
BTErr aud_init(void);                 /* BT task, after core_init() */
void  aud_shutdown(void);             /* BT task, before core_shutdown() */

/* STREAMOPEN, STREAMWRITE, STREAMREAD, STREAMCTRL, STREAMCLOSE; ends with
   { 0 }. Declared in device/dispatch.h too; the declarations are identical. */
extern const struct DevHandler aud_dev_handlers[];

/* Module hooks called by P7 on the BT task. */
void  aud_config_changed(void);       /* re-reads bc_AudioQuality, bc_Wideband */
void  aud_opener_gone(APTR opener);   /* closes the streams that opener holds */

/* Snapshot for C:BoingTooth INFO. */
struct AudInfo {
    UBYTE a2dp_state;          /* BTSS_* of the A2DP stream slot             */
    UBYTE hfp_state;           /* BTSS_* of the HFP stream slot              */
    UBYTE codec;               /* BTCODEC_* in use (HFP if active, else A2DP) */
    UBYTE bitpool_max;         /* negotiated SBC maximum bitpool, 0 = none   */
    ULONG sample_rate;         /* A2DP rate, Hz, 0 = none                    */
    ULONG packets_sent;        /* A2DP media packets sent                    */
    ULONG underruns;           /* A2DP: nothing queued when due              */
    ULONG drops;               /* A2DP: queued chunks dropped                */
    ULONG congestion;          /* A2DP: link could not keep up               */
    ULONG sco_rx;              /* SCO packets received                       */
    ULONG sco_tx;              /* SCO packets sent                           */
    ULONG sco_rx_bad;          /* SCO packets with bad status                */
    ULONG sco_overruns;        /* SCO records dropped (RX ring full)         */
    UWORD delay_100us;         /* sink delay report, units of 100 us         */
    UBYTE volume;              /* A2DP absolute volume 0..127                */
    UBYTE abs_volume;          /* TRUE if the sink supports absolute volume  */
};

/* Any context: copies under Forbid(). Never blocks. */
void  aud_get_info(struct AudInfo *out);

#endif /* BT_AUDIO_AUDIO_H */
