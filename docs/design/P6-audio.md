# P6 — Audio (`src/audio/`, prefix `aud_`; `ahi/`, prefix `bta_`)

Package P6 of [DESIGN.md](../DESIGN.md): the audio profiles inside `boingtooth.device` and the AHI
driver `boingtooth.audio`. BTstack is cited at the pinned commit `808474196` (never modified).

Hardware unknowns (SCO over the UART, mSBC over HCI on BCM4345C0, CVSD sample byte order, UART
throughput) are handled by code paths chosen at run time.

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
     controller **only for absolute volume** (§11 C1).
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
   - BTstack's codec files compiled into the driver (§5.7).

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
| `src/audio/audio.h` | Interface to P7 |
| `src/audio/aud_internal.h` | Structures and functions shared by the `aud_*.c` files |
| `src/audio/aud_main.c` | Init/shutdown, BTstack global init calls for A2DP/AVRCP/HFP, SDP records, profile registration with P3, HCI event handler, default-device resolution, events |
| `src/audio/aud_a2dp.c` | A2DP source: stream endpoint, events, state machine, real-time pacing, media packet sending, bitpool budget |
| `src/audio/aud_avrcp.c` | AVRCP target and controller (absolute volume), key events |
| `src/audio/aud_hfp.c` | HFP AG: SLC, codecs, SCO audio connection, SCO RX records, SCO TX ring, VR fallback |
| `src/audio/aud_stream.c` | Stream handle table, `BTCMD_STREAM*` and `BTCMD_VOLUME` handlers, request queues, abort, A2DP ↔ HFP arbitration |

### 2.2 AHI driver — `ahi/`

