/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * The AHIsub_* functions of boingtooth.audio. They run in AHI's context
 * (possibly an interrupt for Update and HardwareControl): they only set flags
 * and signal the driver task, which does everything else (bta_task.c).
 *
 * Compatible with AHI 4 and later: only fields and hooks of the AHI 4
 * AHIAudioCtrlDrv are used (no anti-click, no PreTimer/PostTimer functions).
 */

#include <proto/exec.h>
#include <clib/alib_protos.h>

#include "bta_internal.h"

extern struct BTALibBase *bta_libbase;      /* bta_lib.c */

const ULONG bta_rates[BTA_NUM_RATES] = { 8000, 11025, 16000, 22050, 32000, 44100, 48000 };

#define BUFF_SAMPLES_MIN   32
#define BUFF_SAMPLES_MAX   2048
#define FIXED_ONE          0x10000UL

static struct Task *bta_task_struct;
static UBYTE       *bta_task_stack;

ULONG bta_nearest_rate_index(ULONG hz)
{
    ULONG best = 0, bestd = 0xFFFFFFFFUL, i;

    for (i = 0; i < BTA_NUM_RATES; i++) {
        ULONG diff = (hz > bta_rates[i]) ? hz - bta_rates[i] : bta_rates[i] - hz;

        if (diff < bestd) {
            bestd = diff;
            best = i;
        }
    }
    return best;
}

static struct BtaDriver *drv(struct AHIAudioCtrlDrv *ac)
{
    return (struct BtaDriver *)ac->ahiac_DriverData;
}

static void ctl_signal(struct BtaDriver *d, UWORD flags)
{
    d->req_flags |= flags;
    if (d->task != NULL && d->sig_ctl >= 0)
        Signal(d->task, 1UL << d->sig_ctl);
}

/* ---------------------------------------------------------------------- */
/* AllocAudio / FreeAudio                                                   */
/* ---------------------------------------------------------------------- */

static void release_buffers(struct BtaDriver *d)
{
    if (d->mixbuf != NULL)
        FreeVec(d->mixbuf);
    if (d->pcm_fifo != NULL)
        FreeVec(d->pcm_fifo);
    d->mixbuf = NULL;
    d->pcm_fifo = NULL;
}

static void release_task_memory(void)
{
    if (bta_task_stack != NULL)
        FreeVec(bta_task_stack);
    if (bta_task_struct != NULL)
        FreeVec(bta_task_struct);
    bta_task_stack = NULL;
    bta_task_struct = NULL;
}

static void free_driver(struct AHIAudioCtrlDrv *ac, struct BtaDriver *d)
{
    struct BTALibBase *base = bta_libbase;

    if (d->sig_ack >= 0)
        FreeSignal(d->sig_ack);
    release_buffers(d);
    ac->ahiac_DriverData = NULL;
    FreeVec(d);
    ObtainSemaphore(&base->lock);
    base->alloc_count = 0;
    ReleaseSemaphore(&base->lock);
}

