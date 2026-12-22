/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex Workbench integration (P8 11.4): the two items of the "Bluetooth"
 * menu (of the Tools menu before workbench.library 45), the "Bluetooth"
 * AppIcon, AppMessages (dropped / selected files) and the send queue.
 *
 * The menu items are there whenever Workbench runs, the AppIcon only when the
 * APPICON setting is on. Without workbench.library every function here does
 * nothing.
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
#define ID_APPTITLE 4

#define WB_TITLE_VERSION 45                /* WBAPPMENUA_GetTitleKey */

#define WB_PATH_MAX OBX_PATH_MAX
#define WB_RETRY_MS 2000                   /* retry until Workbench runs */

static struct ObxTimer wb_retry_t;         /* zero (not armed) until obx_wb_init */
static struct AppMenuItem *menu_title;     /* our own "Bluetooth" menu */
static ULONG menu_key;                     /* its key, 0 = items go to Tools */
static BOOL  menu_in_tools;                /* own menu refused by this Workbench */

static BOOL wb_active(void)
{
    return WorkbenchBase && obx_g.appport;
}

/* AppIcon and menu items on/off ------------------------------------------ */

static void icon_remove(void)
{
    if (obx_g.appicon) {
        RemoveAppIcon(obx_g.appicon);
        obx_g.appicon = NULL;
    }
    if (obx_g.appdobj) {
        FreeDiskObject(obx_g.appdobj);
        obx_g.appdobj = NULL;
    }
}

static void menu_remove(void)
{
    /* the items first, then the title they hang on */
    if (obx_g.menu_send) {
        RemoveAppMenuItem(obx_g.menu_send);
        obx_g.menu_send = NULL;
    }
    if (obx_g.menu_prefs) {
        RemoveAppMenuItem(obx_g.menu_prefs);
        obx_g.menu_prefs = NULL;
    }
    if (menu_title) {
        RemoveAppMenuItem(menu_title);
        menu_title = NULL;
    }
    menu_key = 0;
    menu_in_tools = FALSE;
}

static struct AppMenuItem *menu_item(ULONG id, const char *text)
{
    struct TagItem tags[2];

    tags[0].ti_Tag = menu_key ? WBAPPMENUA_UseKey : TAG_IGNORE;
    tags[0].ti_Data = menu_key;
    tags[1].ti_Tag = TAG_DONE;
    tags[1].ti_Data = 0;
    return AddAppMenuItemA(id, 0, (CONST_STRPTR)text, obx_g.appport, menu_key ? tags : NULL);
}

static BOOL menu_try_title(void)
{
    struct TagItem tags[2];

    menu_key = 0;
    tags[0].ti_Tag = WBAPPMENUA_GetTitleKey;
    tags[0].ti_Data = (ULONG)&menu_key;
    tags[1].ti_Tag = TAG_DONE;
    tags[1].ti_Data = 0;
    menu_title = AddAppMenuItemA(ID_APPTITLE, 0, (CONST_STRPTR) "Bluetooth", obx_g.appport, tags);
    if (menu_title && menu_key)
        return TRUE;
    if (menu_title) {                      /* tag ignored: this is a plain Tools item */
        RemoveAppMenuItem(menu_title);
        menu_title = NULL;
        menu_in_tools = TRUE;
    }
    menu_key = 0;
    return FALSE;
}

/* Adds whatever is missing of the two items, in a menu of our own where
   Workbench can make one, else in Tools. */
static void menu_add(void)
{
    if (!menu_title && !menu_in_tools) {
        if (WorkbenchBase->lib_Version < WB_TITLE_VERSION) {
            menu_in_tools = TRUE;
        } else if (!menu_try_title() && !menu_in_tools) {
            /* Refused: Workbench does not run yet, or it does and has no own
               menus for us. A plain item tells which; the title is tried once
               more, as Workbench may have started in between. */
            struct AppMenuItem *probe = menu_item(ID_APPSEND, "Send to Bluetooth device...");

            if (!probe)
                return;                    /* not running: wb_retry */
            RemoveAppMenuItem(probe);
            if (!menu_try_title())
                menu_in_tools = TRUE;
        }
    }
    if (!obx_g.menu_send)
        obx_g.menu_send = menu_item(ID_APPSEND, "Send to Bluetooth device...");
    if (!obx_g.menu_prefs)
        obx_g.menu_prefs = menu_item(ID_APPPREFS, "Bluetooth file exchange...");
}

static void icon_add(void)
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
}

static void wb_retry(APTR arg)
{
    (void)arg;
    obx_wb_refresh();
}

void obx_wb_refresh(void)
{
    BOOL icon = obx_g.prefs.appicon && IconBase;

    if (!wb_active())
        return;
    menu_add();
    if (icon)
        icon_add();
    else
        icon_remove();
    /* At boot SERVE starts from S:User-Startup, before LoadWB, and Workbench
       refuses AppIcons and AppMenuItems until it runs: try again until
       everything is there. */
    if ((icon && !obx_g.appicon) || !obx_g.menu_send || !obx_g.menu_prefs)
        obx_timer_set(&wb_retry_t, WB_RETRY_MS);
    else
        obx_timer_stop(&wb_retry_t);
}

BOOL obx_wb_init(void)
{
    if (!WorkbenchBase)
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
    if (wb_active()) {
        icon_remove();
        menu_remove();
    }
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

/* The send item of the menu chosen with no icon selected. Workbench replacements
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