| File | Job |
|---|---|
| `ahi/bta_internal.h` | Driver-private structures and functions |
| `ahi/btstack_config.h` | Codec-only BTstack configuration for the driver build (includes P2's config, strips logging, non-fatal assert) |
| `ahi/bta_lib.c` | `struct Resident`, library init/open/close/expunge, function table with register stubs for every LVO |
| `ahi/bta_sub.c` | The bodies of `AHIsub_AllocAudio` … `AHIsub_HardwareControl` |
| `ahi/bta_task.c` | Driver task: opens `boingtooth.device`, stream state machine, I/O queues, clocking, null sink |
| `ahi/bta_a2dp.c` | Playback path to A2DP: PCM FIFO, SBC encoding, chunk building, adaptive bitpool, software volume |
| `ahi/bta_hfp.c` | HFP path: SCO record parsing, CVSD/mSBC decode with PLC, mSBC/CVSD encode for TX, record delivery |
| `ahi/bta_dsp.c` | Resampler, low-pass, downmix, gain, 32→16-bit conversion, stereo duplication |
| `ahi/bta_glue.c` | The two BTstack symbols the codec files need outside the compiled set (`btstack_min`, assert hook) |
| `ahi/BOINGTOOTH.c` | AHI mode file source: one constant, compiled with gcc and extracted with `objcopy -O binary` into `DEVS:AudioModes/BOINGTOOTH` |
| `ahi/sources.cmake` | Source, include and define lists of the driver |

---

## 3. Stream commands

The structures, flags, states and the arguments of the commands are in
`include/devices/boingtooth.h`. All multi-byte fields are big-endian Amiga values (they never go on the
air).

| Command | Behaviour |
|---|---|
| `BTCMD_STREAMOPEN` | Binds a handle to a device and profile. A2DP: AVDTP signaling + SBC configuration (stream established, `BTSS_OPEN`). HFP: SLC, then A2DP on the same device is suspended (`BTSS_PREEMPTED`), then SCO is established; replies when SCO is up (`BTSS_STREAMING`). One A2DP handle and one HFP handle at a time (second open: `BTERR_BUSY`). With `BTSOF_WAIT`, stays pending until a suitable device connects. Timeouts: A2DP 15 s, HFP 10 s (`BTERR_TIMEOUT`). A2DP below 460800 baud: `BTERR_LIMIT`. |
| `BTCMD_STREAMWRITE` | A2DP: one chunk; replied when the chunk has been handed to L2CAP (real-time pacing, §4.4), or at once with `BTERR_NOTREADY` if the stream is not streaming. HFP: bytes copied into the TX ring; pending while the ring is full. |
| `BTCMD_STREAMREAD` | HFP only. Replied when the next record would not fit in `io_Length`. |
| `BTCMD_STREAMCTRL` | `BTSCTL_*`. START/SUSPEND reply when the AVDTP command completes (3 s timeout). WAITSTATE stays pending. |
| `BTCMD_VOLUME` | Reads or sets the volume of the connected A2DP sink without a stream handle, for any opener: see §4.6a. |
| `BTCMD_STREAMCLOSE` | Aborts the handle's pending requests, A2DP: suspends if streaming; HFP: releases SCO, keeps the SLC, resumes A2DP if it was preempted and its handle is still open and was streaming. Never disconnects the ACL link. |

On a handle whose stream is lost (`BTSS_LOST`) only STREAMCLOSE is accepted; the others return
`BTERR_NOTCONNECTED`. A stale handle returns `BTERR_BADHANDLE`.

---

## 4. Device side design

### 4.2 State

`aud_internal.h`: `struct AudA2dp`, `struct AudHfp` and two `struct AudStream` (slot 0 = A2DP, slot 1 =
HFP), with the timeouts and limits.

All state is static, allocated at load time (no allocation on the BT task during streaming).
`IOBTReq` objects are linked through `io_Message.mn_Node` (P7's dispatch does not touch a held request
until `dev_reply()`).

### 4.3 `aud_main.c`

- **`aud_init()`** deinitialises BTstack's A2DP, AVRCP and HFP first (their state of the previous run),
  then sets up one SBC source endpoint, AVRCP target and controller, the HFP gateway on
  `CORE_RFCOMM_CHANNEL_HFP_AG` and the SCO handler (P6 is its only owner), and registers the profiles
  `"A2DP"` (three SDP records: A2DP source, AVRCP target, AVRCP controller) and `"HFP"`. It listens to
  P2's baud changes to recompute the bitpool cap.
- **`aud_shutdown()`** closes every stream, releases SCO and SLC and disconnects. **No** BTstack
  `*_deinit`: A2DP, AVRCP and HFP stay registered with L2CAP, RFCOMM and HCI while the stack goes down,
  and a connection that fails or arrives then still produces events; `hfp_ag_deinit` would clear the
  callback they are sent to (seen: a crash at STOP, HFP reporting a headset's failed service level
  connection to a NULL callback). The `aud_bt_*` entry points drop the events while the package is
  down.
- **Profile connect** (`BTCMD_CONNECT`, auto-reconnect): A2DP → `a2dp_source_establish_stream()` (+
  AVRCP after 2 s if the sink did not connect it); HFP → service level connection. No stream handle is
  created.
- **Codecs:** CVSD, plus mSBC if `bc_Wideband` is on and the controller supports extended SCO.
- **`aud_resolve_device()`**: address zero → (1) the device with A2DP signaling (or HFP SLC) up; (2) the
  record with `BTDCF_AUDIO_DEFAULT`; (3) the most recently connected paired device with the profile
  (`core_find_audio_device()`). `BTERR_NOTFOUND` if none.

HFP features: eSCO S4, codec negotiation, HF indicators, extended error codes, voice recognition.
No call features: the Amiga is not a phone. AG indicators: service=1, call=0, callsetup=0,
battchg=5, signal=5, roam=0, callheld=0 (as in `hfp_ag_demo.c`). HF indicators:
1 (enhanced safety), 2 (battery level) → battery events.

SBC capabilities (`aud_sbc_caps`, 4 bytes, static):
`{ (AVDTP_SBC_44100|AVDTP_SBC_48000)<<4 | AVDTP_SBC_JOINT_STEREO|AVDTP_SBC_STEREO|AVDTP_SBC_DUAL_CHANNEL|AVDTP_SBC_MONO,
0xFF /* all block lengths, both subbands, both allocations */, 2 /* min bitpool */, BP_CAP }`
where `BP_CAP` is written by `aud_a2dp_update_caps()` before any connection (bandwidth budget §6.1,
maximum 53). BTstack then chooses: preferred rate if supported, joint stereo, 16 blocks, 8 subbands,
loudness, `max_bitpool = min(BP_CAP, remote max)` (`avdtp_choose_sbc_*`, `src/classic/avdtp.c`).

### 4.4 `aud_a2dp.c`

- **Remote-initiated SET_CONFIGURATION** is validated: SBC 44.1/48 kHz with `max_bitpool ≥ 2`. It
  works on the 68k only with patch 0001 (P2 §12.4).
- **Open:** idle → `a2dp_source_establish_stream()`. Already configured for the same address → at once;
  for another → `BTERR_BUSY`. If the preferred rate (44.1/48 kHz) differs from the configured one and the
  stream is not streaming → `a2dp_source_reconfigure_stream_sampling_frequency()`; a sink that does not
  offer it keeps the configured rate.
- **Start / suspend:** the request completes on the AVDTP answer (`BTERR_REJECTED` when refused), 3 s
  timeout. START while preempted → `BTERR_BUSY`. START while a start left by a closed handle is running
  waits for that start.
- **Write:** queue full (8 chunks) → the **oldest** queued chunk is dropped (replied with
  `io_Actual = 0`, `BTWS_DROPPED`): the newest audio wins.
- **Pacing**, every 5 ms while streaming: `credit += elapsed ms × rate / 1000` (remainder kept), at most
  300 ms (`AUD_A2DP_CATCHUP_MS`). If the head of the queue is covered by the credit, ask BTstack for a can-send-now. Queue
  empty for 4 chunks of time → `BTWS_UNDERRUN`, the credit falls back to 4 chunks, and the next chunk
  gets the RTP marker. The 300 ms are the audio that a radio stall kept back: sent as a burst after
  the stall, it refills the sink's buffer. (With a cap of 4 chunks, 58 ms at 5 frames per packet,
  the rest was lost and repeated stalls emptied the sink's buffer.) A send request
  outstanding > 40 ms or more than 4 queued chunks → `BTWS_CONGESTED`.
- **Link priority:** Wi-Fi, scans and other links share the radio. When the stream starts, a Broadcom
  controller gets the vendor command `0xFC57` (ACL handle, `1`), and `0` when it is suspended or
  released while the link stays. It is not sent during connection setup, where the controller is
  reported not to answer it. HCI busy → again after 20 ms. The status is logged; a refusal
  changes nothing else. Known from reports about other Broadcom chips; on the Pi's: UNVERIFIED.
- **Statistics:** each `BTSCTL_REPORTSTATS` also logs the device's packets, underruns, drops,
  congestion (totals) and the longest wait for the controller since the last report.
- **Send:** zero copy: byte 7 of the chunk is the SBC payload header and the frames follow. The reply
  carries `io_Offset` = queued ms | status bits. `BTSTACK_ACL_BUFFERS_FULL` → requeued at the head.
- **Bitpool cap** (`aud_a2dp_update_caps()`): §6.1; at init, on power-on, after a baud change and on a
  settings change.
- **Preemption by HFP** (`aud_a2dp_preempt()`): pause the stream, resume it when the HFP audio ends if
  its handle is still open.

#### Event table

| Sub-event | Action |
|---|---|
| `A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED` | status ≠ 0 → open fails; else store `a2dp_cid`, `addr`, `acl`, start the 2 s AVRCP timer. Completes pending `BTSOF_WAIT` opens that match. |
| `A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION` | Store rate, channel mode (AVDTP → BTSBC), blocks, subbands, allocation (`-1` as in the demo), min/max bitpool, `remote_seid`. |
| `A2DP_SUBEVENT_SIGNALING_DELAY_REPORTING_CAPABILITY` / `…_DELAY_REPORT` | Set `BTSOF_DELAYREP`; store `delay_100us`. |
| `A2DP_SUBEVENT_STREAM_ESTABLISHED` | status ≠ 0 → fail open (`BTERR_REJECTED`); else `max_payload = a2dp_max_media_payload_size()`, compute `frames_per_chunk = min(15, (max_payload-1)/frame_len(max_bp))`, `start_bp` (§6.1); state `A2S_CONFIGURED`, handle `BTSS_OPEN`; reply STREAMOPEN. |
| `A2DP_SUBEVENT_STREAM_RECONFIGURED` | As established (new rate); reply pending open. |
| `A2DP_SUBEVENT_START_STREAM_REQUESTED` | Only with `ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION` (not enabled): ignored. |
| `A2DP_SUBEVENT_STREAM_STARTED` | `A2S_STREAMING`, `BTSS_STREAMING`, start tick, `credit = frames_per_chunk*128` (one chunk ready at once), next chunk marked; `avrcp_target_set_playback_status(PLAYING)`; complete START; event. With `A2F_SUSPEND_AT_START` (handle closed while starting: BTstack only suspends a streaming endpoint) and no handle open → `a2dp_source_pause_stream()` at once; a re-open clears the flag and takes the stream over. Started by the sink while preempted → `a2dp_source_pause_stream()` again. |
| `A2DP_SUBEVENT_STREAM_SUSPENDED` | Stop tick, flush queue with `BTERR_NOTREADY`; state `BTSS_PREEMPTED` if `A2F_PREEMPTED`, else `BTSS_SUSPENDED` (`A2F_REMOTE_SUSPENDED` if not requested by us); AVRCP status PAUSED; HFP waiting for it → continue SCO setup. |
| `A2DP_SUBEVENT_STREAM_STOPPED`, `…_STREAM_RELEASED` | Flush, stop tick, state `A2S_IDLE` (signaling may stay up; the next open re-establishes the stream), handle → `BTSS_LOST`; AVRCP status STOPPED. |
| `A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED` | Clear `a2dp_cid`; handle `BTSS_LOST`; pending open fails `BTERR_NOTCONNECTED` (unless `BTSOF_WAIT`: keeps waiting). Volume state reset (§4.6a). |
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

- **Connection:** supports the playback-status and track-changed notifications, reports "no track",
  enables the sink's volume notification (§4.6a).
- **Keys:** every pass-through operation is posted as `BTEV_AVRCP_KEY`. **The keys never change the
  stream state**: Amiga players do not know about them, and a suspended stream would only mute the
  player.
- **Playback status** (playing, paused, stopped) follows the stream.
- **Volume:** `NOTIFICATION_VOLUME_CHANGED`, `SET_ABSOLUTE_VOLUME_RESPONSE` and a refused notification
  are handled as in §4.6a.

### 4.6 `aud_hfp.c`

- **Open:** no SLC → establish it; then, if A2DP streams to the same address, preempt it (max 1 s, then
  proceed anyway), then the audio connection. 10 s for the whole open. While SCO is up
  `port_set_realtime(TRUE)` keeps the UART poll period ≤ 1 ms.
- **Audio connection failed:** BTstack falls back to CVSD itself on a retry (`sco_for_msbc_failed`): one
  retry, then `BTERR_REJECTED`.
- **Audio released within 2 s:** headsets that only open the microphone for voice recognition get one
  `hfp_ag_activate_voice_recognition()`; after that `BTSS_LOST`. Voice recognition started by the
  headset with no HFP handle open: post the event, release the audio after 1 s.
- **Receive:** each SCO packet becomes a record (status, length, payload) in the RX ring; ring full → the
  oldest record is dropped.
- **Send**, on `HCI_EVENT_SCO_CAN_SEND_NOW`: one payload from the TX ring. Ring short: CVSD → silence;
  mSBC → nothing is sent and the next STREAMWRITE asks again (no busy loop). One TX slot per RX packet is
  requested for CVSD, so silence flows (implicit SCO flow control).
- **Close:** release the audio, keep the SLC, resume A2DP.
- **Force CVSD** (`BTSCTL_FORCECVSD`): codec list CVSD only, release and re-establish the audio, until
  the handle closes.
- **Events:** gains → `BTEV_STREAM_VOLUME`; battery (HF indicator 2, Apple battery level) →
  `BTEV_BATTERY`; answer, hang-up, voice recognition, dial (rejected: no call), DTMF → `BTEV_HFP`.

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

### 4.6a The sink's volume

The volume belongs to the sink. BoingTooth reads it, follows it and shows it, and sends a value only
when a user or a program has set one during this connection. (Up to 2.2 the device sent its own
start value, 64 of 127, as soon as the notifications were on: the first connection after each start
changed the headphones' volume.)

- **Known** (`abs_volume_supported`): from the first `NOTIFICATION_VOLUME_CHANGED`; BTstack emits it
  right after the registration, with the current value. It is posted as `BTEV_STREAM_VOLUME`.
- **Set** (`aud_a2dp_set_volume`, from `BTCMD_VOLUME` or `BTSCTL_SETVOLUME`): kept in `volume_want`
  and sent by `aud_avrcp_volume_send()`: at once, or when the sink has told its volume, or every
  50 ms while AVRCP is busy. Only the newest value is sent. The answer carries the value the sink
  took; after a refusal the last confirmed value is reported again.
- **Reset** when the A2DP signalling or AVRCP goes: nothing known, nothing wanted, `volume` = 127.
  Without a connected sink a set value is dropped; the next sink keeps its own.
- **`BTCMD_VOLUME`** (`DHF_READY`, never held): `iobt_Addr` (zero = the connected sink),
  `iobt_Arg1` = `BTVOL_GET 0 / BTVOL_SET 1`, `iobt_Arg2` = 0..127 → `iobt_Arg2`. No stream handle,
  because the handle belongs to the program that plays (the AHI driver); no opener is favoured, the
  last one to set wins, and every change is an event for all. `BTERR_NOTCONNECTED`: no such sink.
- **A sink without absolute volume**: `BTCMD_VOLUME` returns `BTERR_UNSUPPORTED` for both
  operations, and the preferences ghost the slider. The device does not scale the audio instead: it
  gets finished SBC frames. The player's volume does it (AHI's output volume, applied to the samples
  by `boingtooth.audio`), and the headphones' own buttons. `BTSCTL_SETVOLUME` still returns `BT_OK`
  there, as before, and has no effect.
- **Interface version**: `BOINGTOOTH_API_VERSION` stays 2. Clients compare it with `lib_Version`, so
  a new number would make every program built with the new header refuse a 2.x device. The command is
  marked "optional": an older device answers `IOERR_NOCMD` and does not list it in
  `NSCMD_DEVICEQUERY`.

### 4.7 Arbitration (`aud_stream.c`)

HFP open on device X preempts A2DP only if A2DP streams to X;
A2DP to device Y while HFP is on X is allowed (radio permitting); HFP close resumes A2DP only if it
was preempted by this HFP session and its handle is still open. A2DP START while preempted →
`BTERR_BUSY`.

An ACL loss puts both streams on that link to `BTSS_LOST` and flushes their queues with
`BTERR_NOTCONNECTED`. Closing the opener closes its streams.

---

## 5. AHI driver design (`ahi/`)

### 5.1 Library and LVOs (`bta_lib.c`)

- Name `boingtooth.audio`, version **4** (AHI rule: the driver version is the AHI version whose features
  it uses), revision = BoingTooth build number.
- Init needs `utility.library` V37 (`CallHookPkt`). `boingtooth.device` is **not** opened at init.
- Expunge: refused (delayed) while an allocation or an opener exists.
- One allocation at a time: a second `AllocAudio` returns `AHISF_ERROR`; the device has one A2DP stream.
- The AHI names and values come only from the AHI SDK headers.

### 5.3 `AHIsub_*` (`bta_sub.c`)

- **AllocAudio** creates the driver task (an Exec task, priority 5: it does no DOS I/O) and all buffers,
  and returns `AHISF_MIXING | AHISF_TIMING | AHISF_KNOWSTEREO | AHISF_KNOWHIFI | AHISF_CANRECORD`.
  Streams are opened later by the task.
- **Disable / Enable** are `Forbid()` / `Permit()`, and the task calls every AHI hook under `Forbid()`.
  A semaphore can deadlock: the caller holds an AHI lock and waits for the hook, and the hook
  (`AHI_SetSound`…) waits for that AHI lock (seen: AHI prefs hung on the test tone).
- **Start, Update, Stop, HardwareControl** only set flags and signal the task (interrupt safe). After
  Stop returns no hook is called: they run under `Forbid()`.
- **`HardwareControl` result**, as AHI asks: `TRUE` after setting something, the state for a query, `FALSE`
  for what is not supported (monitor volume).
- **Volume:** `AHIC_OutputVolume` scales the samples in the driver, `AHIC_InputGain` the recording. The
  sink's own volume is not touched: `BTCMD_VOLUME` does that (§4.6a).
- **`AHIDB_Realtime`** is TRUE (§11 C12). Monitor volume is not supported.

### 5.4 Driver task (`bta_task.c`)

- **Device:** `boingtooth.device` is opened when something plays or records, and tried again if that
  fails; until then playback runs into the null sink.
- **A2DP stream:** `STREAMOPEN` with address zero and `BTSOF_CONNECT | BTSOF_WAIT`, preferred rate = the
  mixing rate if it is 48000, else 44100. A `WAITSTATE` is always outstanding. While playing, a
  stream that is open or suspended is started, also after the sink suspended it. `LOST` → close and open
  again.
- **HFP stream:** only while something records, with the A2DP device's address. Until it is up recording
  delivers silence paced by the timer; a failed open is tried again after 10 s.
- **Route:** HFP if its stream runs, else A2DP if it streams, else null: the null sink mixes 20 ms
  periods and discards them, so playback is always consumed at real-time speed.
- **A2DP output:** at most 3 chunks outstanding, encoded when a buffer comes back.
- **Idle:** play stopped for 5 s → `BTSCTL_SUSPEND` (saves radio and battery; the start of the next sound
  costs 0.3–1 s, typical for sinks).
- **Statistics:** `BTSCTL_REPORTSTATS` every 10 s with the encode load and the underruns.

Driver task state (per stream, mirrored from `BTSS_*`):

```
BD_OFFLINE --STREAMOPEN ok--> BD_OPEN --Start(PLAY)--> BD_STARTING --> BD_STREAMING
BD_OFFLINE --no device--> pending open with BTSOF_WAIT --sink connects--> BD_OPEN
BD_STREAMING --Stop(PLAY)+5 s--> BD_SUSPENDED --Start(PLAY)--> BD_STARTING
BD_STREAMING --Start(RECORD)--> BD_PREEMPTED (route BR_HFP) --Stop(RECORD)--> BD_STARTING --> BD_STREAMING
any --LOST--> BD_OFFLINE, opened again
Playback is always consumed: BR_NULL (timer paced) whenever no stream carries it.
```

### 5.5 Playback and recording paths

**A2DP (`bta_a2dp.c`)**

- `bp_min = max(sp_SbcMinBitpool, 18)`, start = `sp_SbcBitpool`. The bitpool can change between frames
  without a re-init: `SBC_Encoder` reads `s16BitPool` per frame and recomputes `u16PacketLength`
  (`3rd-party/bluedroid/encoder/srce/sbc_packing.c`).
- A chunk has `sp_FramesPerChunk` frames, fewer if the next one would exceed `sp_MaxChunkBytes`.
- `BTWS_CONGESTED` or `BTWS_DROPPED` → bitpool − 4, at most once per second; 5 s without congestion → + 2
  up to the start value. `BTWS_UNDERRUN` means the driver was late: counted.

**HFP (`bta_hfp.c`)**

- **Receive:** CVSD: little-endian PCM, `btstack_cvsd_plc_process_data()`; mSBC:
  `btstack_sbc_decoder_bluedroid` with its packet loss concealment. Then resample to the mixing rate,
  apply the input gain, duplicate to stereo, deliver ≥ 512 frames to `SamplerFunc` (a buffer is not
  reused until the hook was called again).
- **Send:** mix at the mixing rate if playing, silence otherwise; downmix (L+R)/2, low-pass, resample;
  CVSD as 16-bit little-endian, mSBC through `hfp_codec` in 60-byte H2 frames.
- **Quality check:** mSBC with more than 90 % bad frames in a 2 s window → `BTSCTL_FORCECVSD` (mSBC
  over HCI on BCM4345C0 is UNVERIFIED; this is the run-time fallback).

**DSP (`bta_dsp.c`)**

- Resampler: linear interpolation, 16.16 step, state kept across calls; when downsampling a biquad
  low-pass (Q14, cutoff 0.45 × output rate) before it.
- Gain: a value ≤ 0x10000 (the clamped range) uses 32-bit products (no saturation can occur); a larger
  value takes the 64-bit saturating path.

**Glue (`bta_glue.c`)**: `btstack_min()`, and an assert that counts the failure for the next
`REPORTSTATS` and continues; all codec inputs are validated before the call, so asserts are not expected.

### 5.6 Modes, rates, mode file

Supported mixing rates (`AHIDB_Frequencies` table): 8000, 11025, 16000, 22050, 32000, 44100, 48000.

The mode file has two modes: `0x0B700001` "BoingTooth:HiFi 16 bit stereo++" and `0x0B700002`
"BoingTooth:16 bit stereo++" (§11 C6).

### 5.7 BTstack files compiled into `boingtooth.audio`

`ahi/sources.cmake` has the list: SBC/mSBC encoder and decoder, the two PLCs, `hfp_codec.c` and the
bluedroid codec. `btstack_sbc_encoder_bluedroid.c` (deprecated global API) must link because
`hfp_codec_init_msbc()` refers to it, even though only the instance API is used. The codec is the
per-sample hot path of the driver and is built with `-O2`. Not compiled: `btstack_util.c` (only
`btstack_min` is used → `bta_glue.c`).
`printf`/`fprintf` in these files are only under `OCTAVE_OUTPUT`, `LOG_FRAME_STATUS`, `OI_DEBUG`, which
stay undefined. Floating point (`btstack_sbc_plc.c`, `btstack_cvsd_plc.c`, decoder `dequant.c`,
`synthesis-dct8.c`) runs on the 68040 FPU, in the task only (never in an interrupt).

The decoder needs `-D__BIG_ENDIAN__=1` (P2 §10).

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
for HID, signaling and acknowledgements), further limited by `bc_AudioQuality`
(High 53, Standard 35, Low 24).