ULONG bta_AllocAudio(struct TagItem *tags, struct AHIAudioCtrlDrv *ac)
{
    struct BTALibBase *base = bta_libbase;
    struct BtaDriver *d;
    struct Task *t;
    ULONG frame_bytes;

    UNUSED(tags);
    ObtainSemaphore(&base->lock);
    if (base->alloc_count != 0) {
        ReleaseSemaphore(&base->lock);
        return AHISF_ERROR;
    }
    base->alloc_count = 1;
    ReleaseSemaphore(&base->lock);

    d = (struct BtaDriver *)AllocVec(sizeof(*d), MEMF_PUBLIC | MEMF_CLEAR);
    if (d == NULL) {
        ObtainSemaphore(&base->lock);
        base->alloc_count = 0;
        ReleaseSemaphore(&base->lock);
        return AHISF_ERROR;
    }
    d->ac = ac;
    d->base = base;
    d->sig_ctl = -1;
    d->sig_ack = -1;
    d->out_volume = FIXED_ONE;
    d->in_gain = FIXED_ONE;
    ac->ahiac_DriverData = d;

    /* buffer sizes the mixer may be asked for */
    ac->ahiac_MinBuffSamples = BUFF_SAMPLES_MIN;
    ac->ahiac_MaxBuffSamples = BUFF_SAMPLES_MAX;
    d->mixbuf_frames = BUFF_SAMPLES_MAX;
    frame_bytes = ((ac->ahiac_Flags & AHIACF_HIFI) ? 4 : 2) * ((ac->ahiac_Flags & AHIACF_STEREO) ? 2 : 1);
    d->mixbuf = AllocVec(d->mixbuf_frames * frame_bytes, MEMF_PUBLIC | MEMF_CLEAR);
    d->fifo_size = BTA_FIFO_FRAMES;
    d->pcm_fifo = (WORD *)AllocVec(BTA_FIFO_FRAMES * 2 * sizeof(WORD), MEMF_PUBLIC | MEMF_CLEAR);
    if (d->mixbuf == NULL || d->pcm_fifo == NULL)
        goto fail;

    /* the driver task (an Exec task: it does no DOS I/O) */
    t = (struct Task *)AllocVec(sizeof(struct Task), MEMF_PUBLIC | MEMF_CLEAR);
    bta_task_struct = t;
    bta_task_stack = (UBYTE *)AllocVec(BTA_TASK_STACK, MEMF_PUBLIC | MEMF_CLEAR);
    if (t == NULL || bta_task_stack == NULL)
        goto fail_task;
    d->sig_ack = AllocSignal(-1);
    if (d->sig_ack < 0)
        goto fail_task;
    d->creator = FindTask(NULL);

    t->tc_Node.ln_Type = NT_TASK;
    t->tc_Node.ln_Pri = BTA_TASK_PRI;
    t->tc_Node.ln_Name = (char *)BTA_TASK_NAME;
    t->tc_SPLower = bta_task_stack;
    t->tc_SPUpper = bta_task_stack + BTA_TASK_STACK;
    t->tc_SPReg = bta_task_stack + BTA_TASK_STACK;
    t->tc_UserData = d;
    NewList(&t->tc_MemEntry);
    d->task = t;

    if (AddTask(t, (APTR)bta_task_entry, NULL) == NULL) {
        d->task = NULL;
        goto fail_task;
    }
    Wait(1UL << d->sig_ack);                 /* started, or failed and gone */
    if (!d->task_ok) {
        d->task = NULL;
        goto fail_task;
    }
    return AHISF_MIXING | AHISF_TIMING | AHISF_KNOWSTEREO | AHISF_KNOWHIFI | AHISF_CANRECORD;

fail_task:
    release_task_memory();
fail:
    free_driver(ac, d);
    return AHISF_ERROR;
}

void bta_FreeAudio(struct AHIAudioCtrlDrv *ac)
{
    struct BtaDriver *d = drv(ac);
    BYTE bit;

    if (d == NULL)
        return;
    if (d->task != NULL && d->task_ok) {
        bit = AllocSignal(-1);
        if (bit >= 0) {
            if (d->sig_ack >= 0)
                FreeSignal(d->sig_ack);
            d->sig_ack = bit;
            d->creator = FindTask(NULL);
            ctl_signal(d, BTA_REQ_QUIT);
            Wait(1UL << d->sig_ack);         /* the task has finished */
        } else {
            ctl_signal(d, BTA_REQ_QUIT);
        }
        d->task = NULL;
    }
    release_task_memory();
    free_driver(ac, d);
}

/* ---------------------------------------------------------------------- */
/* Disable / Enable                                                         */
/* ---------------------------------------------------------------------- */

/* The driver task calls the AHI hooks under Forbid(), so Forbid() here keeps
   them out like Disable() keeps out an interrupt. A semaphore can deadlock: the
   caller holds an AHI lock and waits for the hook, the hook (AHI_SetSound...)
   waits for that AHI lock (AHI prefs hung on the test tone). */
void bta_Disable(struct AHIAudioCtrlDrv *ac)
{
    UNUSED(ac);
    Forbid();
}

void bta_Enable(struct AHIAudioCtrlDrv *ac)
{
    UNUSED(ac);
    Permit();
}

/* ---------------------------------------------------------------------- */
/* Start / Update / Stop                                                    */
/* ---------------------------------------------------------------------- */

ULONG bta_Start(ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    struct BtaDriver *d = drv(ac);
    UWORD on = 0;

    bta_Stop(flags, ac);
    if (flags & AHISF_PLAY)
        on |= BTA_REQ_PLAY_ON;
    if (flags & AHISF_RECORD)
        on |= BTA_REQ_REC_ON;
    d->active |= (UWORD)(flags & (AHISF_PLAY | AHISF_RECORD));
    ctl_signal(d, on);
    return AHIE_OK;
}

void bta_Update(ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    UNUSED(flags);
    ctl_signal(drv(ac), BTA_REQ_UPDATE);
}

void bta_Stop(ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    struct BtaDriver *d = drv(ac);
    UWORD off = 0;

    if (flags & AHISF_PLAY)
        off |= BTA_REQ_PLAY_OFF;
    if (flags & AHISF_RECORD)
        off |= BTA_REQ_REC_OFF;
    /* hooks run under Forbid(): none is running now, and none is called after this */
    d->active &= (UWORD)~(flags & (AHISF_PLAY | AHISF_RECORD));
    if (off != 0)
        ctl_signal(d, off);
}

/* ---------------------------------------------------------------------- */
/* Sounds and effects: AHI mixes in software, so nothing here               */
/* ---------------------------------------------------------------------- */

