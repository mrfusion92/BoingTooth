# P6 — Audio: detailed design (phase F2)

Package P6, prefix `aud_` (device side) and `bta_` (AHI driver), owns `src/audio/` and `ahi/`.
Inputs: [DESIGN.md](../DESIGN.md) (contract: §2 audio data path, §5, §6.3, §6.4, §6.5),
[STUDY.md](../STUDY.md) (D1, §4.3 step 9, §6 audio limits, §8, §9.7), `AGENTS.md`, BTstack at the
pinned commit `808474196` (never modified), the AHI driver documentation (`ahi_sub` autodocs,
AHI developer archive).

Method: every file below is written once, final, with every feature. Hardware unknowns (SCO over
the UART, mSBC over HCI on BCM4345C0, CVSD sample byte order, UART throughput) are handled by code
paths chosen at run time; F5 tests pick the branch, they never force a rewrite.

Statements marked **UNVERIFIED** are not yet confirmed on hardware or in a fetched source.
No number in this document is a measurement; every budget is a computed value or a design target.

---

## 1. Scope and overview

P6 delivers:

1. **Device side (`src/audio/`, inside `boingtooth.device`, BT task only):**
   - A2DP source glue on BTstack `a2dp_source`: one SBC stream endpoint, configuration, start and
     suspend, media packet sending paced in real time with can-send-now, bitpool limits derived
     from the UART bandwidth.
   - AVRCP target (play/pause/stop/next/previous keys → public events; playback status) and AVRCP
     controller **only for absolute volume** (see Contract issue C1).
   - HFP Audio Gateway on BTstack `hfp_ag`: service level connection (SLC), codec negotiation
     CVSD/mSBC, SCO audio connection, SCO packets moved through HCI (SCO over HCI, configured by P2).
   - SDP records registered through P3's `core_register_profile()`.
   - The public stream commands `BTCMD_STREAMOPEN/WRITE/READ/CTRL/CLOSE` through P7's dispatch
     table, the arbitration A2DP ↔ HFP on one headset, and the audio events of `struct BTEvent`.
   - The device **never encodes or decodes audio**: it moves encoded frames (DESIGN §2).
2. **AHI driver (`ahi/`, binary `DEVS:AHI/boingtooth.audio`, mode file
   `DEVS:AudioModes/BOINGTOOTH`):**
   - `AHIsub_*` implementation with AHI mixing and its own timing (`AHISF_MIXING|AHISF_TIMING`).
   - Playback at the AHI mixing rate, resampled to the A2DP rate (44.1 or 48 kHz stereo), SBC
     encoded in the driver, sent as chunks with `BTCMD_STREAMWRITE`.
   - Recording 8 kHz (CVSD) or 16 kHz (mSBC) mono from the HFP headset, decoded in the driver with
     packet loss concealment, delivered to AHI as `AHIST_S16S` at the mixing rate.
   - Automatic switch A2DP → HFP when recording starts (playback continues over SCO, mono, 8/16 kHz)
     and HFP → A2DP when recording stops.
   - BTstack's codec files compiled into the driver (list in §7.2).

Data flow:

```
 AHI app ─ ahi.device ─ MixerFunc ─► bta task ─ resample ─ SBC encode ─► STREAMWRITE(chunk)
                                                                            │  BT task (aud_)
                                                         paced by timer ◄───┘  a2dp_source_stream_send_media_payload_rtp
 AHI app ◄─ SamplerFunc ◄─ resample ◄─ CVSD/mSBC decode+PLC ◄─ STREAMREAD(SCO records) ◄─ SCO RX (HCI)
 mixer ─► downmix/resample ─► CVSD LE PCM / mSBC H2 frames ─► STREAMWRITE(SCO bytes) ─► SCO TX (HCI)
```

---

## 2. Files

### 2.1 Device side — `src/audio/`

| File | Job |
|---|---|
| `src/audio/audio.h` | Interface to P7: `aud_init`, `aud_shutdown`, `aud_dev_handlers[]`, `aud_get_info` |
| `src/audio/aud_internal.h` | Structures and functions shared by the `aud_*.c` files |
| `src/audio/aud_main.c` | Init/shutdown, BTstack global init calls for A2DP/AVRCP/HFP, SDP records, profile registration with P3, HCI event handler, default-device resolution, settings |
| `src/audio/aud_a2dp.c` | A2DP source: stream endpoint, events, state machine, real-time pacing, media packet sending, bitpool budget |
| `src/audio/aud_avrcp.c` | AVRCP target and controller (absolute volume), key events |
| `src/audio/aud_hfp.c` | HFP AG: SLC, codecs, SCO audio connection, SCO RX records, SCO TX ring, VR fallback |
| `src/audio/aud_stream.c` | Stream handle table, `BTCMD_STREAM*` handlers, request queues, abort, A2DP ↔ HFP arbitration, event posting |

### 2.2 AHI driver — `ahi/`

