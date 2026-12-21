/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * SYS:Prefs/BoingTooth - GadTools preferences for boingtooth.device.
 * Opens the libraries and the device, runs the main loop.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <workbench/startup.h>
#include <workbench/workbench.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/gadtools.h>
#include <proto/icon.h>

#include "prefs.h"
#include "config.h"
#include "libc_min.h"

extern struct ExecBase   *SysBase;
extern struct DosLibrary *DOSBase;

struct IntuitionBase *IntuitionBase;
struct GfxBase       *GfxBase;
struct Library       *GadToolsBase;
struct Library       *IconBase;

struct PrefsState prefs;

static const char version[] __attribute__((used)) = VERSION_STRING;

static struct MsgPort     *timer_port;
static struct timerequest *timer_req;
static BOOL                timer_open;
static BOOL                timer_busy;

static void timer_start(void)
{
    timer_req->tr_node.io_Command = TR_ADDREQUEST;
    timer_req->tr_time.tv_secs = 1;
    timer_req->tr_time.tv_micro = 0;
    SendIO((struct IORequest *)timer_req);
    timer_busy = TRUE;
}

static BOOL timer_init(void)
{
    timer_port = CreateMsgPort();
    if (!timer_port)
        return FALSE;
    timer_req = (struct timerequest *)CreateIORequest(timer_port, sizeof(*timer_req));
    if (!timer_req)
        return FALSE;
    if (OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *)timer_req, 0) != 0)
        return FALSE;
    timer_open = TRUE;
    timer_start();
    return TRUE;
}

static void timer_exit(void)
{
    if (timer_busy) {
        AbortIO((struct IORequest *)timer_req);
        WaitIO((struct IORequest *)timer_req);
    }
    if (timer_open)
        CloseDevice((struct IORequest *)timer_req);
    if (timer_req)
        DeleteIORequest((struct IORequest *)timer_req);
    if (timer_port)
        DeleteMsgPort(timer_port);
}

static void close_libs(void)
{
    if (IconBase)       CloseLibrary(IconBase);
    if (GadToolsBase)   CloseLibrary(GadToolsBase);
    if (GfxBase)        CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase)  CloseLibrary((struct Library *)IntuitionBase);
}

static BOOL open_libs(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    GadToolsBase = OpenLibrary("gadtools.library", 39);
    IconBase = OpenLibrary("icon.library", 37);
    return IntuitionBase && GfxBase && GadToolsBase && IconBase;
}

static void fail_requester(const char *text)
{
    struct EasyStruct es;

    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (UBYTE *)"BoingTooth Preferences";
    es.es_TextFormat = (UBYTE *)text;
    es.es_GadgetFormat = (UBYTE *)"OK";
    if (IntuitionBase)
        EasyRequestArgs(NULL, &es, NULL, NULL);
}

/* PUBSCREEN from the shell template or from the icon's tooltypes. */
static BOOL public_screen_name(struct WBStartup *wb, char *out, ULONG size)
{
    BOOL files = FALSE;

    out[0] = 0;
    if (wb) {
        if (wb->sm_NumArgs > 0 && wb->sm_ArgList[0].wa_Name) {
            BPTR old = CurrentDir(wb->sm_ArgList[0].wa_Lock);
            struct DiskObject *dobj = GetDiskObject(wb->sm_ArgList[0].wa_Name);

            if (dobj) {
                STRPTR v = FindToolType(dobj->do_ToolTypes, "PUBSCREEN");

                if (v)
                    strncpy(out, (const char *)v, size - 1);
                if (FindToolType(dobj->do_ToolTypes, "FILES"))
                    files = TRUE;
                FreeDiskObject(dobj);
            }
            CurrentDir(old);
        }
    } else {
        LONG a[2] = { 0, 0 };
        struct RDArgs *rda = ReadArgs("PUBSCREEN/K,FILES/S", a, NULL);

        if (rda) {
            if (a[0])
                strncpy(out, (const char *)a[0], size - 1);
            files = a[1] != 0;
            FreeArgs(rda);
        }
    }
    out[size - 1] = 0;
    return files;
}

static void on_tick(void)
{
    static UWORD ticks;

    pd_handle_idcmp();                  /* answer timeout of a pairing dialog */
    ow_tick();
    if (++ticks % 2 == 0)
        gui_refresh_status();
}

