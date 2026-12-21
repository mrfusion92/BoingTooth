/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex names, character sets and dates (P8 section 9): UTF-16 <-> Latin-1,
 * sanitising of incoming names, shortening, MIME types, ISO 8601 / 4-byte
 * time <-> DateStamp, size texts and a few small string helpers.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/datetime.h>
#include <utility/date.h>
#include <libraries/locale.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>

#include "obex.h"
#include "libc_min.h"

/* proto/locale.h declares LocaleBase as struct LocaleBase *; ours is a plain
   struct Library * (optional library, obex.h). Only the inline stubs are
   wanted from that header, so its declaration gets a name nobody uses. */
#define LocaleBase obx_locale_base_unused
#include <proto/locale.h>
#undef LocaleBase

#define SECS_PER_DAY    86400UL
#define UNIX_TO_AMIGA   252460800UL     /* 1970-01-01 to 1978-01-01 in seconds */

/* ---------------------------------------------------------------------- */
/* Small string helpers                                                     */
/* ---------------------------------------------------------------------- */

/* Case folding for ASCII and the Latin-1 letters. */
static UBYTE fold(UBYTE c)
{
    if (c >= 'A' && c <= 'Z')
        return (UBYTE)(c + 32);
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7)
        return (UBYTE)(c + 32);
    return c;
}

LONG obx_stricmp(const char *a, const char *b)
{
    for (;;) {
        UBYTE ca = fold((UBYTE)*a), cb = fold((UBYTE)*b);

        if (ca != cb)
            return (LONG)ca - (LONG)cb;
        if (ca == 0)
            return 0;
        a++;
        b++;
    }
}

BOOL obx_stricmp_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (fold((UBYTE)*s) != fold((UBYTE)*prefix))
            return FALSE;
        s++;
        prefix++;
    }
    return TRUE;
}

const char *obx_file_part(const char *path)
{
    const char *p = path, *r = path;

    for (; *p; p++)
        if (*p == '/' || *p == ':')
            r = p + 1;
    return r;
}

/* ---------------------------------------------------------------------- */
/* UTF-16 <-> Latin-1 (P8 9.1)                                              */
/* ---------------------------------------------------------------------- */

UWORD obx_utf16_to_latin1(const UBYTE *be, UWORD bytes, char *out, UWORD size)
{
    UWORD n = 0, i = 0;

    if (size == 0)
        return 0;
    while ((UWORD)(i + 1) < bytes && n + 1 < size) {
        UWORD cu = (UWORD)((be[i] << 8) | be[i + 1]);

        i = (UWORD)(i + 2);
        if (cu == 0)
            break;
        if (cu >= 0xD800 && cu <= 0xDBFF && (UWORD)(i + 1) < bytes) {
            UWORD lo = (UWORD)((be[i] << 8) | be[i + 1]);

            if (lo >= 0xDC00 && lo <= 0xDFFF)
                i = (UWORD)(i + 2);             /* the pair is one character */
        }
        out[n++] = cu <= 0xFF ? (char)cu : '_';
    }
    out[n] = 0;
    return n;
}

UWORD obx_latin1_to_utf16(const char *in, UBYTE *out, UWORD size)
{
    UWORD n = 0;

    if (size < 2)
        return 0;
    while (*in && (UWORD)(n + 4) <= size) {
        out[n] = 0;
        out[n + 1] = (UBYTE)*in++;
        n = (UWORD)(n + 2);
    }
    out[n] = 0;
    out[n + 1] = 0;
    return (UWORD)(n + 2);
}

/* ---------------------------------------------------------------------- */
/* Names (P8 9.2)                                                           */
/* ---------------------------------------------------------------------- */

void obx_name_shorten(char *name, ULONG max, ULONG ext_max)
{
    ULONG len = strlen(name), dot, extlen, base;

    if (len <= max || max == 0)
        return;
    dot = len;
    while (dot > 0 && name[dot - 1] != '.')
        dot--;
    if (dot > 1) {
        dot--;                                  /* index of the last '.' */
        extlen = len - dot;                     /* dot included */
        if (extlen > ext_max + 1)
            extlen = ext_max + 1;
        if (extlen > max - 1)
            extlen = max - 1;
        base = max - extlen;
        memmove(name + base, name + dot, extlen);
        name[base + extlen] = 0;
    } else {
        name[max] = 0;
    }
}