| UART baud | Byte rate | Half | Resulting cap 44.1 / 48 kHz |
|---|---|---|---|
| 3 000 000 | 300 kB/s | 150 kB/s | 53 / 51 |
| 2 000 000 | 200 kB/s | 100 kB/s | 53 / 51 |
| 921 600 | 92.2 kB/s | 46.1 kB/s | 53 / 51 (fits: 42.2 / 44.4 kB/s with overhead) |
| 460 800 | 46.1 kB/s | 23.0 kB/s | 25 / 22 |
| < 460 800 | — | — | A2DP refused (`BTERR_LIMIT`) |

HFP (A2DP suspended meanwhile): CVSD 16 000 B/s payload each way; at 60-byte payloads 267 packets/s ×
(60+3+1) = 17.1 kB/s per direction, 34.2 kB/s both. mSBC: 8 000 B/s payload each way, ≈ 8.5 kB/s per
direction. Both fit at 921600.

The receive direction is the critical one for SCO (radio-paced, 3.75–7.5 ms). With hardware RTS/CTS
nothing is lost, but polling a 32-byte FIFO every 1 ms gives at most 32 kB/s average: enough for CVSD
(17.1 kB/s RX) only if the poll period really is ≤ 1 ms; the DMA receive path (STUDY §4.4) is
preferred. While SCO is up P1 polls every 1 ms at most.

