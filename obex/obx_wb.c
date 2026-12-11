/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex Workbench integration (P8 11.4): the "Bluetooth" AppIcon, the two
 * Tools-menu items, AppMessages (dropped / selected files) and the send queue.
 *
 * Everything is active only when workbench.library and icon.library are open
 * and the APPICON setting is on; otherwise every function here does nothing.
 *
 * The queue is obx_g.jobs. A job is appended with obx_wb_queue(); when no job
 * runs (obx_g.cur_job == NULL) obx_job_next() is called to take the head of
 * the list and start it. File lists are AllocVec'ed arrays of AllocVec'ed
 * strings, owned by the chooser and then by the job.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/lists.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dosasl.h>
#include <workbench/workbench.h>
#include <workbench/startup.h>
#include <libraries/asl.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/wb.h>
#include <proto/icon.h>
#include <proto/asl.h>

#include "obex.h"
#include "libc_min.h"

#define ID_APPICON  1
#define ID_APPSEND  2
#define ID_APPPREFS 3

#define WB_PATH_MAX OBX_PATH_MAX
#define WB_RETRY_MS 2000                   /* AppIcon retry until Workbench runs */

static struct ObxTimer wb_retry_t;         /* zero (not armed) until obx_wb_init */

static BOOL wb_active(void)
{
    return WorkbenchBase && IconBase && obx_g.appport;
}

/* AppIcon and menu items on/off ------------------------------------------ */

static void wb_remove(void)
{
    if (obx_g.appicon) {
        RemoveAppIcon(obx_g.appicon);
        obx_g.appicon = NULL;
    }
    if (obx_g.menu_send) {
        RemoveAppMenuItem(obx_g.menu_send);
        obx_g.menu_send = NULL;
    }
    if (obx_g.menu_prefs) {
        RemoveAppMenuItem(obx_g.menu_prefs);
        obx_g.menu_prefs = NULL;
    }
    if (obx_g.appdobj) {
        FreeDiskObject(obx_g.appdobj);
        obx_g.appdobj = NULL;
    }
}

/* Adds whatever is missing of the AppIcon and the two menu items. */
static void wb_add(void)
{
    struct DiskObject *dobj;

    if (!obx_g.appicon) {
        dobj = GetDiskObject((STRPTR)"PROGDIR:BTObex");
        if (!dobj)
            dobj = GetDefDiskObject(WBTOOL);
        if (dobj) {
            dobj->do_CurrentX = NO_ICON_POSITION;
            dobj->do_CurrentY = NO_ICON_POSITION;
            obx_g.appicon = AddAppIconA(ID_APPICON, 0, (CONST_STRPTR) "Bluetooth",
                                        obx_g.appport, 0, dobj, NULL);
            if (obx_g.appicon)
                obx_g.appdobj = dobj;
            else
                FreeDiskObject(dobj);
        }
    }
    if (!obx_g.menu_send)
        obx_g.menu_send = AddAppMenuItemA(ID_APPSEND, 0,
                                          (CONST_STRPTR) "Send to Bluetooth device...",
                                          obx_g.appport, NULL);
    if (!obx_g.menu_prefs)
        obx_g.menu_prefs = AddAppMenuItemA(ID_APPPREFS, 0,
                                           (CONST_STRPTR) "Bluetooth file exchange...",
                                           obx_g.appport, NULL);
}

static void wb_retry(APTR arg)
{
    (void)arg;
    obx_wb_refresh();
}

void obx_wb_refresh(void)
{
    if (!wb_active())
        return;
    if (obx_g.prefs.appicon) {
        wb_add();
        /* At boot SERVE starts from S:User-Startup, before LoadWB, and
           Workbench refuses AppIcons and AppMenuItems until it runs: try
           again until everything is there. */
        if (!obx_g.appicon || !obx_g.menu_send || !obx_g.menu_prefs)
            obx_timer_set(&wb_retry_t, WB_RETRY_MS);
    } else {
        obx_timer_stop(&wb_retry_t);
        wb_remove();
    }
}