ULONG bta_SetVol(UWORD ch, LONG vol, LONG pan, struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    UNUSED(ch); UNUSED(vol); UNUSED(pan); UNUSED(ac); UNUSED(flags);
    return AHIS_UNKNOWN;
}

ULONG bta_SetFreq(UWORD ch, ULONG freq, struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    UNUSED(ch); UNUSED(freq); UNUSED(ac); UNUSED(flags);
    return AHIS_UNKNOWN;
}

ULONG bta_SetSound(UWORD ch, UWORD sound, ULONG offset, LONG length,
                   struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    UNUSED(ch); UNUSED(sound); UNUSED(offset); UNUSED(length); UNUSED(ac); UNUSED(flags);
    return AHIS_UNKNOWN;
}

ULONG bta_SetEffect(APTR effect, struct AHIAudioCtrlDrv *ac)
{
    UNUSED(effect); UNUSED(ac);
    return AHIS_UNKNOWN;
}

ULONG bta_LoadSound(UWORD sound, ULONG type, APTR info, struct AHIAudioCtrlDrv *ac)
{
    UNUSED(sound); UNUSED(type); UNUSED(info); UNUSED(ac);
    return AHIS_UNKNOWN;
}

ULONG bta_UnloadSound(UWORD sound, struct AHIAudioCtrlDrv *ac)
{
    UNUSED(sound); UNUSED(ac);
    return AHIS_UNKNOWN;
}

/* ---------------------------------------------------------------------- */
/* GetAttr / HardwareControl                                                */
/* ---------------------------------------------------------------------- */

LONG bta_GetAttr(ULONG attr, LONG arg, LONG def, struct TagItem *tags, struct AHIAudioCtrlDrv *ac)
{
    UNUSED(tags);
    UNUSED(ac);
    switch (attr) {
    case AHIDB_Bits:
        return 16;
    case AHIDB_Frequencies:
        return BTA_NUM_RATES;
    case AHIDB_Frequency:
        return (arg >= 0 && arg < BTA_NUM_RATES) ? (LONG)bta_rates[arg] : (LONG)bta_rates[0];
    case AHIDB_Index:
        return (LONG)bta_nearest_rate_index((ULONG)arg);
    case AHIDB_MaxRecordSamples:
        return BTA_MAX_RECORD_SAMPLES;
    case AHIDB_Record:
    case AHIDB_FullDuplex:
    case AHIDB_Realtime:            /* AHI asks the driver, default FALSE: else the mode
                                       is offered only for the music unit */
        return TRUE;
    case AHIDB_Author:
        return (LONG)"BoingTooth";
    case AHIDB_Copyright:
        return (LONG)"MPL-2.0";
    case AHIDB_Version:
        return (LONG)"boingtooth.audio";
    case AHIDB_Annotation:
        return (LONG)"Bluetooth audio: A2DP playback, HFP microphone";
    case AHIDB_MinMonitorVolume:
    case AHIDB_MaxMonitorVolume:
        return 0;
    case AHIDB_MinInputGain:
        return 0;
    case AHIDB_MaxInputGain:
        return (LONG)FIXED_ONE;
    case AHIDB_MinOutputVolume:
        return 0;
    case AHIDB_MaxOutputVolume:
        return (LONG)FIXED_ONE;
    case AHIDB_Inputs:
        return 1;
    case AHIDB_Input:
        return (LONG)"Headset microphone";
    case AHIDB_Outputs:
        return 1;
    case AHIDB_Output:
        return (LONG)"Bluetooth";
    default:
        return def;
    }
}

static LONG clamp_fixed(LONG v)
{
    if (v < 0)
        return 0;
    if (v > (LONG)FIXED_ONE)
        return (LONG)FIXED_ONE;
    return v;
}

/* AHI's rule: TRUE after setting something, the state for a _Query, FALSE for
   what is unknown or not supported (monitor volume: its range is 0..0). */
LONG bta_HardwareControl(ULONG attr, LONG arg, struct AHIAudioCtrlDrv *ac)
{
    struct BtaDriver *d = drv(ac);

    switch (attr) {
    case AHIC_OutputVolume:
        d->out_volume = (ULONG)clamp_fixed(arg);
        ctl_signal(d, BTA_REQ_VOLUME);
        return TRUE;
    case AHIC_OutputVolume_Query:
        return (LONG)d->out_volume;
    case AHIC_InputGain:
        d->in_gain = (ULONG)clamp_fixed(arg);
        ctl_signal(d, BTA_REQ_GAIN);
        return TRUE;
    case AHIC_InputGain_Query:
        return (LONG)d->in_gain;
    case AHIC_Input:
    case AHIC_Output:
        return arg == 0;            /* there is only one of each */
    case AHIC_Input_Query:
    case AHIC_Output_Query:
        return 0;
    case AHIC_MonitorVolume:
    case AHIC_MonitorVolume_Query:
    default:
        return FALSE;
    }
}