| File | Job |
|---|---|
| `ahi/bta_internal.h` | Driver-private structures and functions |
| `ahi/btstack_config.h` | Codec-only BTstack configuration for the driver build (includes P2's config, strips logging and asserts; Contract issue C2) |
| `ahi/bta_lib.c` | `struct Resident`, library init/open/close/expunge, function table with register stubs for every LVO |
| `ahi/bta_sub.c` | `AHIsub_AllocAudio` … `AHIsub_HardwareControl` |
| `ahi/bta_task.c` | Driver slave task: opens `boingtooth.device`, stream state machine, I/O queues, clocking, null sink |
| `ahi/bta_a2dp.c` | Playback path to A2DP: PCM FIFO, SBC encoding, chunk building, adaptive bitpool, software volume |
| `ahi/bta_hfp.c` | HFP path: SCO record parsing, CVSD/mSBC decode with PLC, mSBC/CVSD encode for TX, record delivery |
| `ahi/bta_dsp.c` | Resampler, low-pass, downmix, gain, 32→16-bit conversion, stereo duplication |
| `ahi/bta_glue.c` | The two BTstack symbols the codec files need outside the compiled set (`btstack_min`, assert hook) |
| `ahi/BOINGTOOTH.s` | AHI mode file source (IFF `FORM AHIM`), assembled with vasm `-Fbin` into `DEVS:AudioModes/BOINGTOOTH` |
| `ahi/CMakeLists.txt` | Builds `boingtooth.audio` and the mode file (Contract issue C13) |

---

## 3. Public API section (text given to P7 for `include/devices/boingtooth.h`)

P7 assigns command numbers and owns the header; the following definitions are P6's and must be
copied exactly. All multi-byte fields are big-endian Amiga values (they never go on the air).

```c
/* ---- Audio streams (P6) ---- */

/* Stream kinds (BTStreamParams.bsp_Kind) */
#define BTSTREAM_A2DP        1   /* A2DP source to a sink (headphones/speaker) */
#define BTSTREAM_HFP         2   /* HFP AG audio (SCO) to a headset */

/* Codecs */
#define BTCODEC_NONE         0
#define BTCODEC_SBC          1   /* A2DP SBC */
#define BTCODEC_CVSD         2   /* HFP narrow band: 8 kHz, 16-bit little-endian PCM on HCI */
#define BTCODEC_MSBC         3   /* HFP wide band: 16 kHz mSBC in H2 frames (60 bytes) */

/* SBC channel modes / allocation (A2DP values, same as the SBC header) */
#define BTSBC_MONO           0
#define BTSBC_DUAL           1
#define BTSBC_STEREO         2
#define BTSBC_JOINT          3
#define BTSBC_LOUDNESS       0
#define BTSBC_SNR            1

/* BTStreamParams.bsp_Flags */
#define BTSOF_CONNECT    0x01  /* in: page the device and connect the profile if needed */
#define BTSOF_WAIT       0x02  /* in: if no suitable device is connected, stay pending until one connects */
#define BTSOF_ABSVOLUME  0x10  /* out: A2DP sink supports AVRCP absolute volume */
#define BTSOF_DELAYREP   0x20  /* out: sink sends delay reports (bsp_DelayUs valid) */

/* BTCMD_STREAMOPEN: io_Data -> struct BTStreamParams, io_Length = sizeof.
   IOBTReq address: target device, all-zero = default audio device.
   Reply: IOBTReq handle = stream handle; the 'out' fields are filled. */
struct BTStreamParams {
    UBYTE bsp_Kind;            /* in:  BTSTREAM_* */
    UBYTE bsp_Codec;           /* out: BTCODEC_* */
    UBYTE bsp_Channels;        /* out: 1 or 2 */
    UBYTE bsp_Flags;           /* in/out: BTSOF_* */
    ULONG bsp_SampleRate;      /* in: preferred rate (A2DP: 44100/48000, 0 = no preference); out: negotiated */
    UBYTE bsp_SbcBlocks;       /* out (A2DP): 4/8/12/16 */
    UBYTE bsp_SbcSubbands;     /* out (A2DP): 4/8 */
    UBYTE bsp_SbcAllocation;   /* out (A2DP): BTSBC_LOUDNESS/SNR */
    UBYTE bsp_SbcChannelMode;  /* out (A2DP): BTSBC_* */
    UBYTE bsp_SbcMinBitpool;   /* out (A2DP): negotiated minimum */
    UBYTE bsp_SbcMaxBitpool;   /* out (A2DP): negotiated maximum */
    UBYTE bsp_SbcBitpool;      /* out (A2DP): recommended start bitpool (bandwidth + quality setting) */
    UBYTE bsp_FramesPerChunk;  /* out (A2DP): SBC frames per STREAMWRITE chunk (1..15) */
    UWORD bsp_MaxChunkBytes;   /* out (A2DP): max bach_Bytes per chunk */
    UWORD bsp_ScoBytes;        /* out (HFP): SCO payload bytes per HCI packet */
    UWORD bsp_QueueChunks;     /* out: device write queue depth (chunks or SCO packets) */
    UWORD bsp_Volume;          /* out: current volume, A2DP 0..127, HFP speaker gain 0..15 */
    ULONG bsp_DelayUs;         /* out (A2DP): sink delay report in microseconds, 0 = unknown */
    UBYTE bsp_Address[6];      /* out: address of the device the stream is bound to */
    UWORD bsp_Reserved;        /* 0 */
};

/* A2DP STREAMWRITE: io_Data -> one chunk, io_Length = BTCHUNK_HDRSIZE + bach_Bytes. */
#define BTCHUNK_VERSION   1
#define BTCHUNK_HDRSIZE   8
struct BTAudioChunk {
    UBYTE bach_Version;        /* BTCHUNK_VERSION */
    UBYTE bach_Codec;          /* BTCODEC_SBC */
    UWORD bach_Samples;        /* PCM sample frames encoded in this chunk (frames * blocks * subbands) */
    UWORD bach_Bytes;          /* bytes of SBC frames following the header */
    UBYTE bach_Flags;          /* BTCHF_* */
    UBYTE bach_SbcHeader;      /* A2DP SBC media payload header: number of frames in bits 0..3 */
    /* UBYTE bach_Frames[bach_Bytes] follows: complete SBC frames, back to back */
};
#define BTCHF_DISCONTINUITY 0x01  /* first chunk after a gap (sets the RTP marker bit) */

/* STREAMWRITE reply: io_Actual = bytes accepted; io_Offset = status word: */
#define BTWS_QUEUED_MS(o)   ((o) & 0xFFFF)  /* audio queued in the device after this reply, ms */
#define BTWS_CONGESTED      0x80000000      /* the link could not keep up since the last reply */
#define BTWS_DROPPED        0x40000000      /* the device dropped queued audio since the last reply */
#define BTWS_UNDERRUN       0x20000000      /* the device had nothing to send when due */

/* HFP STREAMWRITE: io_Data -> SCO payload bytes in wire format:
   CVSD: 16-bit signed little-endian PCM, 8 kHz mono, io_Length even;
   mSBC: H2-framed mSBC frames (2-byte H2 header + 57 bytes + 1 pad = 60 bytes each),
         io_Length multiple of 60. */

/* HFP STREAMREAD: io_Data receives whole records, io_Actual = bytes; never splits a record. */
struct BTScoRecord {
    UBYTE bsr_Status;          /* HCI packet status flag: 0 good, 1 possibly invalid, 2 no data, 3 partially lost */
    UBYTE bsr_Length;          /* payload bytes that follow */
    /* UBYTE bsr_Data[bsr_Length] follows */
};
#define BTSCOREC_HDRSIZE 2

/* BTCMD_STREAMCTRL: io_Data -> struct BTStreamCtrl, io_Length = sizeof. */
struct BTStreamCtrl {
    UWORD bsc_Op;              /* BTSCTL_* */
    UWORD bsc_State;           /* in (WAITSTATE): the state the caller knows; out: current BTSS_* */
    LONG  bsc_Value;           /* op argument / result */
};
#define BTSCTL_START        1  /* A2DP: start streaming */
#define BTSCTL_SUSPEND      2  /* A2DP: suspend streaming */
#define BTSCTL_GETSTATE     3  /* out: bsc_State, bsc_Value = BTStreamParams.bsp_Volume */
#define BTSCTL_WAITSTATE    4  /* complete when state != bsc_State or volume changed; out as GETSTATE */
#define BTSCTL_SETVOLUME    5  /* A2DP: 0..127 (absolute volume); HFP: speaker gain 0..15 */
#define BTSCTL_SETMICGAIN   6  /* HFP: microphone gain 0..15 */
#define BTSCTL_FLUSH        7  /* abort queued STREAMWRITEs of this handle (IOERR_ABORTED) */
#define BTSCTL_FORCECVSD    8  /* HFP: renegotiate the audio connection with CVSD only */
#define BTSCTL_REPORTSTATS  9  /* client statistics into the device log; bsc_Value = load permille << 16 | underruns */

/* Stream states (BTStreamCtrl.bsc_State, BTEVT_STREAMSTATE) */
#define BTSS_CLOSED      0
#define BTSS_CONNECTING  1  /* paging / signaling / configuring / SLC / SCO setup */
#define BTSS_OPEN        2  /* A2DP configured, not streaming; HFP: SLC up, no audio */
#define BTSS_STARTING    3
#define BTSS_STREAMING   4  /* A2DP media flowing; HFP: SCO up */
#define BTSS_SUSPENDED   5  /* A2DP suspended (locally after idle, or by the sink) */
#define BTSS_PREEMPTED   6  /* A2DP suspended because HFP audio is active on the same device */
#define BTSS_LOST        7  /* link or profile lost: only STREAMCLOSE is accepted */
```

Errors (P7 maps them to `io_Error`; values in `src/common/errors.h`), needed by P6:
`BTERR_BUSY`, `BTERR_NODEVICE`, `BTERR_NOTCONNECTED`, `BTERR_TIMEOUT`, `BTERR_NOTSUPPORTED`,
`BTERR_BADPARAM`, `BTERR_NOMEM`, `BTERR_BANDWIDTH`, `BTERR_REJECTED` (remote refused),
`BTERR_STREAM_SUSPENDED`, `BTERR_STREAM_CLOSED`, plus Exec `IOERR_ABORTED`.

Command semantics (P6):

| Command | Behaviour |
|---|---|
| `BTCMD_STREAMOPEN` | Binds a handle to a device and profile. A2DP: AVDTP signaling + SBC configuration (stream established, `BTSS_OPEN`). HFP: SLC, then A2DP on the same device is suspended (`BTSS_PREEMPTED`), then SCO is established; replies when SCO is up (`BTSS_STREAMING`). One A2DP handle and one HFP handle at a time (second open: `BTERR_BUSY`). With `BTSOF_WAIT`, stays pending until a suitable device connects. Timeouts: A2DP 15 s, HFP 10 s (`BTERR_TIMEOUT`). |
| `BTCMD_STREAMWRITE` | A2DP: one chunk; replied when the chunk has been handed to L2CAP (real-time pacing, §4.4), or at once with `BTERR_STREAM_SUSPENDED` if the stream is not streaming. HFP: bytes copied into the TX ring; pending while the ring is full. |
| `BTCMD_STREAMREAD` | HFP only (A2DP: `BTERR_NOTSUPPORTED`). Replied when the next record would not fit in `io_Length`. |
| `BTCMD_STREAMCTRL` | `BTSCTL_*` above. START/SUSPEND reply when the AVDTP command completes (3 s timeout). WAITSTATE stays pending. |
| `BTCMD_STREAMCLOSE` | Aborts the handle's pending requests (`IOERR_ABORTED`), A2DP: suspends if streaming; HFP: releases SCO, keeps the SLC, resumes A2DP if it was preempted and its handle is still open and was streaming. Never disconnects the ACL link. |

---

## 4. Device side design

### 4.1 `src/audio/audio.h` (exact)

```c
#ifndef BT_AUDIO_AUDIO_H
#define BT_AUDIO_AUDIO_H
#include <exec/types.h>
#include "common/errors.h"
#include "device/dispatch.h"

BTErr aud_init(void);                 /* after core_init(); BT task */
void  aud_shutdown(void);             /* before core shutdown; BT task */
extern const struct DevHandler aud_dev_handlers[];   /* terminated by { 0, NULL } */

struct AudInfo {                      /* for C:BoingTooth INFO (P7) */
    UBYTE a2dp_state, hfp_state;      /* BTSS_* */
    UBYTE codec, bitpool_max;
    ULONG sample_rate;
    ULONG packets_sent, underruns, drops, congestion;
    ULONG sco_rx, sco_tx, sco_rx_bad, sco_overruns;
    UWORD delay_100us;
    UBYTE volume, abs_volume;
};
void  aud_get_info(struct AudInfo *out);
#endif
```

### 4.2 `src/audio/aud_internal.h` (structures)

```c
#define AUD_A2DP_QUEUE_MAX     8      /* chunks queued in the device */
#define AUD_A2DP_CREDIT_MAX    4      /* chunks of real-time credit (burst after a stall) */
#define AUD_A2DP_TICK_MS       5      /* pacing timer */
#define AUD_HFP_TX_RING        1024   /* bytes, power of two */
#define AUD_HFP_RX_RING        2048   /* bytes of records, power of two */
#define AUD_IDLE_SUSPEND_MS    0      /* the driver decides idle suspend; device suspends only on request */

enum AudA2dpState { A2S_IDLE, A2S_CONNECTING, A2S_CONFIGURED, A2S_STARTING, A2S_STREAMING,
                    A2S_SUSPENDING, A2S_RECONFIGURING, A2S_RELEASING };
enum AudHfpState  { HFS_IDLE, HFS_SLC_CONNECTING, HFS_SLC_UP, HFS_WAIT_A2DP_SUSPEND,
                    HFS_AUDIO_CONNECTING, HFS_AUDIO_ON, HFS_AUDIO_RELEASING, HFS_SLC_RELEASING };

struct AudA2dp {
    UBYTE    state;                    /* AudA2dpState */
    UBYTE    flags;                    /* A2F_PREEMPTED, A2F_REMOTE_SUSPENDED, A2F_RESUME_AFTER_HFP,
                                          A2F_SEND_REQUESTED, A2F_RECONF_WANTED */
    uint16_t a2dp_cid;
    uint8_t  local_seid, remote_seid;
    bd_addr_t addr;
    hci_con_handle_t acl;
    /* negotiated SBC configuration */
    uint32_t rate;  uint8_t channel_mode, blocks, subbands, allocation, min_bp, max_bp;
    uint8_t  start_bp, frames_per_chunk;
    uint16_t max_payload;              /* a2dp_max_media_payload_size() */
    /* pacing */
    btstack_timer_source_t tick;
    uint32_t last_ms, credit, credit_frac;   /* credit in samples, frac in sample*1000 units */
    uint32_t rtp_ts;
    struct MinList writeq;             /* queued STREAMWRITE IOBTReqs */
    uint16_t queued_samples;
    ULONG    status_bits;              /* BTWS_* accumulated until the next reply */
    /* AVRCP */
    uint16_t avrcp_cid;
    uint8_t  abs_volume_supported, volume;   /* volume 0..127 */
    btstack_timer_source_t avrcp_connect_timer;
    uint16_t delay_100us;
    /* statistics */
    ULONG packets_sent, underruns, drops, congestion;
    /* pending control */
    struct IOBTReq *ctrl_pending;      /* START/SUSPEND waiting for AVDTP */
    btstack_timer_source_t ctrl_timer;
};

struct AudHfp {
    UBYTE    state;                    /* AudHfpState */
    UBYTE    codec;                    /* BTCODEC_CVSD / BTCODEC_MSBC */
    UBYTE    flags;                    /* HFF_FORCE_CVSD, HFF_VR_FALLBACK_TRIED, HFF_TX_WAIT */
    bd_addr_t addr;
    hci_con_handle_t acl, sco;
    uint16_t sco_payload;              /* bytes per SCO packet */
    uint8_t  spk_gain, mic_gain;       /* 0..15 */
    UBYTE    tx[AUD_HFP_TX_RING];  uint16_t tx_rd, tx_wr;
    UBYTE    rx[AUD_HFP_RX_RING];  uint16_t rx_rd, rx_wr;
    struct MinList readq, writeq;
    btstack_timer_source_t timer;      /* open timeout, VR fallback, A2DP suspend wait */
    ULONG sco_rx, sco_tx, sco_rx_bad, overruns;
};

struct AudStream {
    UBYTE  kind;                       /* BTSTREAM_* or 0 = free */
    UBYTE  state;                      /* BTSS_* */
    UWORD  gen;                        /* generation for handle validation */
    ULONG  handle;                     /* (gen << 8) | slot */
    struct IOBTReq *open_req;          /* pending STREAMOPEN */
    struct MinList waitq;              /* pending WAITSTATE */
    UBYTE  open_flags;
    ULONG  pref_rate;
    UWORD  last_volume_reported;
};

extern struct AudA2dp aud_a2dp;
extern struct AudHfp  aud_hfp;
extern struct AudStream aud_streams[2];     /* slot 0 = A2DP, slot 1 = HFP */
```

All state is static, allocated at load time (no allocation on the BT task during streaming).
`IOBTReq` objects are linked through `io_Message.mn_Node` (P7's dispatch hands them to P6 and does
not touch them until `dev_reply()`).

### 4.3 `aud_main.c`

| Function | Behaviour |
|---|---|
| `BTErr aud_init(void)` | Calls, in order: `hfp_ag_deinit()`, `avrcp_controller_deinit()`, `avrcp_target_deinit()`, `avrcp_deinit()`, `a2dp_source_deinit()` (BTstack's profile state of the previous run, see `aud_shutdown`); `a2dp_source_init()`; `a2dp_source_register_packet_handler(aud_bt_a2dp)`; `a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC, aud_sbc_caps, 4, aud_sbc_config, 4)` → `local_seid = avdtp_local_seid()`; `avdtp_set_preferred_sampling_frequency(ep, 44100)`; `avdtp_source_register_delay_reporting_category(local_seid)`; `a2dp_source_register_media_config_validator(aud_a2dp_validate_config)`; `avrcp_init()`; `avrcp_register_packet_handler(aud_bt_avrcp)`; `avrcp_target_init()`; `avrcp_target_register_packet_handler(aud_bt_avrcp_target)`; `avrcp_controller_init()`; `avrcp_controller_register_packet_handler(aud_bt_avrcp_controller)`; `hci_set_sco_voice_setting(0x0060)`; `hfp_ag_init(AUD_HFP_RFCOMM_CHANNEL)`; `hfp_ag_init_supported_features(AUD_HFP_AG_FEATURES)`; `hfp_ag_init_codecs()` (CVSD, plus mSBC unless `HFPWideband=OFF`); `hfp_ag_init_ag_indicators(7, aud_ag_indicators)`; `hfp_ag_init_hf_indicators(2, aud_hf_indicators)`; `hfp_ag_init_call_hold_services(0, NULL)`; `hfp_ag_set_use_in_band_ring_tone(0)`; `hfp_ag_register_packet_handler(aud_bt_hfp)`; `hci_register_sco_packet_handler(aud_bt_sco)`; `hci_add_event_handler(&aud_hci_reg)`; `core_register_profile(&aud_profile_a2dp)`; `core_register_profile(&aud_profile_hfp)`. Returns `BTERR_NOMEM` if the endpoint cannot be created. The `aud_bt_*` entry points (static, `aud_main.c`) forward to the `aud_*_handler` functions only while `aud_up`. |
| `void aud_shutdown(void)` | Closes every stream (`aud_stream_close_all(BTERR_STREAM_CLOSED)`), releases SCO and SLC, `a2dp_source_disconnect`, `avrcp_disconnect`, removes timers, `a2dp_source_finalize_stream_endpoint`. **No** BTstack `*_deinit`: A2DP, AVRCP and HFP stay registered with L2CAP, RFCOMM and HCI while the stack goes down, and a connection that fails or arrives then still produces events; `hfp_ag_deinit` would clear the callback they are sent to (seen: a crash at STOP, HFP reporting a headset's failed service level connection to a NULL callback). The `aud_bt_*` entry points drop them; `aud_init` resets BTstack's profiles at the next start. |
| `static void aud_sdp_a2dp(void)` (`CoreProfile.create_sdp`) | `a2dp_source_create_sdp_record(buf150, sdp_create_service_record_handle(), AVDTP_SOURCE_FEATURE_MASK_PLAYER, "BoingTooth Audio", "Amiga")`, `avrcp_target_create_sdp_record(buf200, …, AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER, …)`, `avrcp_controller_create_sdp_record(buf200, …, AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER, …)`, `sdp_register_service()` for each, `de_get_len()` checked against buffer sizes. |
| `static void aud_sdp_hfp(void)` | `hfp_ag_create_sdp_record_with_codecs(buf200, handle, AUD_HFP_RFCOMM_CHANNEL, "BoingTooth Audio Gateway", 0, AUD_HFP_AG_FEATURES, n, codecs)`, `sdp_register_service()`. |
| `static BTErr aud_profile_connect(const bd_addr_t a, ULONG profile)` | `BTCMD_CONNECT` / auto-reconnect: A2DP → `a2dp_source_establish_stream(a, &cid)` (+ AVRCP after 2 s if the sink did not connect it); HFP → `hfp_ag_establish_service_level_connection(a)`. No stream handle is created. |
| `static BTErr aud_profile_disconnect(const bd_addr_t a, ULONG profile)` | `a2dp_source_disconnect`, `avrcp_disconnect`, `hfp_ag_release_service_level_connection`; open handles go to `BTSS_LOST`. |
| `static void aud_hci_handler(uint8_t type, uint16_t ch, uint8_t *p, uint16_t n)` | `BTSTACK_EVENT_STATE` → when `HCI_STATE_WORKING`: if `!hci_extended_sco_link_supported()` drop mSBC (`hfp_ag_init_codecs` CVSD only). `HCI_EVENT_SCO_CAN_SEND_NOW` → `aud_hfp_send_sco()`. `HCI_EVENT_DISCONNECTION_COMPLETE` → `aud_stream_link_lost(handle)`. |
| `BTErr aud_resolve_device(UBYTE kind, const UBYTE addr_in[6], bd_addr_t out, BOOL *connected)` | All-zero address → (1) the device with A2DP signaling (or HFP SLC) currently up; (2) P3 record with the "default audio" flag; (3) the most recently connected paired device whose record has the A2DP-sink (kind A2DP) or HFP-HF (kind HFP) profile bit. `BTERR_NODEVICE` if none. |
| `void aud_get_info(struct AudInfo *)` | Copies state and statistics. |
| `void aud_post_event(UWORD type, const bd_addr_t a, ULONG handle, …)` | Builds `struct BTEvent` and calls `dev_post_event()`. |

Constants: `AUD_HFP_RFCOMM_CHANNEL = 2` (Contract issue C8). `AUD_HFP_AG_FEATURES =
(1<<HFP_AGSF_ESCO_S4) | (1<<HFP_AGSF_CODEC_NEGOTIATION) | (1<<HFP_AGSF_HF_INDICATORS) |
(1<<HFP_AGSF_EXTENDED_ERROR_RESULT_CODES) | (1<<HFP_AGSF_VOICE_RECOGNITION_FUNCTION)`.
No call features: the Amiga is not a phone. AG indicators: service=1, call=0, callsetup=0,
battchg=5, signal=5, roam=0, callheld=0 (same table shape as `hfp_ag_demo.c`). HF indicators:
1 (enhanced safety), 2 (battery level) → battery events.

SBC capabilities (`aud_sbc_caps`, 4 bytes, static):
`{ (AVDTP_SBC_44100|AVDTP_SBC_48000)<<4 | AVDTP_SBC_JOINT_STEREO|AVDTP_SBC_STEREO|AVDTP_SBC_DUAL_CHANNEL|AVDTP_SBC_MONO,
0xFF /* all block lengths, both subbands, both allocations */, 2 /* min bitpool */, BP_CAP }`
where `BP_CAP` is written by `aud_a2dp_update_caps()` before any connection (bandwidth budget §6.1,
maximum 53). BTstack then chooses: preferred rate if supported, joint stereo, 16 blocks, 8 subbands,
loudness, `max_bitpool = min(BP_CAP, remote max)` (`avdtp_choose_sbc_*`, `src/classic/avdtp.c`).

### 4.4 `aud_a2dp.c`

#### Functions

| Function | Behaviour |
|---|---|
| `void aud_a2dp_packet_handler(uint8_t, uint16_t, uint8_t *, uint16_t)` | Handles `HCI_EVENT_A2DP_META` sub-events, table below. |
| `uint8_t aud_a2dp_validate_config(const avdtp_stream_endpoint_t *, const uint8_t *ev, uint16_t n)` | Remote-initiated SET_CONFIGURATION: accepts SBC 44.1/48 kHz with `max_bitpool ≥ 2`; returns 0 or an AVDTP error code (`AVDTP_ERROR_CODE_*`). |
| `BTErr aud_a2dp_open(struct AudStream *s, const bd_addr_t a, UBYTE flags, ULONG pref_rate)` | Idle → `a2dp_source_establish_stream()` (`A2S_CONNECTING`, timeout 15 s). Already configured with the same address → replies at once. Different address configured → `BTERR_BUSY`. If `pref_rate` differs from the configured rate, is supported by the sink and the stream is not streaming → `a2dp_source_reconfigure_stream_sampling_frequency()` (`A2S_RECONFIGURING`), reply after `A2DP_SUBEVENT_STREAM_RECONFIGURED`. |
| `BTErr aud_a2dp_start(struct IOBTReq *)` / `aud_a2dp_suspend(struct IOBTReq *)` | `a2dp_source_start_stream()` / `a2dp_source_pause_stream()`; request completes on `STREAM_STARTED` / `STREAM_SUSPENDED` or `COMMAND_REJECTED` (`BTERR_REJECTED`), 3 s timeout. START while `A2F_PREEMPTED` → `BTERR_BUSY`. START in `A2S_STARTING` (left running by a closed handle) waits for that start. |
| `void aud_a2dp_write(struct IOBTReq *io)` | Validates the chunk (§3; `bach_Bytes + 1 ≤ max_payload`, `bach_SbcHeader & 0x0F` = frames, `bach_Samples ≤ 15*128`); not streaming → reply `BTERR_STREAM_SUSPENDED`; queue full (`AUD_A2DP_QUEUE_MAX`) → drop the **oldest** queued chunk (reply it with `io_Actual = 0`, `BTWS_DROPPED`), append the new one. |
| `static void aud_a2dp_tick(btstack_timer_source_t *)` | Every 5 ms while streaming: `now = btstack_run_loop_get_time_ms()`; `credit += (now-last)*rate/1000` with the remainder in `credit_frac`; cap `credit ≤ AUD_A2DP_CREDIT_MAX × frames_per_chunk × 128`. If queue head exists and `credit ≥ head.bach_Samples` and not `A2F_SEND_REQUESTED` → `a2dp_source_stream_endpoint_request_can_send_now()`. If the queue is empty and the credit is at the cap → `underruns++`, `BTWS_UNDERRUN`, and the next chunk gets the RTP marker. If a send request has been outstanding > 40 ms or the queue holds > 4 chunks → `BTWS_CONGESTED`, `congestion++`. |
| `static void aud_a2dp_send_now(void)` | On `A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW`: dequeue head, `a2dp_source_stream_send_media_payload_rtp(cid, seid, marker, rtp_ts, &chunk[7], bach_Bytes+1)` (zero copy: byte 7 is the SBC payload header, the frames follow). `rtp_ts += bach_Samples`; `credit -= bach_Samples`; reply the request with `io_Actual = io_Length`, `io_Offset = queued_ms | status_bits`; clear status bits. If more credit and queue → request again. A send error `BTSTACK_ACL_BUFFERS_FULL` → requeue at head, request again. |
| `static void aud_a2dp_flush(BTErr err)` | Replies all queued writes with `err`. |
| `void aud_a2dp_update_caps(void)` | Computes `BP_CAP` from `port_get_info()` baud and the `AudioQuality` setting (§6.1) and writes `aud_sbc_caps[3]`; called at init and from P2's baud change notification. |
| `void aud_a2dp_set_volume(UBYTE v)` | Stores `volume`; with absolute volume → `avrcp_controller_set_absolute_volume(avrcp_cid, v)`. |
| `void aud_a2dp_preempt(BOOL on)` | Used by HFP: on → if streaming `a2dp_source_pause_stream()` and set `A2F_PREEMPTED|A2F_RESUME_AFTER_HFP`; off → clear, and if the A2DP handle is open and `A2F_RESUME_AFTER_HFP` → `a2dp_source_start_stream()`. |

#### Event table (`src/classic/a2dp_source.h`, events in `src/btstack_defines.h`, getters in `src/btstack_event.h`)

| Sub-event | Action |
|---|---|
| `A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED` | status ≠ 0 → open fails `BTERR_NOTCONNECTED`; else store `a2dp_cid`, `addr`, `acl` (from P3 `core_get_acl_handle(addr)`), start the 2 s AVRCP timer. Completes pending `BTSOF_WAIT` opens that match. |
| `A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION` | Store rate, channel mode (AVDTP → BTSBC), blocks, subbands, allocation (`-1` as in the demo), min/max bitpool, `remote_seid`. |
| `A2DP_SUBEVENT_SIGNALING_DELAY_REPORTING_CAPABILITY` / `…_DELAY_REPORT` | Set `BTSOF_DELAYREP`; store `delay_100us`. |
| `A2DP_SUBEVENT_STREAM_ESTABLISHED` | status ≠ 0 → fail open (`BTERR_REJECTED`); else `max_payload = a2dp_max_media_payload_size()`, compute `frames_per_chunk = min(15, (max_payload-1)/frame_len(max_bp))`, `start_bp` (§6.1); state `A2S_CONFIGURED`, handle `BTSS_OPEN`; reply STREAMOPEN. |
| `A2DP_SUBEVENT_STREAM_RECONFIGURED` | As established (new rate); reply pending open. |
| `A2DP_SUBEVENT_START_STREAM_REQUESTED` | Only with `ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION` (not enabled): ignored. |
| `A2DP_SUBEVENT_STREAM_STARTED` | `A2S_STREAMING`, `BTSS_STREAMING`, start tick, `credit = frames_per_chunk*128` (one chunk ready at once), next chunk marked; `avrcp_target_set_playback_status(PLAYING)`; complete START; event. With `A2F_SUSPEND_AT_START` (handle closed while starting: BTstack only suspends a streaming endpoint) and no handle open → `a2dp_source_pause_stream()` at once; a re-open clears the flag and takes the stream over. Started by the sink while preempted → `a2dp_source_pause_stream()` again. |
| `A2DP_SUBEVENT_STREAM_SUSPENDED` | Stop tick, flush queue with `BTERR_STREAM_SUSPENDED`; state `BTSS_PREEMPTED` if `A2F_PREEMPTED`, else `BTSS_SUSPENDED` (`A2F_REMOTE_SUSPENDED` if not requested by us); AVRCP status PAUSED; HFP waiting for it → continue SCO setup. |
| `A2DP_SUBEVENT_STREAM_STOPPED`, `…_STREAM_RELEASED` | Flush, stop tick, state `A2S_IDLE` (signaling may stay up; the next open re-establishes the stream), handle → `BTSS_LOST`; AVRCP status STOPPED. |
| `A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED` | Clear `a2dp_cid`; handle `BTSS_LOST`; pending open fails `BTERR_NOTCONNECTED` (unless `BTSOF_WAIT`: keeps waiting). |
| `A2DP_SUBEVENT_COMMAND_REJECTED` | Completes pending control request with `BTERR_REJECTED`. |
| `A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW` | `aud_a2dp_send_now()`. |
| other capability sub-events | Ignored (logged at debug level). |

#### A2DP state machine

```
A2S_IDLE --open/connect--> A2S_CONNECTING --STREAM_ESTABLISHED--> A2S_CONFIGURED (BTSS_OPEN)
A2S_CONNECTING --failure/timeout 15 s--> A2S_IDLE (open fails)
A2S_CONFIGURED --START--> A2S_STARTING --STREAM_STARTED--> A2S_STREAMING
A2S_STREAMING --SUSPEND | HFP preempt | sink SUSPEND--> A2S_SUSPENDING --STREAM_SUSPENDED--> A2S_CONFIGURED
A2S_CONFIGURED --open with other rate--> A2S_RECONFIGURING --STREAM_RECONFIGURED--> A2S_CONFIGURED
any --SIGNALING_CONNECTION_RELEASED / STREAM_RELEASED / ACL down--> A2S_IDLE (handle BTSS_LOST)
```

### 4.5 `aud_avrcp.c`

| Function | Behaviour |
|---|---|
| `void aud_avrcp_packet_handler(…)` | `AVRCP_SUBEVENT_CONNECTION_ESTABLISHED`: store `avrcp_cid` (only for the A2DP device), `avrcp_target_support_event(cid, AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED)`, `…TRACK_CHANGED`, `avrcp_target_set_now_playing_info(cid, NULL, 0)`, current playback status, `avrcp_controller_enable_notification(cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED)`. `AVRCP_SUBEVENT_CONNECTION_RELEASED`: clear cid, `abs_volume_supported = 0`. |
| `void aud_avrcp_target_handler(…)` | `AVRCP_SUBEVENT_PLAY_STATUS_QUERY` → `avrcp_target_play_status(cid, 0xFFFFFFFF, 0xFFFFFFFF, status)`. `AVRCP_SUBEVENT_OPERATION` → post `BTEVT_AVRCP_KEY {op, pressed}` for every operation id (`avrcp_operation_id_t`: PLAY, PAUSE, STOP, FORWARD, BACKWARD, FAST_FORWARD, REWIND, VOLUME_UP, VOLUME_DOWN, MUTE…). **The keys never change the stream state** (Amiga players do not know about them; a suspended stream would only mute the player). Exception: PLAY while the A2DP handle is open and the stream is `BTSS_SUSPENDED` by the sink → `a2dp_source_start_stream()` so audio resumes. |
| `void aud_avrcp_controller_handler(…)` | `AVRCP_SUBEVENT_NOTIFICATION_STATE` (VOLUME_CHANGED enabled) → `abs_volume_supported = 1`, `BTSOF_ABSVOLUME`, send the stored volume with `avrcp_controller_set_absolute_volume`. `AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED` → `volume = value`, post `BTEVT_AUDIOVOLUME`, complete WAITSTATE requests. `AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE` → store the accepted value. |
| `void aud_avrcp_set_status(avrcp_playback_status_t)` | `avrcp_target_set_playback_status()` if connected. |

### 4.6 `aud_hfp.c`

| Function | Behaviour |
|---|---|
| `BTErr aud_hfp_open(struct AudStream *, const bd_addr_t a, UBYTE flags)` | No SLC → `hfp_ag_establish_service_level_connection(a)` (`HFS_SLC_CONNECTING`); SLC up → `aud_hfp_continue()`. 10 s timer for the whole open. |
| `static void aud_hfp_continue(void)` | If A2DP streams to the same address → `aud_a2dp_preempt(TRUE)`, `HFS_WAIT_A2DP_SUSPEND` (max 1 s, then proceed anyway); then `hfp_ag_establish_audio_connection(acl)` (`HFS_AUDIO_CONNECTING`). |
| `void aud_hfp_packet_handler(…)` | `HCI_EVENT_HFP_META` (`src/classic/hfp_ag.h`): `HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_ESTABLISHED` (store `acl`, addr; continue open or complete waiting opens); `…_RELEASED` (handle `BTSS_LOST`, fail open); `HFP_SUBEVENT_AUDIO_CONNECTION_ESTABLISHED` (status ≠ 0 → if `hfp_subevent_audio_connection_established_get_negotiated_codec` was mSBC BTstack falls back to CVSD itself on retry (`sco_for_msbc_failed`): retry once, then fail `BTERR_REJECTED`; else store `sco`, `codec`, `sco_payload = hci_get_sco_packet_length_for_connection(sco) - 3`, reset rings, reply STREAMOPEN, `hci_request_sco_can_send_now_event_for_con_handle(sco)`; start the 2 s VR-fallback watch); `HFP_SUBEVENT_AUDIO_CONNECTION_RELEASED` (handle open → if within 2 s of establishment and VR fallback not tried → `hfp_ag_activate_voice_recognition(acl)` (headsets that only open the microphone for voice recognition) else `BTSS_LOST`; closing → `aud_a2dp_preempt(FALSE)`); `HFP_SUBEVENT_SPEAKER_VOLUME` / `…_MICROPHONE_VOLUME` (store, post `BTEVT_AUDIOVOLUME`, wake WAITSTATE); `HFP_SUBEVENT_HF_INDICATOR` (id 2 → `BTEVT_BATTERY`); `HFP_SUBEVENT_APPLE_BATTERY_LEVEL` → `BTEVT_BATTERY`; `HFP_SUBEVENT_VOICE_RECOGNITION_ACTIVATED/DEACTIVATED`, `HFP_SUBEVENT_CALL_ANSWERED`, `HFP_SUBEVENT_CALL_TERMINATED`, `HFP_SUBEVENT_PLACE_CALL_WITH_NUMBER` (→ `hfp_ag_outgoing_call_rejected()`), `HFP_SUBEVENT_TRANSMIT_DTMF_CODES` (→ `hfp_ag_send_dtmf_code_done`) → `BTEVT_HFPKEY`. Headset-initiated voice recognition with no HFP handle open: post the event, release audio after 1 s. |
| `void aud_hfp_sco_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t n)` | Registered with `hci_register_sco_packet_handler`. Handle must equal `sco`. Record `{ (pkt[1]>>4)&3, n-3, pkt+3 }` appended to the RX ring; ring full → drop the oldest record, `overruns++`. Completes pending STREAMREADs (§3). For CVSD, if the TX ring is short of one payload → `hci_request_sco_can_send_now_event_for_con_handle()` so silence is sent (implicit SCO flow control gives one TX slot per RX packet). |
| `void aud_hfp_send_sco(hci_con_handle_t)` | On `HCI_EVENT_SCO_CAN_SEND_NOW`: `hci_reserve_packet_buffer()`, `p = hci_get_outgoing_packet_buffer()`, `little_endian_store_16(p, 0, sco)`, `p[2] = sco_payload`; payload from the TX ring; ring short: CVSD → zeros (silence), mSBC → release the buffer (`hci_release_packet_buffer()`) and do not send (no busy loop; next request comes from the next STREAMWRITE). `hci_send_sco_packet_buffer(sco_payload + 3)`; re-request if the ring still has ≥ one payload; complete pending HFP writes whose data now fits. |
| `void aud_hfp_write(struct IOBTReq *)` | Validates alignment (§3); copies as much as fits into the TX ring; reply when all copied, else keep pending (`writeq`); request can-send-now if not waiting. |
| `void aud_hfp_read(struct IOBTReq *)` | `io_Length < 2 + sco_payload` → `BTERR_BADPARAM`; queued in `readq`; fill from RX ring immediately if possible. |
| `void aud_hfp_close(void)` | `hfp_ag_release_audio_connection(acl)` (`HFS_AUDIO_RELEASING`), flush queues with `IOERR_ABORTED`; on release → `aud_a2dp_preempt(FALSE)`. SLC kept. |
| `void aud_hfp_set_gain(UBYTE spk, UBYTE mic)` | `hfp_ag_set_speaker_gain`, `hfp_ag_set_microphone_gain`. |
| `void aud_hfp_force_cvsd(void)` | `hfp_ag_init_codecs(1, {HFP_CODEC_CVSD})`, release audio, re-establish (`HFF_FORCE_CVSD` until the handle closes, then restore the codec list). |

#### HFP state machine

```
HFS_IDLE --open--> HFS_SLC_CONNECTING --SLC_ESTABLISHED--> HFS_SLC_UP
HFS_SLC_UP --open--> [A2DP same device streaming?] HFS_WAIT_A2DP_SUSPEND --SUSPENDED or 1 s--> HFS_AUDIO_CONNECTING
HFS_AUDIO_CONNECTING --AUDIO_ESTABLISHED ok--> HFS_AUDIO_ON (BTSS_STREAMING)
HFS_AUDIO_CONNECTING --error--> retry once (CVSD) --error--> HFS_SLC_UP (open fails) + A2DP resumed
HFS_AUDIO_ON --close--> HFS_AUDIO_RELEASING --AUDIO_RELEASED--> HFS_SLC_UP + A2DP resumed
HFS_AUDIO_ON --AUDIO_RELEASED by headset--> (VR fallback once) or BTSS_LOST
any --SLC_RELEASED / ACL down--> HFS_IDLE (handle BTSS_LOST, A2DP resume if still connected)
```

### 4.7 `aud_stream.c`

| Function | Behaviour |
|---|---|
| `const struct DevHandler aud_dev_handlers[]` | `{BTCMD_STREAMOPEN, aud_cmd_open}`, `{BTCMD_STREAMWRITE, aud_cmd_write}`, `{BTCMD_STREAMREAD, aud_cmd_read}`, `{BTCMD_STREAMCTRL, aud_cmd_ctrl}`, `{BTCMD_STREAMCLOSE, aud_cmd_close}`, `{0, NULL}`. |
| `void aud_cmd_open(struct IOBTReq *)` | Checks `io_Length`, kind; `aud_resolve_device()`; if none and `BTSOF_WAIT` → pending in the slot; not connected and no `BTSOF_CONNECT` → `BTERR_NOTCONNECTED` (or wait). A2DP: refuses with `BTERR_BANDWIDTH` if the UART baud is below 460800 (§6.1). Allocates the slot, sets handle, calls `aud_a2dp_open` / `aud_hfp_open`; registers `aud_abort` with P7 (`dev_set_abort`). |
| `void aud_cmd_write(struct IOBTReq *)`, `aud_cmd_read` | Handle lookup (`BTERR_BADPARAM` if stale), state `BTSS_LOST` → `BTERR_STREAM_CLOSED`; dispatch to kind. |
| `void aud_cmd_ctrl(struct IOBTReq *)` | `BTSCTL_*` per §3. `REPORTSTATS` → `BT_LOG(INFO, "aud", …)` with load and underruns. |
| `void aud_cmd_close(struct IOBTReq *)` | Abort all requests of the handle, kind close, free slot (generation++), event `BTSS_CLOSED`. |
| `void aud_abort(struct IOBTReq *)` | Called by P7 on `AbortIO` (BT task): removes the request from whichever list holds it, replies `IOERR_ABORTED`. |
| `void aud_stream_set_state(UBYTE slot, UBYTE st)` | Updates state, completes WAITSTATE requests, posts `BTEVT_STREAMSTATE`. |
| `void aud_stream_link_lost(hci_con_handle_t)` | ACL loss → both kinds on that link `BTSS_LOST`, queues flushed with `BTERR_STREAM_CLOSED`. |

Arbitration rules (one place, here): HFP open on device X preempts A2DP only if A2DP streams to X;
A2DP to device Y while HFP is on X is allowed (radio permitting); HFP close resumes A2DP only if it
was preempted by this HFP session and its handle is still open. A2DP START while preempted →
`BTERR_BUSY`.

### 4.8 Events for `struct BTEvent` (needs given to P7)

| Type | Fields (in the small union) |
|---|---|
| `BTEVT_STREAMSTATE` | `handle`, `address`, `UBYTE kind, state, codec; UBYTE reason (BTErr low byte or 0); ULONG sample_rate` |
| `BTEVT_AVRCPKEY` | `address`, `UBYTE op (AVRCP operation id), UBYTE pressed` |
| `BTEVT_AUDIOVOLUME` | `address`, `UBYTE kind, UBYTE what (0 speaker/A2DP volume, 1 microphone), UBYTE value, UBYTE max (127 or 15)` |
| `BTEVT_HFPKEY` | `address`, `UBYTE action (BTHFP_ANSWER, BTHFP_HANGUP, BTHFP_VR_ON, BTHFP_VR_OFF, BTHFP_DIAL, BTHFP_DTMF), UBYTE arg` |
| `BTEVT_BATTERY` | `address`, `UBYTE percent, UBYTE source (BTBATT_HFP, BTBATT_APPLE, …)` — shared with P4 (HID battery) |

Union payload needed by P6: 8 bytes (`STREAMSTATE`).

---

## 5. AHI driver design (`ahi/`)

### 5.1 Library and LVOs (`bta_lib.c`)

- Name `boingtooth.audio`, `struct Resident` with `RTF_AUTOINIT`, `NT_LIBRARY`, version **4**
  (AHI rule: the driver version is the AHI version whose features it uses — V4 for
  `ahiac_PreTimer/PostTimer`; see Contract issue C7), revision = BoingTooth build number, ID string
  `boingtooth.audio 4.<rev> (<date>) BoingTooth`.
- `struct BTALibBase { struct Library lib; BPTR seglist; struct ExecBase *sys; struct Library *utility;
  struct SignalSemaphore lock; UBYTE alloc_count; }`. Init opens `utility.library` V37 (`CallHookPkt`,
  `GetTagData`); fails the init only if that fails. `boingtooth.device` is **not** opened at init.
- Expunge: refused (delayed) while `alloc_count > 0` or `lib_OpenCnt > 0`.
- Function table (offsets in order, per `ahi_sub.sfd` of the AHI SDK; F3 checks them against the
  SDK headers): Open, Close, Expunge, Null, `AHIsub_AllocAudio(tags A1, ctrl A2)`,
  `AHIsub_FreeAudio(ctrl A2)`, `AHIsub_Disable(ctrl A2)`, `AHIsub_Enable(ctrl A2)`,
  `AHIsub_Start(flags D0, ctrl A2)`, `AHIsub_Update(flags D0, ctrl A2)`, `AHIsub_Stop(flags D0, ctrl A2)`,
  `AHIsub_SetVol(ch D0, vol D1, pan D2, ctrl A2, flags D3)`, `AHIsub_SetFreq(ch D0, freq D1, ctrl A2, flags D2)`,
  `AHIsub_SetSound(ch D0, sound D1, offset D2, length D3, ctrl A2, flags D4)`, `AHIsub_SetEffect(effect A0, ctrl A2)`,
  `AHIsub_LoadSound(sound D0, type D1, info A0, ctrl A2)`, `AHIsub_UnloadSound(sound D0, ctrl A2)`,
  `AHIsub_GetAttr(attr D0, arg D1, def D2, tags A1, ctrl A2)`, `AHIsub_HardwareControl(attr D0, arg D1, ctrl A2)`.
  Stubs use Bebbo `register … __asm("d0")` parameters and call the C bodies in `bta_sub.c`.

### 5.2 Driver data (`bta_internal.h`)

```c
enum BtaRoute { BR_NULL, BR_A2DP, BR_HFP };           /* where playback goes now */
enum BtaDevState { BD_OFFLINE, BD_OPENING, BD_WAITING, BD_OPEN, BD_STARTING, BD_STREAMING,
                   BD_SUSPENDED, BD_PREEMPTED };

struct BtaChunkBuf { struct IOBTReq io; UBYTE busy; UBYTE data[BTCHUNK_HDRSIZE + 1024]; };
struct BtaScoBuf   { struct IOBTReq io; UBYTE busy; UBYTE data[512]; };

struct BtaDriver {                               /* ahiac_DriverData */
    struct AHIAudioCtrlDrv *ac;
    struct BTALibBase *base;
    struct Task *task;  struct Task *creator;
    BYTE sig_ctl;                                 /* Start/Stop/Update/HardwareControl → task */
    struct SignalSemaphore hooklock;              /* AHIsub_Disable/Enable */
    volatile UWORD req_flags;                     /* BTA_REQ_PLAY_ON/OFF, REC_ON/OFF, UPDATE, VOLUME, GAIN, QUIT */
    volatile UWORD active;                        /* AHISF_PLAY | AHISF_RECORD as running */
    volatile ULONG out_volume, in_gain;           /* Fixed 16.16, from HardwareControl */
    /* device */
    struct MsgPort *port;  struct IOBTReq *ctl_io, *open_io, *wait_io, *hfp_open_io, *hfp_wait_io;
    ULONG a2dp_handle, hfp_handle;
    struct BTStreamParams a2dp_par, hfp_par;
    UBYTE a2dp_state, hfp_state, route;
    /* timing */
    struct timerequest *tr;  struct MsgPort *tport;  UBYTE timer_busy;
    ULONG idle_since_ms;                          /* for the 5 s idle suspend */
    /* mixing */
    APTR mixbuf;  ULONG mixbuf_frames;            /* MaxBuffSamples, 16 or 32-bit stereo */
    WORD *pcm_fifo;  ULONG fifo_size, fifo_rd, fifo_wr;   /* stereo S16 at MixFreq */
    struct BtaResampler rs_play, rs_rec;
    /* A2DP */
    btstack_sbc_encoder_bluedroid_t sbc;  const btstack_sbc_encoder_t *sbc_if;
    UBYTE bitpool, bp_min, bp_max, bp_start;  ULONG bp_last_change;
    struct BtaChunkBuf chunk[4];  UBYTE chunks_out;
    WORD *enc_in;                                 /* blocks*subbands*2 samples at A2DP rate */
    /* HFP */
    btstack_sbc_decoder_bluedroid_t msbc_dec; const btstack_sbc_decoder_t *msbc_dec_if;
    btstack_sbc_encoder_bluedroid_t msbc_enc; hfp_codec_t hfp_codec;
    btstack_cvsd_plc_state_t cvsd_plc;
    struct BtaScoBuf rx[3], tx[3];
    WORD *hfp_pcm;  ULONG hfp_pcm_count;          /* decoded mono at 8/16 kHz */
    WORD *recbuf[2]; UBYTE rec_cur; ULONG rec_frames;   /* AHIST_S16S at MixFreq */
    ULONG msbc_good, msbc_bad, msbc_window_start;
    /* statistics */
    ULONG enc_eclocks, wall_eclocks, underruns;  ULONG stats_last;
};
```

Global (library base): `alloc_count` — **one** allocation at a time (a second `AllocAudio`
returns `AHISF_ERROR`; the device has one A2DP stream).

### 5.3 `AHIsub_*` (`bta_sub.c`)

| Function | Behaviour |
|---|---|
| `ULONG AHIsub_AllocAudio(struct TagItem *tags, struct AHIAudioCtrlDrv *ac)` | `alloc_count` busy → `AHISF_ERROR`. Allocates `BtaDriver` (`MEMF_PUBLIC|MEMF_CLEAR`), stores in `ac->ahiac_DriverData`. Rounds `ahiac_MixFreq` to the nearest supported rate (§5.6). Creates the slave task (`CreateNewProc`, name `boingtooth.audio`, priority 5, stack 16 KB) and waits for its start-up signal: the task opens `boingtooth.device` unit 0 and the timer; failure → `AHISF_ERROR`. Returns `AHISF_MIXING|AHISF_TIMING|AHISF_KNOWSTEREO|AHISF_KNOWHIFI|AHISF_CANRECORD`. Stream opening is asynchronous (task). |
| `void AHIsub_FreeAudio(ac)` | Safe if AllocAudio never ran or failed: if `DriverData` → `BTA_REQ_QUIT`, wait for the task's exit signal, free everything, `alloc_count = 0`. |
| `void AHIsub_Disable(ac)` / `AHIsub_Enable(ac)` | `ObtainSemaphore` / `ReleaseSemaphore(&hooklock)` (nesting allowed; the task holds the same semaphore while calling any AHI hook, so no hook runs after Disable returns). |
| `ULONG AHIsub_Start(ULONG flags, ac)` | Sets `BTA_REQ_PLAY_ON` / `BTA_REQ_REC_ON`, `Signal(task)`. Repeated Start is harmless. Returns `AHIE_OK` (buffers are allocated by the task beforehand at AllocAudio from `ahiac_MaxBuffSamples`; if the allocation failed AllocAudio already returned `AHISF_ERROR`). |
| `void AHIsub_Update(ULONG flags, ac)` | Interrupt safe: `BTA_REQ_UPDATE`, `Signal`. The task rereads `ahiac_PlayerFunc`, `MixerFunc`, `SamplerFunc`, `BuffSamples`. |
| `void AHIsub_Stop(ULONG flags, ac)` | Sets `PLAY_OFF` / `REC_OFF`, signals, waits for acknowledgement (the task stops calling hooks before acknowledging). Safe without Start. |
| `SetVol`, `SetFreq`, `SetSound`, `SetEffect`, `LoadSound`, `UnloadSound` | Return `AHIS_UNKNOWN` (AHI does it in software). |
| `LONG AHIsub_GetAttr(ULONG attr, LONG arg, LONG def, struct TagItem *tags, ac)` | `AHIDB_Bits` 16; `AHIDB_MaxChannels` def; `AHIDB_Frequencies` 7; `AHIDB_Frequency` table[arg]; `AHIDB_Index` nearest index; `AHIDB_Author` "BoingTooth project"; `AHIDB_Copyright` "MPL-2.0; BTstack codecs: BlueKitchen license, non-commercial"; `AHIDB_Version` ID string; `AHIDB_Annotation` "Bluetooth A2DP/HFP. High latency (150-250 ms)."; `AHIDB_Record` TRUE; `AHIDB_FullDuplex` TRUE; `AHIDB_Realtime` TRUE (see C12); `AHIDB_MaxRecordSamples` 2048; `AHIDB_MinMonitorVolume`/`Max` 0/0; `AHIDB_MinInputGain`/`Max` 0x0/0x10000; `AHIDB_MinOutputVolume`/`Max` 0x0/0x10000; `AHIDB_Inputs` 1, `AHIDB_Input` "Headset microphone"; `AHIDB_Outputs` 1, `AHIDB_Output` "Bluetooth headphones"; else `def`. Works with `ac` NULL or not allocated. |
| `LONG AHIsub_HardwareControl(ULONG attr, LONG arg, ac)` | Interrupt safe (store + `Signal` only). `AHIC_OutputVolume` → `out_volume`, `BTA_REQ_VOLUME`, TRUE; `_Query` → value. `AHIC_InputGain` → `in_gain`, `BTA_REQ_GAIN`, TRUE; `_Query`. `AHIC_Input`/`AHIC_Output` accept 0 only; `_Query` 0. `AHIC_MonitorVolume` FALSE; `_Query` 0. Unknown → FALSE. |

### 5.4 Driver task (`bta_task.c`)

| Function | Behaviour |
|---|---|
| `void bta_task_entry(void)` | Gets `BtaDriver` from `tc_UserData`, creates port/IO requests, opens the device and `timer.device` `UNIT_MICROHZ`, signals the creator (ok/fail), then `bta_loop()`; on exit aborts and waits for every outstanding request, `STREAMCLOSE` both handles, closes devices, signals the creator, `Forbid()` + exits. |
| `static void bta_loop(struct BtaDriver *)` | `Wait(sig_ctl | port | tport | SIGBREAKF_CTRL_C)`; processes control flags; handles every completed request (`GetMsg`) by its role (open, waitstate, chunk, sco tx, sco rx, timer); then `bta_pump()`. |
| `static void bta_open_a2dp(struct BtaDriver *, BOOL first)` | `STREAMOPEN` A2DP, address zero, flags `first ? BTSOF_CONNECT|BTSOF_WAIT : BTSOF_WAIT`, preferred rate = MixFreq if 44100/48000 else 44100. On success: configure the SBC encoder (`btstack_sbc_encoder_bluedroid_init_instance`, `configure(SBC_MODE_STANDARD, blocks, subbands, alloc, rate, start_bp, mode)`), set `bitpool = bsp_SbcBitpool`, resampler MixFreq→rate, absolute volume flag, then a `WAITSTATE` request is kept outstanding. On failure other than `BTERR_NOMEM`/abort → retry with `BTSOF_WAIT` (pending until a sink connects). |
| `static void bta_start_hfp(struct BtaDriver *)` | On `REC_ON`: `STREAMOPEN` HFP with the A2DP device's address (`a2dp_par.bsp_Address`, zero if none), flags `BTSOF_CONNECT`. Until it completes recording delivers silence paced by the timer. On success: codec setup (§5.5), route `BR_HFP`, 3 `STREAMREAD`s outstanding, `WAITSTATE` on the HFP handle. Failure: keep silence, retry after 10 s while recording. |
| `static void bta_stop_hfp(struct BtaDriver *)` | `REC_OFF`: abort reads/writes, `STREAMCLOSE` HFP; route back to `BR_A2DP` when the A2DP `WAITSTATE` reports `BTSS_OPEN/STREAMING`; issue `BTSCTL_START` if playing. |
| `static void bta_pump(struct BtaDriver *)` | Route `BR_A2DP` and playing: while `chunks_out < 3` and a free chunk buffer → `bta_a2dp_fill_chunk()` + `STREAMWRITE`. Route `BR_HFP`: driven by RX completion (§5.5). Route `BR_NULL` and playing or recording: timer request of one chunk period (20 ms); on expiry mix one period and discard (playback) / deliver silence (recording). |
| `static void bta_mix(struct BtaDriver *, ULONG frames_needed)` | While FIFO < `frames_needed`: `ObtainSemaphore(hooklock)`; `CallHookPkt(ahiac_PlayerFunc, ac, NULL)`; if `ahiac_PreTimer` and it returns TRUE → silence of `BuffSamples` else `CallHookPkt(ahiac_MixerFunc, ac, mixbuf)`; `ahiac_PostTimer`; release; convert (`AHIACB_HIFI` → 32→16 with saturation) and append `BuffSamples` stereo frames to the FIFO. |
| `static void bta_handle_waitstate(…)` | A2DP: `STREAMING` → route `BR_A2DP` (unless HFP active), `SUSPENDED/PREEMPTED/OPEN` → stop issuing writes; while playing and `OPEN`/`SUSPENDED` **by us** → `BTSCTL_START`; `SUSPENDED` by the sink → wait (honour the user's pause) until a later Start(PLAY) or the stream restarts; `LOST` → `STREAMCLOSE`, `bta_open_a2dp(FALSE)`. Volume changes → `out_volume` (abs volume, 0..127 → 0..0x10000). Re-issue WAITSTATE. |
| `static void bta_idle(…)` | Play stopped for 5 s (`idle_since_ms`) and A2DP streaming → `BTSCTL_SUSPEND` (saves radio and battery; startup of the next sound costs 0.3–1 s, typical for sinks). |
| `static void bta_stats(…)` | Every 10 s while streaming: `BTSCTL_REPORTSTATS` with encode load (`enc_eclocks*1000/wall_eclocks`) and underruns. |

Driver task state (per stream, mirrored from `BTSS_*`):

```
BD_OFFLINE --AllocAudio--> BD_OPENING --open ok--> BD_OPEN --Start(PLAY)--> BD_STARTING --> BD_STREAMING
BD_OPENING --no device--> BD_WAITING (pending open with BTSOF_WAIT) --sink connects--> BD_OPEN
BD_STREAMING --Stop(PLAY)+5 s--> BD_SUSPENDED --Start(PLAY)--> BD_STARTING
BD_STREAMING --Start(RECORD)--> BD_PREEMPTED (route BR_HFP) --Stop(RECORD)--> BD_STARTING --> BD_STREAMING
any --LOST--> BD_WAITING
Playback is always consumed: BR_NULL (timer paced) whenever no stream carries it.
```

### 5.5 Playback and recording paths

**A2DP (`bta_a2dp.c`)**

| Function | Behaviour |
|---|---|
| `void bta_a2dp_setup(struct BtaDriver *, const struct BTStreamParams *)` | Encoder configure; `enc_in` sized `blocks*subbands*channels`; `bp_min = max(bsp_SbcMinBitpool, 18)`, `bp_max = bsp_SbcMaxBitpool`, `bitpool = bp_start = bsp_SbcBitpool`. |
| `BOOL bta_a2dp_fill_chunk(struct BtaDriver *, struct BtaChunkBuf *)` | For `bsp_FramesPerChunk` frames: ensure the FIFO holds enough MixFreq frames for `blocks*subbands` output samples (`bta_mix`), resample into `enc_in`, apply software volume if no absolute volume, set `sbc.params.s16BitPool = bitpool` (changing the bitpool between frames needs no re-init: `SBC_Encoder` reads `s16BitPool` per frame and recomputes `u16PacketLength`, `3rd-party/bluedroid/encoder/srce/sbc_packing.c`), `sbc_if->encode_signed_16()`, append `sbc_if->sbc_buffer_length()` bytes; stop early if the next frame at the current bitpool would exceed `bsp_MaxChunkBytes`. Fills the header (`bach_SbcHeader = frames`). Measures encode time with `ReadEClock`. |
| `void bta_a2dp_on_reply(struct BtaDriver *, struct IOBTReq *)` | `io_Error == BTERR_STREAM_SUSPENDED` → route off; status word: `BTWS_CONGESTED` or `BTWS_DROPPED` → `bitpool = max(bp_min, bitpool-4)` at most once per second; 5 s without congestion → `bitpool = min(bp_start, bitpool+2)`. `BTWS_UNDERRUN` → `underruns++` (driver was late: logged). |

**HFP (`bta_hfp.c`)**

| Function | Behaviour |
|---|---|
| `void bta_hfp_setup(struct BtaDriver *, const struct BTStreamParams *)` | CVSD: `btstack_cvsd_plc_init(&cvsd_plc)`, rate 8000. mSBC: `msbc_dec_if = btstack_sbc_decoder_bluedroid_init_instance(&msbc_dec)`, `configure(&msbc_dec, SBC_MODE_mSBC, bta_hfp_pcm_cb, d)`; `hfp_codec_init_msbc_with_codec(&hfp_codec, btstack_sbc_encoder_bluedroid_init_instance(&msbc_enc), &msbc_enc)`; rate 16000. Resamplers: `rs_rec` hfp→MixFreq, `rs_play` MixFreq→hfp with low-pass. |
| `void bta_hfp_on_read(struct BtaDriver *, struct BtaScoBuf *)` | Walk records. CVSD: `n = len/2` samples, `little_endian`→host conversion, `btstack_cvsd_plc_process_data(&cvsd_plc, status != 0, in, n, out)` (records of up to 60 samples, `CVSD_FS`). mSBC: `msbc_dec_if->decode_signed_16(&msbc_dec, status, data, len)` → `bta_hfp_pcm_cb` collects 120-sample frames; counts good/bad from `msbc_dec.good_frames_nr/bad_frames_nr`. Then: (1) recording on → resample to MixFreq, apply `in_gain`, duplicate to stereo into `recbuf[rec_cur]`; when ≥ 512 frames (or at the end of this read) → `CallHookPkt(ahiac_SamplerFunc, ac, &msg{AHIST_S16S, buf, frames})` under `hooklock`, swap buffers (a buffer is not reused until the hook was called again). (2) TX: produce exactly as many 8/16 kHz samples as were decoded: mix (`bta_mix`) at MixFreq if playing (silence otherwise), downmix L+R/2, low-pass + resample, CVSD → store as 16-bit little-endian; mSBC → `hfp_codec_encode_audio_frame()` per 120 samples, `hfp_codec_read_from_stream()` 60-byte frames; `STREAMWRITE` on a free TX buffer. (3) re-issue the `STREAMREAD`. |
| `static void bta_hfp_pcm_cb(int16_t *data, int n, int ch, int rate, void *ctx)` | Appends decoded mSBC samples to `hfp_pcm`. |
| `void bta_hfp_check_quality(struct BtaDriver *)` | mSBC: in the first 2 s, > 90 % bad frames → `BTSCTL_FORCECVSD` once (mSBC over HCI on BCM4345C0 is UNVERIFIED; this is the run-time fallback). |

**DSP (`bta_dsp.c`)**

| Function | Behaviour |
|---|---|
| `void bta_rs_init(struct BtaResampler *, ULONG in_rate, ULONG out_rate, UBYTE channels, BOOL lowpass)` | Step = in/out in 16.16 fixed point; identity if equal. `lowpass` when downsampling: biquad (Q14 coefficients, cutoff 0.45 × out_rate) before interpolation. |
| `ULONG bta_rs_process(struct BtaResampler *, const WORD *in, ULONG in_frames, WORD *out, ULONG max_out)` | Linear interpolation, state (phase, last sample) kept across calls; returns frames written. |
| `ULONG bta_rs_need(const struct BtaResampler *, ULONG out_frames)` | Input frames needed for `out_frames` output frames. |
| `void bta_conv32to16(const LONG *in, WORD *out, ULONG samples)` | HiFi: `>>16` with rounding and saturation. |
| `void bta_downmix(const WORD *st, WORD *mono, ULONG frames)`, `bta_dup_stereo(const WORD *, WORD *, ULONG)` | |
| `void bta_gain(WORD *s, ULONG n, ULONG fixed16)` | Saturating scale; identity at 0x10000. Gain ≤ 0x10000 (the clamped range) uses 32-bit products (no saturation can occur); a larger value takes the 64-bit saturating path. |
| `void bta_swap16(WORD *s, ULONG n)` | Host ↔ little-endian for CVSD. |

**Glue (`bta_glue.c`)**: `uint32_t btstack_min(uint32_t a, uint32_t b)`; `void bta_assert_failed(const char *file, int line)` (counts the failure, logs it in the next `REPORTSTATS`, continues; all codec inputs are validated before the call so asserts are not expected).

### 5.6 Modes, rates, mode file

Supported mixing rates (`AHIDB_Frequencies` table): 8000, 11025, 16000, 22050, 32000, 44100, 48000.

`ahi/BOINGTOOTH.s` (vasm, `-Fbin`, includes the AHI SDK `devices/ahi.i`) builds `FORM AHIM` with:
- `AUDN` "boingtooth"
- `AUDM` mode 1: `AHIDB_AudioID 0x0B700001`, `AHIDB_Name "BoingTooth:HiFi 16 bit stereo++"`,
  `AHIDB_Volume TRUE`, `AHIDB_Panning TRUE`, `AHIDB_Stereo TRUE`, `AHIDB_HiFi TRUE`,
  `AHIDB_MultTable FALSE`, `AHIDB_Record TRUE`, `AHIDB_FullDuplex TRUE`, `AHIDB_Realtime TRUE`.
- `AUDM` mode 2: `AHIDB_AudioID 0x0B700002`, `"BoingTooth:16 bit stereo++"`, same with `AHIDB_HiFi FALSE`.

The audio ID's upper word `0x0B70` is a choice (Contract issue C6).

### 5.7 BTstack files compiled into `boingtooth.audio`

From `third_party/btstack` (never modified):
- `src/classic/btstack_sbc_bluedroid.c` (SBC/mSBC encoder and decoder instances)
- `src/classic/btstack_sbc_encoder_bluedroid.c` (deprecated global encoder API; referenced by `hfp_codec_init_msbc()` in `hfp_codec.c`, so it must link even though only the instance API is used)
- `src/classic/btstack_sbc_plc.c` (mSBC packet loss concealment)
- `src/classic/btstack_cvsd_plc.c` (CVSD packet loss concealment)
- `src/classic/hfp_codec.c` (mSBC encoder with H2 framing)
- `3rd-party/bluedroid/encoder/srce/*.c`: `sbc_analysis.c`, `sbc_dct.c`, `sbc_dct_coeffs.c`, `sbc_enc_bit_alloc_mono.c`, `sbc_enc_bit_alloc_ste.c`, `sbc_enc_coeffs.c`, `sbc_encoder.c`, `sbc_packing.c`
- `3rd-party/bluedroid/decoder/srce/*.c`: `alloc.c`, `bitalloc-sbc.c`, `bitalloc.c`, `bitstream-decode.c`, `decoder-oina.c`, `decoder-private.c`, `decoder-sbc.c`, `dequant.c`, `framing-sbc.c`, `framing.c`, `oi_codec_version.c`, `synthesis-8-generated.c`, `synthesis-dct8.c`, `synthesis-sbc.c` (`readsamplesjoint.inc` is included by them)

Include paths: `src`, `src/classic`, `3rd-party/bluedroid/encoder/include`,
`3rd-party/bluedroid/decoder/include`, `ahi` (for `ahi/btstack_config.h`, found before P2's).
Not compiled: `btstack_util.c` (needs `vsnprintf`/`printf`; only `btstack_min` is used → `bta_glue.c`).
`printf`/`fprintf` in these files are only under `OCTAVE_OUTPUT`, `LOG_FRAME_STATUS`, `OI_DEBUG`, which
stay undefined. Floating point (`btstack_sbc_plc.c`, `btstack_cvsd_plc.c`, decoder `dequant.c`,
`synthesis-dct8.c`) runs on the 68040 FPU, in the task only (never in an interrupt).

`ahi/btstack_config.h` (exact):

```c
#ifndef BTA_BTSTACK_CONFIG_H
#define BTA_BTSTACK_CONFIG_H
/* Codec-only build of BTstack files inside boingtooth.audio.
   Same feature set as boingtooth.device, without logging and with a non-fatal assert. */
#include "../src/port/btstack_config.h"
#undef ENABLE_LOG_DEBUG
#undef ENABLE_LOG_INFO
#undef ENABLE_LOG_ERROR
#undef ENABLE_PRINTF_HEXDUMP
#undef ENABLE_SEGGER_RTT
#undef HAVE_ASSERT
#ifndef ENABLE_HFP_WIDE_BAND_SPEECH
#define ENABLE_HFP_WIDE_BAND_SPEECH
#endif
void bta_assert_failed(const char *file, int line);
#define btstack_assert(c) do { if (!(c)) bta_assert_failed(__FILE__, __LINE__); } while (0)
#endif
```

Link: `-nostdlib`, P7's `src/common/libc_min.c` (`memcpy`, `memset`, `memmove`, `strlen`), `libgcc`
(64-bit arithmetic helpers), `amiga.lib`-free (library calls through inline pragmas/proto headers).

---

## 6. Budgets

### 6.1 Bandwidth (UART, 10 bits per byte)

SBC frame length (8 subbands, joint stereo): `4 + 8 + ceil((8 + blocks·bitpool)/8)`; 16 blocks →
`12 + ceil((8 + 16·bp)/8)`. Frames per second = rate / 128 (44.1 kHz: 344.5; 48 kHz: 375).

| Bitpool | Frame bytes | 44.1 kHz payload | 48 kHz payload |
|---|---|---|---|
| 53 (A2DP "high quality" 44.1) | 119 | 41.0 kB/s (328 kbit/s) | 44.6 kB/s |
| 51 (high quality 48) | 115 | 39.6 kB/s | 43.1 kB/s |
| 35 (middle quality) | 83 | 28.6 kB/s | 31.1 kB/s |
| 18 (driver floor) | 49 | 16.9 kB/s | 18.4 kB/s |

Per media packet overhead: H4 1 + ACL 4 + L2CAP 4 + RTP 12 + SBC header 1 = 22 bytes per
~7 frames (≈ 3 %). Budget rule in `aud_a2dp_update_caps()`: the largest bitpool ≤ 53 (≤ 51 at 48 kHz)
such that `frame_bytes · fps · 1.03 ≤ 0.5 · baud / 10` (A2DP takes at most half the UART; the rest
for HID, signaling and acknowledgements), further limited by the `AudioQuality` setting
(High 53, Medium 35, Low 24).

| UART baud | Byte rate | Half | Resulting cap 44.1 / 48 kHz |
|---|---|---|---|
| 3 000 000 | 300 kB/s | 150 kB/s | 53 / 51 |
| 2 000 000 | 200 kB/s | 100 kB/s | 53 / 51 |
| 921 600 | 92.2 kB/s | 46.1 kB/s | 53 / 51 (fits: 42.2 / 44.4 kB/s with overhead) |
| 460 800 | 46.1 kB/s | 23.0 kB/s | 25 / 22 |
| < 460 800 | — | — | A2DP refused (`BTERR_BANDWIDTH`) |

HFP (A2DP suspended meanwhile): CVSD 16 000 B/s payload each way; at 60-byte payloads 267 packets/s ×
(60+3+1) = 17.1 kB/s per direction, 34.2 kB/s both. mSBC: 8 000 B/s payload each way, ≈ 8.5 kB/s per
direction. Both fit at 921600.

The receive direction is the critical one for SCO (radio-paced, 3.75–7.5 ms). With hardware RTS/CTS
nothing is lost, but polling a 32-byte FIFO every 1 ms gives at most 32 kB/s average: enough for CVSD
(17.1 kB/s RX) only if the poll period really is ≤ 1 ms; the DMA receive path (STUDY §4.4) is
preferred. See Requirements on P1/P2.

### 6.2 Latency and buffering

| Stage | A2DP | HFP |
|---|---|---|
| AHI mix buffer (`BuffSamples`, AHI chooses ~20 ms) | ≤ 20 ms | ≤ 20 ms |
| Driver PCM FIFO | < 1 chunk (≤ 20 ms) | < 1 read (≤ 30 ms) |
| Outstanding writes (driver) | 3 chunks ≈ 60 ms (7 frames × 2.9 ms each at 44.1 kHz) | 3 × ≤ 30 ms TX |
| Device queue | normally ≤ 1 chunk; max 8 chunks ≈ 160 ms before dropping | TX ring 1024 B = 32 ms CVSD |
| Controller + air | 5–20 ms | 3.75–7.5 ms per packet |
| Sink jitter buffer | 100–200 ms (sink dependent, reported in `bsp_DelayUs` if supported) | headset, small |
| **Total (design target)** | **150–250 ms** (STUDY §6) | **60–100 ms** |

Recording delivery to AHI: `STREAMREAD` buffers of 512 bytes (8 CVSD records ≈ 30 ms; 8 mSBC
records = 60 ms), 3 outstanding; `SamplerFunc` called ≥ 15 times/s (AHI needs ≥ 4).

### 6.3 CPU and memory

No measurement exists yet. Work per second at 44.1 kHz stereo: 344.5 SBC frames × 256 samples of
analysis filtering + bit allocation + packing; resampling only when MixFreq ≠ stream rate. HFP:
mSBC 133 frames/s each way (encode + decode) plus PLC; CVSD only PLC. Design targets on the Pi 3A+
(F5 measures them with `BTSCTL_REPORTSTATS`): SBC encoding ≤ 15 % of the 68k CPU time, HFP ≤ 10 %.
The BT task (device side) does no signal processing: memcpy of ≤ 1 KB per media packet.

Memory: device side static ≈ 4 KB (rings, state) + IOBTReq queues (no copies); BTstack pools per
Requirements on P2. Driver: SBC encoder state ≈ 3 KB, decoder ≈ 6 KB, chunk buffers 4 × 1 KB,
SCO buffers 6 × 0.5 KB, PCM FIFO and mix buffer `MaxBuffSamples` × 8 bytes (32-bit stereo) plus
2048 frames × 4 bytes, record buffers 2 × 2048 × 4 bytes. All `MEMF_PUBLIC` (fast RAM), < 96 KB total.

---

## 7. BTstack APIs used (files in `third_party/btstack`)

| File | APIs |
|---|---|
| `src/classic/a2dp_source.h` | `a2dp_source_init`, `a2dp_source_register_packet_handler`, `a2dp_source_create_stream_endpoint`, `a2dp_source_finalize_stream_endpoint`, `a2dp_source_establish_stream`, `a2dp_source_reconfigure_stream_sampling_frequency`, `a2dp_source_start_stream`, `a2dp_source_pause_stream`, `a2dp_source_disconnect`, `a2dp_source_stream_endpoint_request_can_send_now`, `a2dp_max_media_payload_size`, `a2dp_source_stream_send_media_payload_rtp`, `a2dp_source_register_media_config_validator`, `a2dp_source_create_sdp_record`, `a2dp_source_deinit` |
| `src/classic/avdtp.h`, `avdtp_util.h`, `avdtp_source.h` | `avdtp_local_seid`, `avdtp_set_preferred_sampling_frequency`, `avdtp_source_register_delay_reporting_category`, `AVDTP_SBC_*`, `AVDTP_MEDIA_PAYLOAD_HEADER_SIZE` |
| `src/classic/avrcp.h` | `avrcp_init`, `avrcp_register_packet_handler`, `avrcp_connect`, `avrcp_disconnect`, `avrcp_deinit` |
| `src/classic/avrcp_target.h` | `avrcp_target_init`, `avrcp_target_register_packet_handler`, `avrcp_target_create_sdp_record`, `avrcp_target_support_event`, `avrcp_target_set_now_playing_info`, `avrcp_target_set_playback_status`, `avrcp_target_play_status`, `avrcp_target_deinit` |
| `src/classic/avrcp_controller.h` | `avrcp_controller_init`, `avrcp_controller_register_packet_handler`, `avrcp_controller_create_sdp_record`, `avrcp_controller_enable_notification`, `avrcp_controller_set_absolute_volume`, `avrcp_controller_deinit` |
| `src/classic/hfp_ag.h`, `hfp.h` | `hfp_ag_init`, `hfp_ag_init_supported_features`, `hfp_ag_init_codecs`, `hfp_ag_init_ag_indicators`, `hfp_ag_init_hf_indicators`, `hfp_ag_init_call_hold_services`, `hfp_ag_set_use_in_band_ring_tone`, `hfp_ag_register_packet_handler`, `hfp_ag_create_sdp_record_with_codecs`, `hfp_ag_establish_service_level_connection`, `hfp_ag_release_service_level_connection`, `hfp_ag_establish_audio_connection`, `hfp_ag_release_audio_connection`, `hfp_ag_set_speaker_gain`, `hfp_ag_set_microphone_gain`, `hfp_ag_activate_voice_recognition`, `hfp_ag_deactivate_voice_recognition`, `hfp_ag_outgoing_call_rejected`, `hfp_ag_send_dtmf_code_done`, `hfp_ag_deinit`; `HFP_CODEC_CVSD/MSBC`, `HFP_AGSF_*` |
| `src/hci.h` | `hci_add_event_handler`, `hci_register_sco_packet_handler`, `hci_set_sco_voice_setting`, `hci_extended_sco_link_supported`, `hci_get_sco_packet_length_for_connection`, `hci_request_sco_can_send_now_event_for_con_handle`, `hci_reserve_packet_buffer`, `hci_release_packet_buffer`, `hci_get_outgoing_packet_buffer`, `hci_send_sco_packet_buffer` |
| `src/classic/sdp_server.h`, `sdp_util.h` | `sdp_register_service`, `sdp_unregister_service`, `sdp_create_service_record_handle`, `de_get_len` |
| `src/btstack_run_loop.h` | `btstack_run_loop_set_timer`, `…_set_timer_handler`, `…_add_timer`, `…_remove_timer`, `btstack_run_loop_get_time_ms` |
| `src/btstack_event.h`, `src/btstack_defines.h` | `HCI_EVENT_A2DP_META`/`AVRCP_META`/`HFP_META`, `HCI_EVENT_SCO_CAN_SEND_NOW`, sub-events and getters listed in §4 |
| `src/btstack_util.h` | `little_endian_store_16`, `little_endian_read_16`, `bd_addr_cmp`, `bd_addr_copy` (device side) |
| Driver: `src/classic/btstack_sbc.h`, `btstack_sbc_bluedroid.h`, `hfp_codec.h`, `btstack_cvsd_plc.h`, `btstack_sbc_plc.h` | `btstack_sbc_encoder_bluedroid_init_instance`, `->configure`, `->encode_signed_16`, `->sbc_buffer_length`, `->num_audio_frames`, `btstack_sbc_decoder_bluedroid_init_instance`, `->configure`, `->decode_signed_16`, `hfp_codec_init_msbc_with_codec`, `hfp_codec_num_audio_samples_per_frame`, `hfp_codec_can_encode_audio_frame_now`, `hfp_codec_encode_audio_frame`, `hfp_codec_num_bytes_available`, `hfp_codec_read_from_stream`, `btstack_cvsd_plc_init`, `btstack_cvsd_plc_process_data` |

---

## 8. Error handling

| Situation | Handling |
|---|---|
| No default audio device | `STREAMOPEN` → `BTERR_NODEVICE`, or pending with `BTSOF_WAIT`; the AHI driver plays into the null sink meanwhile. |
| Page/connection failure, sink rejects configuration | Open fails (`BTERR_NOTCONNECTED`/`BTERR_REJECTED`); driver falls back to `BTSOF_WAIT`. |
| Link loss during streaming | Queues flushed `BTERR_STREAM_CLOSED`, state `BTSS_LOST`, event; driver closes and waits for reconnection (headsets reconnect themselves). |
| Driver late (device queue empty) | `BTWS_UNDERRUN`; sink conceals; RTP marker on the next chunk. |
| Link slow (congestion) | `BTWS_CONGESTED`, oldest chunks dropped beyond 8 queued; driver lowers bitpool by 4 per second down to 18, raises by 2 per 5 s. |
| Sink suspends | Writes return `BTERR_STREAM_SUSPENDED`; driver goes null sink; resumes on sink restart or next `Start(PLAY)`. |
| mSBC SCO setup fails | BTstack retries with CVSD (`sco_for_msbc_failed`); P6 retries once. |
| mSBC established but unusable (≥ 90 % bad frames) | Driver `BTSCTL_FORCECVSD`. |
| Headset drops SCO at once | One voice-recognition retry, then `BTSS_LOST`; recording delivers silence. |
| SCO RX overrun (no reads pending) | Oldest records dropped, `overruns++` (`aud_get_info`). |
| UART too slow for A2DP | `BTERR_BANDWIDTH`; driver null sink and log. |
| Stale handle, wrong kind, bad chunk | `BTERR_BADPARAM`, nothing queued. |
| `AbortIO` | `aud_abort` replies `IOERR_ABORTED`. |
| Device shutdown (`C:BoingTooth STOP`) | All requests `BTERR_STREAM_CLOSED`; the driver's handles become `LOST`; the device stays open by the driver — P7 must not expunge while opened (`OpenCnt`). |
| `AllocAudio` with `boingtooth.device` absent | `AHISF_ERROR`. |
| Second concurrent `AllocAudio` | `AHISF_ERROR` (single A2DP stream). |

Logging: `BT_LOG(level, "aud", …)` for state changes (INFO), errors (ERROR), per-packet details (DEBUG).

---

## 9. F5 test points (Pi 3A+)

Belong to STUDY §7 tests 9–11. Tools: AHI prefs, an AHI player (e.g. a 16-bit WAV/MOD player using
AHI), an AHI recorder that saves a WAV, `C:BoingTooth LOG` / `INFO`, Wireshark on the btsnoop file
(`C:BoingTooth SNOOP`). Report measured values only.

| # | Test | Pass condition / what is recorded |
|---|---|---|
| A1 | Pair stereo headphones (prefs), `C:BoingTooth INFO` | A2DP sink profile recorded; SDP records visible from a phone/PC SDP browser (A2DP source, AVRCP TG/CT, HFP AG) |
| A2 | Select `BoingTooth:HiFi 16 bit stereo++`, play 44.1 kHz audio | Clean audio; INFO shows rate 44100, bitpool, `frames_per_chunk`; log shows no underrun/drop in 5 min |
| A3 | Same at 48 kHz mix rate, and at 22050 / 8000 | Reconfiguration to 48 kHz if supported; resampled audio clean at other rates |
| A4 | Btsnoop | AVDTP SET_CONFIGURATION values, media packets every ~20 ms, RTP timestamps +896 per 7-frame packet |
| A5 | UART baud 921600 vs 3 Mbaud (P2 setting), DMA vs polling TX | Cap computed per §6.1; audio continuous in each transport available; record which work |
| A6 | Encode load | `REPORTSTATS` load permille at bitpool 53 / 44.1 kHz (measured value goes into the README) |
| A7 | Latency | Click test (AHI app + microphone/oscilloscope on headphones): measured ms recorded |
| A8 | Stop playback 5 s | Stream suspends (log); next sound restarts it; restart delay recorded |
| A9 | Headphones off/on during playback | `BTSS_LOST`, null sink, automatic resume when headphones reconnect |
| A10 | AVRCP buttons, absolute volume | `BTEVT_AVRCPKEY` events in LOG; AHI output volume changes headphone volume (abs volume) or PCM level (no abs volume); headset volume buttons → `BTEVT_AUDIOVOLUME` |
| A11 | Congestion: walk away / Wi-Fi active (`WiFiPi.device`) | Bitpool steps down and back up (log); no hang |
| H1 | Record with headset (CVSD forced, `HFPWideband=OFF`) | 8 kHz speech recorded intact; SCO over UART on BCM4345C0 (STUDY §9.7) answered yes/no |
| H2 | Record with mSBC headset | 16 kHz speech; if bad frames → automatic CVSD fallback logged; result recorded (mSBC over HCI on BCM4345C0, UNVERIFIED) |
| H3 | CVSD byte order | A 1 kHz tone played during recording is heard clean on the headset (wrong order = loud noise) |
| H4 | Full duplex | Playback continues on the headset (mono, telephone quality) while recording |
| H5 | Stop recording | SCO released, A2DP resumes automatically within the time recorded |
| H6 | Headset that refuses SCO without a call | Voice-recognition fallback path exercised; result recorded per model |
| H7 | Mic and speaker gain via AHI controls | `+VGM`/`+VGS` visible in btsnoop |
| X1 | Audio + keyboard + mouse + gamepad at once | Input latency and audio continuity recorded |
| X2 | Everything with `WiFiPi.device` active | Behaviour recorded (STUDY §6 warns of stutter) |

---

## 10. Requirements on other packages

**P1 (hardware)**
- R1.1 UART TX able to sustain ≥ 64 kB/s average (A2DP at 921600 + overhead), RX ≥ 24 kB/s average with
  bursts of 64 bytes every 3.75 ms (SCO). Prefer DMA RX/TX when available; polling period ≤ 1 ms
  while an SCO link exists (P2 can raise the poll rate; signal from P6: `port_set_realtime(TRUE)`, see R2.6).

**P2 (port, `btstack_config.h`)**
- R2.1 Enable `ENABLE_CLASSIC`, `ENABLE_SCO_OVER_HCI`, `ENABLE_HFP_WIDE_BAND_SPEECH`; do **not**
  enable `ENABLE_SCO_OVER_PCM`, `ENABLE_BCM_PCM_WBS`, `ENABLE_A2DP_EXPLICIT_CONFIG`,
  `ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION`, `ENABLE_AVRCP_COVER_ART`.
- R2.2 Pools (if no `HAVE_MALLOC`): `MAX_NR_AVDTP_STREAM_ENDPOINTS 1`, `MAX_NR_AVDTP_CONNECTIONS 1`,
  `MAX_NR_AVRCP_CONNECTIONS 1`, `MAX_NR_AVRCP_BROWSING_CONNECTIONS 0`, `MAX_NR_HFP_CONNECTIONS 1`;
  add to L2CAP channels: 3 (AVDTP signaling, media, AVCTP) + RFCOMM multiplexer/channel for HFP;
  `MAX_NR_HCI_CONNECTIONS` must count one SCO connection on top of 7 ACL; `MAX_NR_SERVICE_RECORD_ITEMS` +4.
- R2.3 `HCI_ACL_PAYLOAD_SIZE ≥ 1021` (2-DH5 media packets; `a2dp_max_media_payload_size` depends on it),
  plus `HCI_OUTGOING_PRE_BUFFER_SIZE`/`HCI_INCOMING_PRE_BUFFER_SIZE` as BTstack requires.
- R2.4 H4 transport and UART driver pass SCO packets (type 0x03) both ways; send `0xFC1C`
  (`hci_bcm_write_sco_pcm_int`, routing = transport/HCI) at bring-up (STUDY §4.3 step 9); do not
  register an SCO packet handler (P6 owns `hci_register_sco_packet_handler`).
- R2.5 Run loop time `btstack_run_loop_get_time_ms()` with 1 ms resolution, timers accurate to ≤ 2 ms
  (A2DP pacing tick 5 ms).
- R2.6 `port_get_info()` exposes the current baud and transport (DMA/IRQ/poll); a callback or
  `port_baud_changed` notification so `aud_a2dp_update_caps()` runs after the baud switch; optional
  `void port_set_realtime(BOOL on)` to shorten the poll period while SCO is active.
- R2.7 `src/port/btstack_config.h` must be includable alone (no port-private includes), since
  `ahi/btstack_config.h` includes it.
- R2.8 BT task priority above 5 (the AHI driver task) and below `input.device` (20).

**P3 (core)**
- R3.1 `core_register_profile()` with: name, profile bit, SDP record creator, connect/disconnect callbacks
  (P6 registers "A2DP" incl. AVRCP, and "HFP-AG").
- R3.2 Per-device record fields: profile bits A2DP-sink and HFP-HF (from SDP query or from incoming
  connections), "default audio device" flag (prefs), last-connected time;
  `BTErr core_find_audio_device(UBYTE kind, bd_addr_t out)` implementing steps (2)–(3) of
  `aud_resolve_device`, and `hci_con_handle_t core_get_acl_handle(const bd_addr_t)`.
- R3.3 Class of Device with the Audio service class bit (bit 21); role switch allowed (sinks prefer to be
  slave); no sniff mode on an ACL link while it carries an A2DP stream or SCO
  (`void core_set_link_busy(hci_con_handle_t, BOOL)` called by P6 at start/stop).
- R3.4 Auto-reconnect must not page an audio device that is already reconnecting by itself;
  incoming AVDTP/HFP/AVCTP connections from paired devices accepted.

**P5 (serial)**
- R5.1 Do not use RFCOMM server channel 2 (HFP AG, Contract issue C8).

**P7 (device, build)**
- R7.1 Copy §3 into `include/devices/boingtooth.h`; assign `BTCMD_STREAM*` numbers; add the events
  of §4.8 to `struct BTEvent` (union ≥ 8 bytes payload).
- R7.2 Error codes listed in §3 in `src/common/errors.h` and their `io_Error` mapping.
- R7.3 Dispatch: handlers run on the BT task, may keep the request (deferred reply with
  `dev_reply(struct IOBTReq *, BTErr)`); `dev_set_abort(io, fn)` so `AbortIO` reaches P6 on the BT task;
  `io_Offset` and `io_Actual` of replies are preserved.
- R7.4 Init order P1, P2, P3, P4, P5, **P6**; `aud_get_info()` shown by `C:BoingTooth INFO`.
- R7.5 Settings in `ENVARC:BoingTooth/`: `AudioQuality` (High/Medium/Low, default High),
  `HFPWideband` (on/off, default on); read with a `cfg_` getter at `aud_init`.
- R7.6 Build: `boingtooth.audio` with the source list of §5.7 and `ahi/*.c`, `-nostdlib`,
  `src/common/libc_min.c` linked in (must provide `memcpy`, `memset`, `memmove`, `strlen`), `libgcc`;
  AHI SDK headers (C and asm) available to the toolchain; vasm for `ahi/BOINGTOOTH.s`
  (`vasmm68k_mot -Fbin`); install to `DEVS:AHI/` and `DEVS:AudioModes/`.
- R7.7 Installer copies the driver and mode file; requires AHI 4 or later to be installed (does not
  ship AHI).
- R7.8 The device must not be expunged while `boingtooth.audio` holds it open.

---

## 11. Contract issues (with the choice made)

| # | Issue | Choice |
|---|---|---|
| C1 | DESIGN §1/§5 list "AVRCP target" only; AVRCP absolute volume (AVRCP 1.4+) needs the **controller** role on the source side (SetAbsoluteVolume, VOLUME_CHANGED notification). | `avrcp_controller.c` is also compiled into `boingtooth.device` and used only for absolute volume; an AVRCP controller SDP record is registered. |
| C2 | DESIGN §3 says one `btstack_config.h` owned by P2; the AHI driver compiles BTstack codec files and must not pull in P2's logging/assert back ends. | P6 owns `ahi/btstack_config.h`, which includes P2's file and only removes logging and replaces `btstack_assert` (no divergent features). |
| C3 | `libc_min.c` (P7) is defined for `boingtooth.device`; the driver needs the same functions. | The driver links P7's `src/common/libc_min.c`; `btstack_min` comes from `ahi/bta_glue.c` because `btstack_util.c` needs `vsnprintf`/`printf`. |
| C4 | DESIGN §5 defines STREAMCTRL as start/suspend only. | `BTStreamCtrl` with more ops (GETSTATE, WAITSTATE, volume, gains, FLUSH, FORCECVSD, REPORTSTATS); start/suspend semantics unchanged. |
| C5 | New build dependencies (AGENTS.md / Emu68 "ask first"): AHI SDK headers and vasm. | Required for any AHI driver; vasm is part of the Bebbo toolchain; the AHI SDK is installed by the toolchain's SDK option or vendored by P7 — P7 decides and records it. |
| C6 | AHI audio IDs were assigned by AHI's author; no registry is known to be active. | Upper word `0x0B70` chosen; to be confirmed with the AHI maintainers / Emu68-tools maintainer before release; changing it later only touches `BOINGTOOTH.s`. |
| C7 | Project versioning (P7) vs AHI's rule that a driver's library version is the AHI version it targets. | Library version 4, revision = BoingTooth build; the BoingTooth version appears in the ID string. |
| C8 | RFCOMM server channel numbers are not allocated in the contract (P5 SPP vs P6 HFP AG). | HFP AG uses channel 2; P5 uses any other (proposal: 1). |
| C9 | DESIGN §6.4 says SCO flows "through BTstack's normal HCI path"; BTstack has a single SCO packet handler. | P6 owns `hci_register_sco_packet_handler`; P2 never registers one. |
| C10 | `struct BTEvent` contents are fixed by P7 from all packages. | P6 needs `BTEVT_STREAMSTATE`, `BTEVT_AVRCPKEY`, `BTEVT_AUDIOVOLUME`, `BTEVT_HFPKEY`, `BTEVT_BATTERY` (shared with P4), union payload ≥ 8 bytes. |
| C11 | Default audio device and link-policy control need P3 functions not named in §6.3. | `core_find_audio_device`, `core_get_acl_handle`, `core_set_link_busy`, record flag "default audio" (R3.2, R3.3). |
| C12 | AHI "realtime" attribute vs Bluetooth latency of 150–250 ms. | `AHIDB_Realtime` TRUE (the mode consumes audio in real time; `AHI_BestAudioID` excludes non-realtime modes by default, which would hide the driver); the latency is stated in `AHIDB_Annotation` and the README. |
| C13 | DESIGN §4 gives `CMakeLists.txt`/`cmake/` to P7; sub-directory lists are not assigned. | P6 writes `ahi/CMakeLists.txt` (target `boingtooth.audio` + mode file); P7 adds `add_subdirectory(ahi)` and lists `src/audio/*.c` in the device target. |
| C14 | D14 allows 7 devices; BTstack is configured with one A2DP stream endpoint and one HFP connection. | One A2DP sink and one HFP headset at a time (both may be the same device); a second open returns `BTERR_BUSY`; AHI allows one allocation of `boingtooth.audio` at a time. |
| C15 | AVRCP play/pause from the headset cannot pause an AHI application. | Keys are only events (`BTEVT_AVRCPKEY`); the stream is not suspended by them, except PLAY restarts a stream the sink itself suspended. |
