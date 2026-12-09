/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * boingtooth.audio: the AHI sub-library. Entry point, RomTag, library
 * vectors and the register stubs that call the C bodies in bta_sub.c.
 * This file must be the first object of the binary.
 */

#include <exec/resident.h>
#include <proto/exec.h>

#include "bta_internal.h"

/* If somebody runs the file, it returns -1 at once. */
int __attribute__((no_reorder)) _start(void)
{
    return -1;
}

struct ExecBase   *SysBase;
struct Library    *UtilityBase;
struct BTALibBase *bta_libbase;

static const char bta_verstring[] __attribute__((used)) = VERSION_STRING;

/* ---------------------------------------------------------------------- */
/* Library vectors                                                          */
/* ---------------------------------------------------------------------- */

static struct BTALibBase *lib_init(REGARG(struct BTALibBase *base, "d0"),
                                   REGARG(BPTR seg, "a0"),
                                   REGARG(struct ExecBase *sb, "a6"));
static struct Library *lib_open(REGARG(ULONG version, "d0"), REGARG(struct BTALibBase *base, "a6"));
static BPTR  lib_close(REGARG(struct BTALibBase *base, "a6"));
static BPTR  lib_expunge(REGARG(struct BTALibBase *base, "a6"));
static ULONG lib_extfunc(void);