void obx_name_sanitise(const char *in, char *out, ULONG size, const char *type)
{
    const char *p, *start, *end, *cut, *dot;
    ULONG n = 0, limit;

    if (size == 0)
        return;
    limit = size < OBX_NAME_MAX ? size : OBX_NAME_MAX;

    /* 1. path part: anything up to the last '/' or '\' */
    start = in;
    for (p = in; *p; p++)
        if (*p == '/' || *p == '\\')
            start = p + 1;
    /* 2. leading and trailing spaces and dots */
    while (*start == ' ' || *start == '.')
        start++;
    end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '.'))
        end--;

    /* 3. over 107 bytes: the extension (from 'dot') is copied after the first
       part of the name (up to 'cut'), as obx_name_shorten() does */
    cut = dot = end;
    if (limit > 2 && (ULONG)(end - start) > limit - 1) {
        while (dot > start && dot[-1] != '.')
            dot--;
        if (dot > start + 1) {
            ULONG extlen;

            dot--;                              /* the last '.' */
            extlen = (ULONG)(end - dot);
            if (extlen > OBX_NAME_EXT_MAX + 1)
                extlen = OBX_NAME_EXT_MAX + 1;
            if (extlen > limit - 2)
                extlen = limit - 2;
            cut = start + (limit - 1 - extlen);
        }
    }

    for (p = start; p < end && n + 1 < limit; p++) {
        UBYTE c;

        if (p == cut) {
            p = dot;
            cut = end;
        }
        c = (UBYTE)*p;
        if (c == ':' || c == '/' || c == '*' || c == '?' || c == '#' || c == '"' ||
            c < 0x20 || (c >= 0x7F && c <= 0x9F))
            c = '_';
        out[n++] = (char)c;
    }
    out[n] = 0;

    if (n == 0) {
        const char *def = OBX_DEFNAME_OTHER;

        if (type && obx_stricmp(type, "text/x-vcard") == 0)
            def = OBX_DEFNAME_VCARD;
        else if (type && obx_stricmp(type, "text/x-vcalendar") == 0)
            def = OBX_DEFNAME_VCAL;
        strncpy(out, def, limit - 1);
        out[limit - 1] = 0;
    }
}

/* ---------------------------------------------------------------------- */
/* MIME types (P8 9.4)                                                      */
/* ---------------------------------------------------------------------- */

static const struct { const char *ext; const char *mime; } mime_tab[] = {
    { "jpg",  "image/jpeg" },        { "jpeg", "image/jpeg" },
    { "png",  "image/png" },         { "gif",  "image/gif" },
    { "bmp",  "image/bmp" },         { "iff",  "image/x-ilbm" },
    { "ilbm", "image/x-ilbm" },      { "txt",  "text/plain" },
    { "doc",  "text/plain" },        { "vcf",  "text/x-vcard" },
    { "vcs",  "text/x-vcalendar" },  { "ics",  "text/x-vcalendar" },
    { "html", "text/html" },         { "htm",  "text/html" },
    { "pdf",  "application/pdf" },   { "zip",  "application/zip" },
    { "lha",  "application/x-lha" }, { "lzh",  "application/x-lha" },
    { "mp3",  "audio/mpeg" },        { "wav",  "audio/wav" },
    { "mod",  "audio/x-mod" },       { "mp4",  "video/mp4" },
    { NULL, NULL }
};

const char *obx_mime_of(const char *name)
{
    const char *base = obx_file_part(name), *dot = NULL, *p;
    int i;

    for (p = base; *p; p++)
        if (*p == '.')
            dot = p;
    if (dot) {
        for (i = 0; mime_tab[i].ext; i++)
            if (obx_stricmp(dot + 1, mime_tab[i].ext) == 0)
                return mime_tab[i].mime;
    }
    return "application/octet-stream";
}

/* ---------------------------------------------------------------------- */
/* Dates (P8 9.5)                                                           */
/* ---------------------------------------------------------------------- */

/* Minutes WEST of GMT from locale.library, 0 without it. */
static LONG gmt_west(void)
{
    struct Locale *loc;
    LONG west = 0;

    if (!LocaleBase)
        return 0;
    loc = OpenLocale(NULL);
    if (loc) {
        west = loc->loc_GMTOffset;
        CloseLocale(loc);
    }
    return west;
}

/* Amiga seconds (since 1978-01-01, local) to a DateStamp. */
static void secs_to_ds(ULONG secs, struct DateStamp *ds)
{
    ULONG rem = secs % SECS_PER_DAY;

    ds->ds_Days = (LONG)(secs / SECS_PER_DAY);
    ds->ds_Minute = (LONG)(rem / 60);
    ds->ds_Tick = (LONG)((rem % 60) * TICKS_PER_SECOND);
}