### 6.2 Latency and buffering

| Stage | A2DP | HFP |
|---|---|---|
| AHI mix buffer (`BuffSamples`, AHI chooses ~20 ms) | ≤ 20 ms | ≤ 20 ms |
| Driver PCM FIFO | < 1 chunk (≤ 20 ms) | < 1 read (≤ 30 ms) |
| Outstanding writes (driver) | 3 chunks ≈ 60 ms (7 frames × 2.9 ms each at 44.1 kHz) | 3 × ≤ 30 ms TX |
| Device queue | normally ≤ 1 chunk; max 8 chunks ≈ 160 ms before dropping | TX ring 1024 B = 32 ms CVSD |
| Controller + air | 5–20 ms | 3.75–7.5 ms per packet |
| Sink jitter buffer | 100–200 ms (sink dependent, reported in `sp_DelayUs` if supported) | headset, small |
| **Total (design target)** | **150–250 ms** (STUDY §6) | **60–100 ms** |

Recording delivery to AHI: `STREAMREAD` buffers of 512 bytes (8 CVSD records ≈ 30 ms; 8 mSBC
records = 60 ms), 3 outstanding; `SamplerFunc` called ≥ 15 times/s (AHI needs ≥ 4).

### 6.3 CPU and memory

No measurement exists yet. Work per second at 44.1 kHz stereo: 344.5 SBC frames × 256 samples of
analysis filtering + bit allocation + packing; resampling only when MixFreq ≠ stream rate. HFP:
mSBC 133 frames/s each way (encode + decode) plus PLC; CVSD only PLC. Design targets on the Pi 3A+
(test A6 measures them with `BTSCTL_REPORTSTATS`): SBC encoding ≤ 15 % of the 68k CPU time, HFP ≤ 10 %.
The BT task (device side) does no signal processing: memcpy of ≤ 1 KB per media packet.