BOOL obx_wb_init(void)
{
    if (!WorkbenchBase || !IconBase)
        return TRUE;                       /* no Workbench: nothing to do */
    obx_g.appport = CreateMsgPort();
    if (!obx_g.appport)
        return FALSE;
    obx_timer_init(&wb_retry_t, wb_retry, NULL);
    obx_wb_refresh();
    return TRUE;
}

void obx_wb_exit(void)
{
    struct ObxJob *job;

    obx_timer_stop(&wb_retry_t);
    wb_remove();
    if (obx_g.appport) {
        struct Message *m;

        while ((m = GetMsg(obx_g.appport)) != NULL)
            ReplyMsg(m);
        DeleteMsgPort(obx_g.appport);
        obx_g.appport = NULL;
    }
    while ((job = (struct ObxJob *)RemHead((struct List *)&obx_g.jobs)) != NULL)
        obx_job_free(job);
}

ULONG obx_wb_sigmask(void)
{
    return obx_g.appport ? 1UL << obx_g.appport->mp_SigBit : 0;
}

/* Send queue --------------------------------------------------------------- */

BOOL obx_wb_queue(struct ObxJob *job)
{
    struct ObxJob *j;
    ULONG n = obx_g.cur_job ? 1 : 0;

    for (j = (struct ObxJob *)obx_g.jobs.mlh_Head; j->node.mln_Succ;
         j = (struct ObxJob *)j->node.mln_Succ)
        n++;
    if (n >= OBX_QUEUE_MAX)
        return FALSE;
    AddTail((struct List *)&obx_g.jobs, (struct Node *)job);
    if (!obx_g.cur_job)
        obx_job_next();
    return TRUE;
}

/* AppMessages ----------------------------------------------------------------- */

static void free_list(char **files, ULONG n)
{
    ULONG i;

    for (i = 0; i < n; i++)
        FreeVec(files[i]);
    FreeVec(files);
}

/* Full paths of the plain files of a WBArg list (an AppMessage's or an ASL
   requester's; drawers and unreadable objects skipped); NULL-terminated
   AllocVec array, or NULL if none. */
static char **collect_files(LONG numargs, struct WBArg *args, ULONG *skipped)
{
    char **files;
    ULONG n = 0;
    LONG i;
    struct FileInfoBlock *fib;
    char *path;

    *skipped = 0;
    if (numargs <= 0 || !args)
        return NULL;
    files = AllocVec(((ULONG)numargs + 1) * sizeof(char *), MEMF_PUBLIC | MEMF_CLEAR);
    fib = AllocDosObject(DOS_FIB, NULL);
    path = AllocVec(WB_PATH_MAX, MEMF_PUBLIC);
    if (!files || !fib || !path) {
        if (files)
            FreeVec(files);
        if (fib)
            FreeDosObject(DOS_FIB, fib);
        if (path)
            FreeVec(path);
        return NULL;
    }
    for (i = 0; i < numargs; i++) {
        struct WBArg *wa = &args[i];
        BPTR lk;
        BOOL isfile = FALSE;

        if (!wa->wa_Lock || !wa->wa_Name || !wa->wa_Name[0]) {
            (*skipped)++;                  /* a drawer or disk itself */
            continue;
        }
        if (!NameFromLock(wa->wa_Lock, (STRPTR)path, WB_PATH_MAX) ||
            !AddPart((STRPTR)path, wa->wa_Name, WB_PATH_MAX)) {
            (*skipped)++;
            continue;
        }
        lk = Lock((STRPTR)path, ACCESS_READ);
        if (lk) {
            if (Examine(lk, fib) && fib->fib_DirEntryType < 0)
                isfile = TRUE;
            UnLock(lk);
        }
        if (!isfile) {
            (*skipped)++;
            continue;
        }
        files[n] = AllocVec((ULONG)strlen(path) + 1, MEMF_PUBLIC);
        if (!files[n]) {
            free_list(files, n);
            files = NULL;
            break;
        }
        strcpy(files[n], path);
        n++;
    }
    FreeVec(path);
    FreeDosObject(DOS_FIB, fib);
    if (files && n == 0) {
        FreeVec(files);
        files = NULL;
    }
    return files;
}

