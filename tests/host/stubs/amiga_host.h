/* Host test stand-in for the AmigaOS headers the tested sources include.
 *
 * Why this exists: the target is big-endian with 32-bit long and pointers, the
 * host is little-endian with 64-bit long. The sources use the Amiga types
 * (ULONG, LONG, UWORD ...), so they are mapped here to fixed-width stdint types
 * and the sources compile unchanged, without -Dlong=int tricks. Only the few
 * system structures and calls the tested files touch are declared. Every
 * exec, dos, proto and devices header in this directory just includes this file. */
#ifndef HOST_AMIGA_H
#define HOST_AMIGA_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef int32_t  LONG;
typedef uint32_t ULONG;
typedef int16_t  WORD;
typedef uint16_t UWORD;
typedef int8_t   BYTE;
typedef uint8_t  UBYTE;
typedef int16_t  BOOL;
typedef void    *APTR;
typedef char    *STRPTR;
typedef const char *CONST_STRPTR;
typedef ULONG    BPTR;
typedef ULONG    BSTR;
typedef double   FLOAT_UNUSED;
#define CONST const
#define VOID  void
#define TRUE  1
#define FALSE 0
#define MAXBYTE 127

struct MinNode  { struct MinNode *mln_Succ, *mln_Pred; };
struct Node     { struct Node *ln_Succ, *ln_Pred; UBYTE ln_Type; BYTE ln_Pri; char *ln_Name; };
struct List     { struct Node *lh_Head, *lh_Tail, *lh_TailPred; UBYTE lh_Type, l_pad; };
struct MinList  { struct MinNode *mlh_Head, *mlh_Tail, *mlh_TailPred; };
struct Message  { struct Node mn_Node; struct MsgPort *mn_ReplyPort; UWORD mn_Length; };
struct MsgPort  { struct Node mp_Node; UBYTE mp_Flags, mp_SigBit; void *mp_SigTask; struct List mp_MsgList; };
struct Library  { struct Node lib_Node; UBYTE lib_Flags, lib_pad; UWORD lib_NegSize, lib_PosSize, lib_Version, lib_Revision; APTR lib_IdString; ULONG lib_Sum; UWORD lib_OpenCnt; };
struct Device   { struct Library dd_Library; };
struct Unit     { struct MsgPort unit_MsgPort; UBYTE unit_flags, unit_pad; UWORD unit_OpenCnt; };
struct Task     { struct Node tc_Node; UBYTE tc_Flags, tc_State; };
struct Process  { struct Task pr_Task; };
struct ExecBase { struct Library LibNode; };
struct DosLibrary { struct Library dl_lib; };
struct IORequest { struct Message io_Message; struct Device *io_Device; struct Unit *io_Unit; UWORD io_Command; UBYTE io_Flags; BYTE io_Error; };
struct IOStdReq  { struct Message io_Message; struct Device *io_Device; struct Unit *io_Unit; UWORD io_Command; UBYTE io_Flags; BYTE io_Error;
                   ULONG io_Actual, io_Length; APTR io_Data; ULONG io_Offset; };
struct timerequest { struct IORequest tr_node; struct { ULONG tv_secs, tv_micro; } tr_time; };
struct SignalSemaphore { struct Node ss_Link; WORD ss_NestCount; };

/* opaque system types the obex/ headers only point to */
struct WBStartup; struct Window; struct Screen; struct AppIcon; struct AppMenuItem; struct DiskObject;
struct IntuitionBase; struct GfxBase; struct Gadget; struct IntuiMessage; struct Locale { LONG loc_GMTOffset; };
struct DateStamp { LONG ds_Days, ds_Minute, ds_Tick; };
struct ClockData { UWORD sec, min, hour, mday, month, year, wday; };
struct AHIAudioCtrlDrv; struct TagItem; struct AppMessage; struct FileInfoBlock; struct DateTime; struct TextAttr; struct Hook;
#define TICKS_PER_SECOND 50
#define RETURN_OK 0
#define RETURN_WARN 5
#define RETURN_ERROR 10
#define RETURN_FAIL 20

#define NT_PROCESS 13
#define NT_TASK 1
#define MEMF_ANY 0UL
#define MEMF_CLEAR 0x10000UL
#define MEMF_PUBLIC 1UL
#define MODE_OLDFILE 1005
#define MODE_NEWFILE 1006
#define ACCESS_READ (-2)
#define IOERR_OPENFAIL (-1)
#define IOERR_ABORTED (-2)
#define IOERR_NOCMD (-3)
#define IOERR_BADLENGTH (-4)
#define IOERR_BADADDRESS (-5)
#define IOERR_UNITBUSY (-6)
#define IOERR_SELFTEST (-7)
#define CMD_NONSTD 9
#define CMD_RESET 1
#define CMD_READ 2
#define CMD_WRITE 3
#define CMD_UPDATE 4
#define CMD_CLEAR 5
#define CMD_STOP 6
#define CMD_START 7
#define CMD_FLUSH 8
#define IOF_QUICK 1
#define TD_LAST 0
#define SIGBREAKF_CTRL_C 0x1000UL
#define UNIT_ECLOCK 4

struct Locale *OpenLocale(CONST_STRPTR name);
void  CloseLocale(struct Locale *l);
ULONG Date2Amiga(const struct ClockData *cd);
void  Amiga2Date(ULONG secs, struct ClockData *cd);

/* Host implementations in amiga_host.c (files are plain stdio files). */
extern struct ExecBase *SysBase;
extern struct DosLibrary *DOSBase;
extern struct Library *UtilityBase;
extern struct Device *TimerBase;
BPTR  Open(CONST_STRPTR name, LONG mode);
LONG  Close(BPTR fh);
LONG  Read(BPTR fh, APTR buf, LONG len);
LONG  Write(BPTR fh, const void *buf, LONG len);
STRPTR FGets(BPTR fh, STRPTR buf, ULONG len);
BPTR  Lock(CONST_STRPTR name, LONG mode);
void  UnLock(BPTR l);
BPTR  CreateDir(CONST_STRPTR name);
LONG  DeleteFile(CONST_STRPTR name);
LONG  Rename(CONST_STRPTR a, CONST_STRPTR b);
struct Task *FindTask(CONST_STRPTR name);
/* the tests that need these bring their own */
void  AddTail(struct List *list, struct Node *node);
void  Remove(struct Node *node);
struct Node *RemHead(struct List *list);
ULONG SetSignal(ULONG newsig, ULONG mask);
void  ColdReboot(void);
void  Forbid(void);
void  Permit(void);
APTR  AllocMem(ULONG size, ULONG flags);
void  FreeMem(APTR p, ULONG size);
APTR  AllocVec(ULONG size, ULONG flags);
void  FreeVec(APTR p);

#endif