---

## 8. Error handling

| Situation | Handling |
|---|---|
| No default audio device | `STREAMOPEN` → `BTERR_NOTFOUND`, or pending with `BTSOF_WAIT`; the AHI driver plays into the null sink meanwhile. |
| Page/connection failure, sink rejects configuration | Open fails (`BTERR_NOTCONNECTED`/`BTERR_REJECTED`); the driver tries again. |
| Link loss during streaming | Queues flushed `BTERR_NOTCONNECTED`, state `BTSS_LOST`, event; driver closes and waits for reconnection (headsets reconnect themselves). |
| Driver late (device queue empty) | `BTWS_UNDERRUN`; sink conceals; RTP marker on the next chunk. |
| Link slow (congestion) | `BTWS_CONGESTED`, oldest chunks dropped beyond 8 queued; driver lowers bitpool by 4 per second down to 18, raises by 2 per 5 s. |
| Sink suspends | Writes return `BTERR_NOTREADY`; the driver starts the stream again while it plays. |
| mSBC SCO setup fails | BTstack retries with CVSD (`sco_for_msbc_failed`); P6 retries once. |
| mSBC established but unusable (≥ 90 % bad frames) | Driver `BTSCTL_FORCECVSD`. |
| Headset drops SCO at once | One voice-recognition retry, then `BTSS_LOST`; recording delivers silence. |
| SCO RX overrun (no reads pending) | Oldest records dropped, `overruns++` (`aud_get_info`). |
| UART too slow for A2DP | `BTERR_LIMIT`; driver null sink. |
| Stale handle / bad chunk | `BTERR_BADHANDLE` / `BTERR_BADPARAM`, `BTERR_BADLENGTH`, nothing queued. |
| `AbortIO` | `aud_abort` replies `BTERR_ABORTED`. |
| Device shutdown (`C:BoingTooth STOP`) | All requests end, the driver's handles become `LOST`; the device stays open by the driver, so P7 does not expunge it. |
| `boingtooth.device` absent | Null sink; the open is tried again. |
| Second concurrent `AllocAudio` | `AHISF_ERROR` (single A2DP stream). |