static ULONG lib_AllocAudio(REGARG(struct TagItem *tags, "a1"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static void  lib_FreeAudio(REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static void  lib_Disable(REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static void  lib_Enable(REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static ULONG lib_Start(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static void  lib_Update(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static void  lib_Stop(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static ULONG lib_SetVol(REGARG(UWORD ch, "d0"), REGARG(LONG vol, "d1"), REGARG(LONG pan, "d2"),
                        REGARG(struct AHIAudioCtrlDrv *ac, "a2"), REGARG(ULONG flags, "d3"));
static ULONG lib_SetFreq(REGARG(UWORD ch, "d0"), REGARG(ULONG freq, "d1"),
                         REGARG(struct AHIAudioCtrlDrv *ac, "a2"), REGARG(ULONG flags, "d2"));
static ULONG lib_SetSound(REGARG(UWORD ch, "d0"), REGARG(UWORD sound, "d1"), REGARG(ULONG offset, "d2"),
                          REGARG(LONG length, "d3"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"),
                          REGARG(ULONG flags, "d4"));
static ULONG lib_SetEffect(REGARG(APTR effect, "a0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static ULONG lib_LoadSound(REGARG(UWORD sound, "d0"), REGARG(ULONG type, "d1"), REGARG(APTR info, "a0"),
                           REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static ULONG lib_UnloadSound(REGARG(UWORD sound, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static LONG  lib_GetAttr(REGARG(ULONG attr, "d0"), REGARG(LONG arg, "d1"), REGARG(LONG def, "d2"),
                         REGARG(struct TagItem *tags, "a1"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"));
static LONG  lib_HardwareControl(REGARG(ULONG attr, "d0"), REGARG(LONG arg, "d1"),
                                 REGARG(struct AHIAudioCtrlDrv *ac, "a2"));

/* Order = the AHI sub-library LVOs after Open, Close, Expunge, Reserved
   (-30 AllocAudio ... -114 HardwareControl). */
static const APTR lib_functions[] = {
    (APTR)lib_open, (APTR)lib_close, (APTR)lib_expunge, (APTR)lib_extfunc,
    (APTR)lib_AllocAudio, (APTR)lib_FreeAudio, (APTR)lib_Disable, (APTR)lib_Enable,
    (APTR)lib_Start, (APTR)lib_Update, (APTR)lib_Stop,
    (APTR)lib_SetVol, (APTR)lib_SetFreq, (APTR)lib_SetSound, (APTR)lib_SetEffect,
    (APTR)lib_LoadSound, (APTR)lib_UnloadSound, (APTR)lib_GetAttr, (APTR)lib_HardwareControl,
    (APTR)-1
};

static const APTR init_table[] = {
    (APTR)sizeof(struct BTALibBase), (APTR)lib_functions, NULL, (APTR)lib_init
};

static const struct Resident romtag __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&romtag,
    (APTR)(&romtag + 1),
    RTF_AUTOINIT,
    BTA_LIB_VERSION,
    NT_LIBRARY,
    0,
    (char *)BTA_LIB_NAME,
    (char *)DEVICE_IDSTRING,
    (APTR)init_table
};

/* ---------------------------------------------------------------------- */
/* Init / Open / Close / Expunge                                            */
/* ---------------------------------------------------------------------- */

static void free_base(struct BTALibBase *base)
{
    ULONG neg = base->lib.lib_NegSize;
    ULONG pos = base->lib.lib_PosSize;

    FreeMem((char *)base - neg, neg + pos);
}

static struct BTALibBase *lib_init(REGARG(struct BTALibBase *base, "d0"),
                                   REGARG(BPTR seg, "a0"),
                                   REGARG(struct ExecBase *sb, "a6"))
{
    SysBase = sb;
    base->seglist = seg;
    base->sys = sb;
    base->lib.lib_Node.ln_Type = NT_LIBRARY;
    base->lib.lib_Node.ln_Name = (char *)BTA_LIB_NAME;
    base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    base->lib.lib_Version = BTA_LIB_VERSION;
    base->lib.lib_Revision = BTA_LIB_REVISION;
    base->lib.lib_IdString = (APTR)DEVICE_IDSTRING;
    InitSemaphore(&base->lock);
    base->alloc_count = 0;

    UtilityBase = OpenLibrary("utility.library", BTA_UTILITY_VERSION);
    if (UtilityBase == NULL) {
        free_base(base);
        return NULL;
    }
    base->utility = UtilityBase;
    bta_libbase = base;
    return base;
}

static struct Library *lib_open(REGARG(ULONG version, "d0"), REGARG(struct BTALibBase *base, "a6"))
{
    UNUSED(version);
    base->lib.lib_OpenCnt++;
    base->lib.lib_Flags &= (UBYTE)~LIBF_DELEXP;
    return &base->lib;
}

static BPTR lib_expunge(REGARG(struct BTALibBase *base, "a6"))
{
    BPTR seg;

    if (base->lib.lib_OpenCnt != 0 || base->alloc_count != 0) {
        base->lib.lib_Flags |= LIBF_DELEXP;
        return 0;
    }
    seg = base->seglist;
    Remove(&base->lib.lib_Node);
    CloseLibrary(UtilityBase);
    UtilityBase = NULL;
    bta_libbase = NULL;
    free_base(base);
    return seg;
}

static BPTR lib_close(REGARG(struct BTALibBase *base, "a6"))
{
    if (base->lib.lib_OpenCnt != 0)
        base->lib.lib_OpenCnt--;
    if (base->lib.lib_OpenCnt == 0 && (base->lib.lib_Flags & LIBF_DELEXP))
        return lib_expunge(base);
    return 0;
}

static ULONG lib_extfunc(void)
{
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Register stubs                                                           */
/* ---------------------------------------------------------------------- */

static ULONG lib_AllocAudio(REGARG(struct TagItem *tags, "a1"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_AllocAudio(tags, ac);
}

static void lib_FreeAudio(REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    bta_FreeAudio(ac);
}

static void lib_Disable(REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    bta_Disable(ac);
}

static void lib_Enable(REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    bta_Enable(ac);
}

static ULONG lib_Start(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_Start(flags, ac);
}

static void lib_Update(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    bta_Update(flags, ac);
}

static void lib_Stop(REGARG(ULONG flags, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    bta_Stop(flags, ac);
}

static ULONG lib_SetVol(REGARG(UWORD ch, "d0"), REGARG(LONG vol, "d1"), REGARG(LONG pan, "d2"),
                        REGARG(struct AHIAudioCtrlDrv *ac, "a2"), REGARG(ULONG flags, "d3"))
{
    return bta_SetVol(ch, vol, pan, ac, flags);
}

static ULONG lib_SetFreq(REGARG(UWORD ch, "d0"), REGARG(ULONG freq, "d1"),
                         REGARG(struct AHIAudioCtrlDrv *ac, "a2"), REGARG(ULONG flags, "d2"))
{
    return bta_SetFreq(ch, freq, ac, flags);
}

static ULONG lib_SetSound(REGARG(UWORD ch, "d0"), REGARG(UWORD sound, "d1"), REGARG(ULONG offset, "d2"),
                          REGARG(LONG length, "d3"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"),
                          REGARG(ULONG flags, "d4"))
{
    return bta_SetSound(ch, sound, offset, length, ac, flags);
}

static ULONG lib_SetEffect(REGARG(APTR effect, "a0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_SetEffect(effect, ac);
}

static ULONG lib_LoadSound(REGARG(UWORD sound, "d0"), REGARG(ULONG type, "d1"), REGARG(APTR info, "a0"),
                           REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_LoadSound(sound, type, info, ac);
}

static ULONG lib_UnloadSound(REGARG(UWORD sound, "d0"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_UnloadSound(sound, ac);
}

static LONG lib_GetAttr(REGARG(ULONG attr, "d0"), REGARG(LONG arg, "d1"), REGARG(LONG def, "d2"),
                        REGARG(struct TagItem *tags, "a1"), REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_GetAttr(attr, arg, def, tags, ac);
}

static LONG lib_HardwareControl(REGARG(ULONG attr, "d0"), REGARG(LONG arg, "d1"),
                                REGARG(struct AHIAudioCtrlDrv *ac, "a2"))
{
    return bta_HardwareControl(attr, arg, ac);
}