/* UTC Amiga seconds to local DateStamp. FALSE when before 1978. */
static BOOL utc_secs_to_ds(ULONG secs, struct DateStamp *ds)
{
    LONG west = gmt_west();

    if (west > 0 && secs < (ULONG)west * 60UL)
        return FALSE;
    secs = (ULONG)((LONG)secs - west * 60);
    secs_to_ds(secs, ds);
    return TRUE;
}

static BOOL digits(const char *s, int n, ULONG *v)
{
    ULONG r = 0;
    int i;

    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return FALSE;
        r = r * 10 + (ULONG)(s[i] - '0');
    }
    *v = r;
    return TRUE;
}

BOOL obx_iso_to_ds(const char *iso, struct DateStamp *ds)
{
    struct ClockData cd;
    ULONG y, mo, d, h, mi, s, secs;
    BOOL utc;

    if (!digits(iso, 4, &y) || !digits(iso + 4, 2, &mo) || !digits(iso + 6, 2, &d) ||
        iso[8] != 'T' || !digits(iso + 9, 2, &h) || !digits(iso + 11, 2, &mi) ||
        !digits(iso + 13, 2, &s))
        return FALSE;
    utc = iso[15] == 'Z' || iso[15] == 'z';
    if (y < 1978 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59)
        return FALSE;

    cd.year = (UWORD)y;
    cd.month = (UWORD)mo;
    cd.mday = (UWORD)d;
    cd.hour = (UWORD)h;
    cd.min = (UWORD)mi;
    cd.sec = (UWORD)s;
    cd.wday = 0;
    secs = Date2Amiga(&cd);
    if (secs == 0 && !(y == 1978 && mo == 1 && d == 1 && h == 0 && mi == 0 && s == 0))
        return FALSE;
    if (utc)
        return utc_secs_to_ds(secs, ds);
    secs_to_ds(secs, ds);
    return TRUE;
}

BOOL obx_unix_to_ds(ULONG secs, struct DateStamp *ds)
{
    if (secs < UNIX_TO_AMIGA)
        return FALSE;
    return utc_secs_to_ds(secs - UNIX_TO_AMIGA, ds);
}

static void put_dec(char *p, ULONG v, int n)
{
    while (n-- > 0) {
        p[n] = (char)('0' + v % 10);
        v /= 10;
    }
}

void obx_ds_to_iso(const struct DateStamp *ds, char out[16])
{
    struct ClockData cd;
    ULONG secs = (ULONG)ds->ds_Days * SECS_PER_DAY + (ULONG)ds->ds_Minute * 60UL +
                 (ULONG)(ds->ds_Tick / TICKS_PER_SECOND);

    Amiga2Date(secs, &cd);
    put_dec(out, cd.year, 4);
    put_dec(out + 4, cd.month, 2);
    put_dec(out + 6, cd.mday, 2);
    out[8] = 'T';
    put_dec(out + 9, cd.hour, 2);
    put_dec(out + 11, cd.min, 2);
    put_dec(out + 13, cd.sec, 2);
    out[15] = 0;
}

/* ---------------------------------------------------------------------- */
/* Size text                                                                */
/* ---------------------------------------------------------------------- */

void obx_size_text(ULONG bytes, BOOL known, char *out, ULONG size)
{
    ULONG unit, whole, tenths;
    const char *u;

    if (size == 0)
        return;
    if (!known) {
        strncpy(out, "unknown size", size - 1);
        out[size - 1] = 0;
        return;
    }
    if (bytes < 1024UL) {
        snprintf(out, size, "%lu %s", (unsigned long)bytes, bytes == 1 ? "byte" : "bytes");
        return;
    }
    if (bytes < 1048576UL) {
        snprintf(out, size, "%lu KB", (unsigned long)((bytes + 512UL) / 1024UL));
        return;
    }
    if (bytes < 1073741824UL) {
        unit = 1048576UL;
        u = "MB";
    } else {
        unit = 1073741824UL;
        u = "GB";
    }
    whole = bytes / unit;
    tenths = ((bytes % unit) / 1024UL * 10UL + unit / 2048UL) / (unit / 1024UL);
    if (tenths >= 10) {
        whole++;
        tenths = 0;
    }
    snprintf(out, size, "%lu.%lu %s", (unsigned long)whole, (unsigned long)tenths, u);
}