---

## 9. Test points (Pi 3A+)

TESTPLAN tests 9–11 say when and how to run them. Tools: AHI prefs, an AHI player and a recorder that
saves a WAV, `C:BoingTooth LOG` / `INFO`, Wireshark on the btsnoop file. Report measured values only.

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
| A10 | AVRCP buttons, volume | `BTEV_AVRCP_KEY` events; the AHI output volume scales the PCM; the volume in the preferences changes the headphones' own volume (§4.6a); headset volume buttons → `BTEV_STREAM_VOLUME` |
| A11 | Congestion: walk away / Wi-Fi active (`WiFiPi.device`) | Bitpool steps down and back up (log); no hang |
| H1 | Record with headset (CVSD forced, `WIDEBAND=0`) | 8 kHz speech recorded intact; SCO over UART on BCM4345C0 (STUDY §9.7) answered yes/no |
| H2 | Record with mSBC headset | 16 kHz speech; if bad frames → automatic CVSD fallback logged; result recorded (mSBC over HCI on BCM4345C0, UNVERIFIED) |
| H3 | CVSD byte order | A 1 kHz tone played during recording is heard clean on the headset (wrong order = loud noise) |
| H4 | Full duplex | Playback continues on the headset (mono, telephone quality) while recording |
| H5 | Stop recording | SCO released, A2DP resumes automatically within the time recorded |
| H6 | Headset that refuses SCO without a call | Voice-recognition fallback path exercised; result recorded per model |
| H7 | Mic and speaker gain via AHI controls | `+VGM`/`+VGS` visible in btsnoop |
| X1 | Audio + keyboard + mouse + gamepad at once | Input latency and audio continuity recorded |
| X2 | Everything with `WiFiPi.device` active | Log: `A2DP link priority high, status 0x00`; stutter and the `device:` statistics recorded, on a 2.4 GHz and on a 5 GHz network |