LONG app_main(struct WBStartup *wb)
{
    char pubname[64];
    BOOL files;
    ULONG sigs, got;
    LONG rc = RETURN_FAIL;

    memset(&prefs, 0, sizeof(prefs));
    if (!open_libs()) {
        if (!wb)
            PutStr("BoingTooth Preferences need AmigaOS 3.0 or newer\n");
        else
            fail_requester("BoingTooth Preferences need AmigaOS 3.0 or newer");
        close_libs();
        return RETURN_FAIL;
    }

    files = public_screen_name(wb, pubname, sizeof(pubname));
    if (!ow_port_init(files)) {         /* another copy runs and has been told */
        close_libs();
        return RETURN_OK;
    }
    prefs.ps_Screen = LockPubScreen(pubname[0] ? (STRPTR)pubname : NULL);
    if (!prefs.ps_Screen)
        prefs.ps_Screen = LockPubScreen(NULL);
    if (!prefs.ps_Screen) {
        ow_port_exit();
        close_libs();
        return RETURN_FAIL;
    }
    prefs.ps_VisualInfo = GetVisualInfoA(prefs.ps_Screen, NULL);
    prefs.ps_ScrAttr = prefs.ps_Screen->Font;
    if (GfxBase->DefaultFont) {
        prefs.ps_FixedAttr.ta_Name = (STRPTR)GfxBase->DefaultFont->tf_Message.mn_Node.ln_Name;
        prefs.ps_FixedAttr.ta_YSize = GfxBase->DefaultFont->tf_YSize;
        prefs.ps_FixedAttr.ta_Style = FS_NORMAL;
        prefs.ps_FixedAttr.ta_Flags = FPF_ROMFONT;
    }
    lay_init(prefs.ps_Screen);
    dl_init();

    if (!prefs.ps_VisualInfo || !timer_init()) {
        fail_requester("Not enough resources to open the preferences");
        goto out;
    }
    if (!bio_open()) {
        fail_requester("BoingTooth cannot be started.\n"
                       "Is boingtooth.device in DEVS: and is this a PiStorm with Emu68?\n"
                       "See C:BoingTooth LOG.");
        goto out;
    }
    if (bio_getconfig(&prefs.ps_Cfg, 0) != 0) {
        fail_requester("Cannot read the BoingTooth settings");
        goto out;
    }
    prefs.ps_Start = prefs.ps_Cfg;
    obp_load(&prefs.ps_Obx, FALSE, NULL);
    prefs.ps_ObxStart = prefs.ps_Obx;
    bio_getinfo(&prefs.ps_Info);
    bio_list();
    prefs.ps_Running = TRUE;

    if (!gui_open()) {
        fail_requester("Cannot open the preferences window");
        goto out;
    }
    gui_refresh_status();
    gui_refresh_list();
    if (files)
        ow_open();

    while (prefs.ps_Running) {
        sigs = gui_sigmask() | bio_sigmask() | pd_sigmask() | dw_sigmask() | sw_sigmask() |
               ow_sigmask() | ow_port_sigmask() |
               (1UL << timer_port->mp_SigBit) | SIGBREAKF_CTRL_C;
        got = Wait(sigs);
        if (got & SIGBREAKF_CTRL_C)
            prefs.ps_Running = FALSE;
        if (got & (1UL << timer_port->mp_SigBit)) {
            if (GetMsg(timer_port)) {
                timer_busy = FALSE;
                on_tick();
                timer_start();
            }
        }
        gui_handle_idcmp();             /* before bio_handle(): a list click refers to the list as shown */
        bio_handle();
        pd_handle_idcmp();
        dw_handle_idcmp();
        sw_handle_idcmp();
        ow_handle_idcmp();
        ow_port_handle();
    }
    rc = RETURN_OK;

out:
    pd_close();
    dw_close();
    sw_close();
    ow_close();
    gui_close();
    bio_close();
    timer_exit();
    dl_free();
    if (prefs.ps_VisualInfo)
        FreeVisualInfo(prefs.ps_VisualInfo);
    UnlockPubScreen(NULL, prefs.ps_Screen);
    ow_port_exit();
    close_libs();
    return rc;
}