/* The Tools menu item chosen with no icon selected. Workbench replacements
   (Directory Opus, Scalos) send it without the files selected in their own
   windows: the files are then asked for with an ASL requester. Returns the
   files as collect_files() does, or NULL; *cancelled is TRUE if the user
   cancelled or chose nothing. AslRequest() blocks: while the requester is
   open, a file sent to the Amiga waits until it closes. */
static char **ask_files(BOOL *cancelled)
{
    struct FileRequester *fr;
    char **files = NULL;
    ULONG skipped;

    *cancelled = FALSE;
    if (!AslBase)
        return NULL;
    fr = (struct FileRequester *)AllocAslRequestTags(ASL_FileRequest,
            ASLFR_TitleText, (ULONG)"Send to Bluetooth device",
            ASLFR_PositiveText, (ULONG)"Send",
            ASLFR_DoMultiSelect, TRUE,
            ASLFR_RejectIcons, TRUE,
            TAG_DONE);
    if (!fr)
        return NULL;
    if (!AslRequest(fr, NULL)) {
        *cancelled = TRUE;
    } else if (fr->fr_NumArgs > 0) {
        files = collect_files(fr->fr_NumArgs, fr->fr_ArgList, &skipped);
    } else if (fr->fr_File && fr->fr_File[0] && fr->fr_Drawer) {
        /* a name typed in the File field: no ArgList */
        BPTR lk = Lock((STRPTR)fr->fr_Drawer, ACCESS_READ);

        if (lk) {
            struct WBArg wa;

            wa.wa_Lock = lk;
            wa.wa_Name = (STRPTR)fr->fr_File;
            files = collect_files(1, &wa, &skipped);
            UnLock(lk);
        }
    } else {
        *cancelled = TRUE;                 /* OK with nothing chosen */
    }
    FreeAslRequest(fr);
    return files;
}

static void send_files(struct AppMessage *am)
{
    ULONG skipped;
    char **files;

    if (am->am_NumArgs <= 0) {
        BOOL cancelled;

        files = ask_files(&cancelled);
        if (cancelled)
            return;
        if (!files && !AslBase) {
            obx_ui_error("Select the files to send first, then choose this item again.");
            return;
        }
        /* otherwise no files: only drawers chosen, or no memory (below) */
    } else {
        files = collect_files(am->am_NumArgs, am->am_ArgList, &skipped);
    }
    if (!files) {
        obx_ui_error("Nothing to send: only files can be sent, not drawers.");
        return;
    }
    if (!obx_chooser_open(files)) {
        ULONG n = 0;

        while (files[n])                   /* refused: the files are still ours */
            n++;
        free_list(files, n);
        obx_ui_error("Cannot open the Bluetooth device window.");
    }
}

void obx_wb_message(struct AppMessage *am)
{
    if (!wb_active() || !am)
        return;
    switch (am->am_Type) {
    case AMTYPE_APPICON:
        if (am->am_NumArgs > 0)
            send_files(am);                /* files dropped on the icon */
        else
            obp_prefs_open();              /* double-click */
        break;
    case AMTYPE_APPMENUITEM:
        if (am->am_ID == ID_APPSEND)
            send_files(am);
        else if (am->am_ID == ID_APPPREFS)
            obp_prefs_open();
        break;
    default:
        break;
    }
}

void obx_wb_handle(void)
{
    struct AppMessage *am;

    if (!obx_g.appport)
        return;
    while ((am = (struct AppMessage *)GetMsg(obx_g.appport)) != NULL) {
        obx_wb_message(am);
        ReplyMsg((struct Message *)am);
    }
}