## 11. Reasons behind the main choices

| # | Topic | Choice |
|---|---|---|
| C1 | AVRCP absolute volume (AVRCP 1.4+) needs the **controller** role on the source side (SetAbsoluteVolume, VOLUME_CHANGED notification). | `avrcp_controller.c` is compiled and used only for absolute volume; an AVRCP controller SDP record is registered. |
| C6 | AHI audio IDs were assigned by AHI's author; no registry is known to be active. | Upper word `0x0B70`; to be confirmed with the AHI maintainers / Emu68-tools maintainer. Changing it touches `BOINGTOOTH.c` and `bta_internal.h`. |
| C7 | AHI's rule: a driver's library version is the AHI version it targets. | Library version 4, revision = BoingTooth build. |
| C12 | AHI "realtime" attribute vs Bluetooth latency of 150–250 ms. | `AHIDB_Realtime` TRUE: the mode consumes audio in real time, and AHI's default is FALSE, which would offer the mode only for the music unit. The latency is stated in the README. |
| C14 | D14 allows 7 devices; BTstack is configured with one A2DP stream endpoint and one HFP connection. | One A2DP sink and one HFP headset at a time (both may be the same device). |
| C15 | AVRCP play/pause from the headset cannot pause an AHI application. | Keys are only events. |
