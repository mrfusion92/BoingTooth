/* Host implementations of the few AmigaOS calls the tested sources make:
   files are plain stdio files, Forbid/Permit do nothing, AllocVec is malloc. */
#include "amiga_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

struct ExecBase *SysBase;
struct DosLibrary *DOSBase;
struct Library *UtilityBase;
struct Device *TimerBase;

/* "ENVARC:BoingTooth/x" -> "<host_root>/ENVARC/BoingTooth/x"; names without a
   volume prefix are host paths as they are. */
const char *host_root = ".";

static const char *hp(const char *name)
{
    static char out[8][512];
    static int k;
    const char *colon = strchr(name, ':'), *slash = strchr(name, '/');
    char *o = out[k++ & 7];

    if (!colon || (slash && slash < colon))
        return name;
    snprintf(o, 512, "%s/%.*s/%s", host_root, (int)(colon - name), name, colon + 1);
    return o;
}

#define MAXF 16
static FILE *files[MAXF];

BPTR Open(CONST_STRPTR name, LONG mode)
{
    FILE *f = fopen(hp(name), mode == MODE_NEWFILE ? "wb" : "rb");
    int i;

    if (!f)
        return 0;
    for (i = 0; i < MAXF; i++)
        if (!files[i]) {
            files[i] = f;
            return (BPTR)(i + 1);
        }
    fclose(f);
    return 0;
}

LONG Close(BPTR fh)
{
    int r = fclose(files[fh - 1]);
    files[fh - 1] = NULL;
    return r == 0;
}

LONG Read(BPTR fh, APTR buf, LONG len)
{
    return (LONG)fread(buf, 1, (size_t)len, files[fh - 1]);
}

LONG Write(BPTR fh, const void *buf, LONG len)
{
    return (LONG)fwrite(buf, 1, (size_t)len, files[fh - 1]);
}

STRPTR FGets(BPTR fh, STRPTR buf, ULONG len)
{
    return fgets(buf, (int)len, files[fh - 1]);
}

BPTR Lock(CONST_STRPTR name, LONG mode)
{
    struct stat st;
    (void)mode;
    return stat(hp(name), &st) == 0 ? 1 : 0;
}

void UnLock(BPTR l) { (void)l; }

BPTR CreateDir(CONST_STRPTR name)
{
    return mkdir(hp(name), 0777) == 0 ? 1 : 0;
}

LONG DeleteFile(CONST_STRPTR name) { return unlink(hp(name)) == 0; }
LONG Rename(CONST_STRPTR a, CONST_STRPTR b) { return rename(hp(a), hp(b)) == 0; }

struct Task *FindTask(CONST_STRPTR name)
{
    static struct Task t = { { NULL, NULL, NT_PROCESS, 0, NULL }, 0, 0 };
    (void)name;
    return &t;
}

void Forbid(void) {}
void Permit(void) {}
APTR AllocVec(ULONG size, ULONG flags) { return (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size); }
void FreeVec(APTR p) { free(p); }
APTR AllocMem(ULONG size, ULONG flags) { return (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size); }
void FreeMem(APTR p, ULONG size) { (void)size; free(p); }

/* utility.library date functions: seconds since 1978-01-01 <-> calendar date. */
static LONG days_from_civil(LONG y, LONG m, LONG d)
{
    LONG era, yoe, doy, doe;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

ULONG Date2Amiga(const struct ClockData *cd)
{
    LONG days = days_from_civil(cd->year, cd->month, cd->mday) - 2922;     /* 1978-01-01 */

    return (ULONG)days * 86400UL + cd->hour * 3600UL + cd->min * 60UL + cd->sec;
}

void Amiga2Date(ULONG secs, struct ClockData *cd)
{
    LONG z = (LONG)(secs / 86400UL) + 2922 + 719468;
    LONG era = z / 146097, doe = z - era * 146097;
    LONG yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    LONG y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    LONG mp = (5 * doy + 2) / 153;

    cd->mday = (UWORD)(doy - (153 * mp + 2) / 5 + 1);
    cd->month = (UWORD)(mp < 10 ? mp + 3 : mp - 9);
    cd->year = (UWORD)(y + (cd->month <= 2));
    cd->hour = (UWORD)(secs % 86400UL / 3600);
    cd->min = (UWORD)(secs % 3600UL / 60);
    cd->sec = (UWORD)(secs % 60);
    cd->wday = 0;
}

struct Locale *OpenLocale(CONST_STRPTR name)
{
    static struct Locale loc;
    (void)name;
    return &loc;
}

void CloseLocale(struct Locale *l) { (void)l; }
