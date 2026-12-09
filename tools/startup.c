/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Program entry for C:BoingTooth and SYS:Prefs/BoingTooth (no C runtime).
 * Opens dos.library and utility.library, fetches the Workbench startup
 * message when started from Workbench, calls app_main(), replies the message
 * after the program ended.
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <workbench/startup.h>
#include <proto/exec.h>
#include <proto/dos.h>

struct ExecBase   *SysBase;
struct DosLibrary *DOSBase;
struct Library    *UtilityBase;

/* Implemented by the program: wb is NULL when started from a shell. */
extern LONG app_main(struct WBStartup *wb);

LONG _start(void)
{
    struct Process *me;
    struct WBStartup *wb = NULL;
    LONG rc = RETURN_FAIL;

    SysBase = *(struct ExecBase **)4UL;
    me = (struct Process *)FindTask(NULL);
    if (!me->pr_CLI) {
        WaitPort(&me->pr_MsgPort);
        wb = (struct WBStartup *)GetMsg(&me->pr_MsgPort);
    }

    DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 37);
    UtilityBase = OpenLibrary("utility.library", 37);
    if (DOSBase && UtilityBase)
        rc = app_main(wb);

    if (UtilityBase)
        CloseLibrary(UtilityBase);
    if (DOSBase)
        CloseLibrary((struct Library *)DOSBase);
    if (wb) {
        Forbid();
        ReplyMsg(&wb->sm_Message);
    }
    return rc;
}
