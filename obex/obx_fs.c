/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * C:BTObex file system side of a received object (P8 sections 9.3 and 16):
 * the inbox, BTObex_NNNN.part files, unique names (_2 .. _99), the rename with
 * the 30-character fallback, the free-space check and the discard.
 *
 * x->fbuf is allocated here on obx_fs_create() when the caller has not done
 * it, and freed by obx_fs_finish()/obx_fs_discard() (set to NULL). x->done is
 * the caller's counter: obx_fs_write() does not change it.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "obex.h"
#include "libc_min.h"

#define PART_TRIES  512

/* ---------------------------------------------------------------------- */
/* Helpers                                                                  */
/* ---------------------------------------------------------------------- */

const char *obx_fs_inbox(void)
{
    return obx_g.inbox_override[0] ? obx_g.inbox_override : obx_g.prefs.inbox;
}

void obx_fs_join(const char *dir, const char *name, char *out, ULONG size)
{
    if (size == 0)
        return;
    strncpy(out, dir, size - 1);
    out[size - 1] = 0;
    if (out[0])
        AddPart((STRPTR)out, (CONST_STRPTR)name, size);
    else {
        strncpy(out, name, size - 1);
        out[size - 1] = 0;
    }
}

UBYTE obx_fs_ioerr_resp(LONG ioerr)
{
    if (ioerr == ERROR_DISK_FULL)
        return OBEX_RESP_ENTITY_TOO_LARGE;
    return OBX_RESP_INTERNAL_ERROR;
}

/* TRUE when an object of that name exists in dir. */
static BOOL name_exists(const char *dir, const char *name)
{
    char path[OBX_PATH_MAX + OBX_NAME_MAX];
    BPTR l;

    obx_fs_join(dir, name, path, sizeof(path));
    l = Lock((CONST_STRPTR)path, ACCESS_READ);
    if (l) {
        UnLock(l);
        return TRUE;
    }
    return FALSE;
}

/* Position of the extension's dot in name (not a leading dot), or len. */
static ULONG ext_pos(const char *name, ULONG len)
{
    ULONG i = len;

    while (i > 0 && name[i - 1] != '.')
        i--;
    if (i > 1)
        return i - 1;
    return len;
}

/* Picks a name that does not exist in dir: name itself, else base_2.ext ..
   base_99.ext, every candidate at most maxlen bytes (base shortened, the
   extension kept up to ext_max characters after the dot). */
static BOOL unique_lim(const char *dir, const char *name, char *out, ULONG size,
                       ULONG maxlen, ULONG ext_max)
{
    char cand[OBX_NAME_MAX];
    char work[OBX_NAME_MAX];
    ULONG len, dot, extlen, n, baselen, sl;
    char suffix[8];

    if (size == 0)
        return FALSE;
    strncpy(work, name, sizeof(work) - 1);
    work[sizeof(work) - 1] = 0;
    if (maxlen >= sizeof(work))
        maxlen = sizeof(work) - 1;
    obx_name_shorten(work, maxlen, ext_max);
    if (!name_exists(dir, work)) {
        if (strlen(work) >= size)
            return FALSE;
        strcpy(out, work);
        return TRUE;
    }
    len = strlen(work);
    dot = ext_pos(work, len);
    extlen = len - dot;
    for (n = 2; n <= OBX_UNIQUE_MAX; n++) {
        suffix[0] = '_';
        if (n >= 10) {
            suffix[1] = (char)('0' + n / 10);
            suffix[2] = (char)('0' + n % 10);
            suffix[3] = 0;
        } else {
            suffix[1] = (char)('0' + n);
            suffix[2] = 0;
        }
        sl = strlen(suffix);
        baselen = dot;
        if (baselen + sl + extlen > maxlen)
            baselen = maxlen > sl + extlen ? maxlen - sl - extlen : 1;
        memcpy(cand, work, baselen);
        memcpy(cand + baselen, suffix, sl);
        memcpy(cand + baselen + sl, work + dot, extlen);
        cand[baselen + sl + extlen] = 0;
        if (!name_exists(dir, cand)) {
            if (strlen(cand) >= size)
                return FALSE;
            strcpy(out, cand);
            return TRUE;
        }
    }
    return FALSE;
}

BOOL obx_fs_unique(const char *dir, const char *name, char *out, ULONG size)
{
    return unique_lim(dir, name, out, size, OBX_NAME_MAX - 1, OBX_NAME_EXT_MAX);
}

/* ---------------------------------------------------------------------- */
/* Inbox and free space                                                     */
/* ---------------------------------------------------------------------- */

BOOL obx_fs_check_inbox(void)
{
    const char *dir = obx_fs_inbox();
    struct FileInfoBlock *fib;
    BOOL ok = FALSE;
    BPTR l;

    obx_g.inbox_ok = 0;
    if (!dir[0])
        return FALSE;
    l = Lock((CONST_STRPTR)dir, ACCESS_READ);
    if (!l) {
        l = CreateDir((CONST_STRPTR)dir);               /* once, one level */
        if (l) {
            UnLock(l);
            obx_g.inbox_ok = 1;
            return TRUE;
        }
        return FALSE;
    }
    fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (fib) {
        if (Examine(l, fib) && fib->fib_DirEntryType > 0)
            ok = TRUE;
        FreeDosObject(DOS_FIB, fib);
    }
    UnLock(l);
    obx_g.inbox_ok = ok ? 1 : 0;
    return ok;
}

BOOL obx_fs_free_ok(const char *dir, ULONG bytes)
{
    struct InfoData *id;
    BPTR l;
    BOOL ok = TRUE;

    l = Lock((CONST_STRPTR)dir, ACCESS_READ);
    if (!l)
        return TRUE;                    /* unknown: creation reports the real error */
    id = (struct InfoData *)AllocVec(sizeof(*id), MEMF_PUBLIC | MEMF_CLEAR);
    if (id) {
        if (Info(l, id) && id->id_BytesPerBlock > 0) {
            unsigned long long free_b =
                (unsigned long long)((ULONG)id->id_NumBlocks - (ULONG)id->id_NumBlocksUsed) *
                (unsigned long long)(ULONG)id->id_BytesPerBlock;

            if ((ULONG)id->id_NumBlocks < (ULONG)id->id_NumBlocksUsed)
                free_b = 0;
            if (free_b < (unsigned long long)OBX_FREE_RESERVE ||
                free_b - OBX_FREE_RESERVE < (unsigned long long)bytes)
                ok = FALSE;
        }
        FreeVec(id);
    }
    UnLock(l);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* The .part file                                                           */
/* ---------------------------------------------------------------------- */

static void fbuf_free(struct ObxXfer *x)
{
    if (x->fbuf) {
        FreeVec(x->fbuf);
        x->fbuf = NULL;
    }
    x->fbuf_len = 0;
}

UBYTE obx_fs_create(struct ObxXfer *x, const char *dir, const char *name)
{
    char fname[OBX_NAME_MAX];
    char pname[24];
    ULONG tries;
    LONG err;

    x->fh = 0;
    x->part[0] = 0;
    x->failed = 0;
    x->fbuf_len = 0;
    strncpy(x->dir, dir, sizeof(x->dir) - 1);
    x->dir[sizeof(x->dir) - 1] = 0;

    /* final name, chosen now */
    if (!obx_fs_unique(dir, name, fname, sizeof(fname)))
        return OBX_RESP_INTERNAL_ERROR;
    strncpy(x->name, fname, sizeof(x->name) - 1);
    x->name[sizeof(x->name) - 1] = 0;
    obx_fs_join(dir, fname, x->path, sizeof(x->path));

    if (!x->fbuf) {
        x->fbuf = (UBYTE *)AllocVec(OBX_FBUF_SIZE, MEMF_PUBLIC);
        if (!x->fbuf)
            return OBX_RESP_INTERNAL_ERROR;
    }

    /* temporary file: BTObex_NNNN.part, the next number if it exists */
    for (tries = 0; tries < PART_TRIES; tries++) {
        ULONG n = (ULONG)(obx_g.part_counter++) & 0xFFFF;
        static const char hex[] = "0123456789ABCDEF";

        strcpy(pname, "BTObex_");
        pname[7] = hex[(n >> 12) & 15];
        pname[8] = hex[(n >> 8) & 15];
        pname[9] = hex[(n >> 4) & 15];
        pname[10] = hex[n & 15];
        strcpy(pname + 11, ".part");
        if (name_exists(dir, pname))
            continue;
        obx_fs_join(dir, pname, x->part, sizeof(x->part));
        x->fh = Open((CONST_STRPTR)x->part, MODE_NEWFILE);
        if (x->fh)
            return OBEX_RESP_SUCCESS;
        err = IoErr();
        x->part[0] = 0;
        fbuf_free(x);
        return obx_fs_ioerr_resp(err);
    }
    fbuf_free(x);
    return OBX_RESP_INTERNAL_ERROR;
}

static UBYTE flush(struct ObxXfer *x)
{
    if (x->fbuf_len) {
        LONG want = (LONG)x->fbuf_len;

        x->fbuf_len = 0;
        if (Write(x->fh, x->fbuf, want) != want) {
            x->failed = 1;
            x->fail_code = obx_fs_ioerr_resp(IoErr());
            return x->fail_code;
        }
    }
    return OBEX_RESP_SUCCESS;
}

UBYTE obx_fs_write(struct ObxXfer *x, const UBYTE *data, ULONG len)
{
    if (x->failed)
        return x->fail_code;
    if (!x->fh || !x->fbuf)
        return OBX_RESP_INTERNAL_ERROR;
    while (len) {
        ULONG room, n;

        if (x->fbuf_len == 0 && len >= OBX_FBUF_SIZE) {
            /* a whole piece or more: straight to the file */
            if (Write(x->fh, (APTR)data, (LONG)len) != (LONG)len) {
                x->failed = 1;
                x->fail_code = obx_fs_ioerr_resp(IoErr());
                return x->fail_code;
            }
            return OBEX_RESP_SUCCESS;
        }
        room = OBX_FBUF_SIZE - x->fbuf_len;
        n = len < room ? len : room;
        memcpy(x->fbuf + x->fbuf_len, data, n);
        x->fbuf_len = (UWORD)(x->fbuf_len + n);
        data += n;
        len -= n;
        if (x->fbuf_len >= OBX_FBUF_SIZE) {
            UBYTE r = flush(x);

            if (r != OBEX_RESP_SUCCESS)
                return r;
        }
    }
    return OBEX_RESP_SUCCESS;
}

void obx_fs_discard(struct ObxXfer *x)
{
    if (x->fh) {
        Close(x->fh);
        x->fh = 0;
    }
    if (x->part[0]) {
        DeleteFile((CONST_STRPTR)x->part);
        x->part[0] = 0;
    }
    fbuf_free(x);
}

UBYTE obx_fs_finish(struct ObxXfer *x)
{
    char fname[OBX_NAME_MAX];
    UBYTE r;
    LONG err;
    int attempt;
    BOOL shortened = FALSE;

    if (!x->fh)
        return x->failed ? x->fail_code : OBX_RESP_INTERNAL_ERROR;
    r = flush(x);
    if (!Close(x->fh) && r == OBEX_RESP_SUCCESS) {
        x->failed = 1;
        x->fail_code = obx_fs_ioerr_resp(IoErr());
        r = x->fail_code;
    }
    x->fh = 0;
    if (r != OBEX_RESP_SUCCESS) {
        obx_fs_discard(x);
        return r;
    }
    if (x->has_date)
        SetFileDate((CONST_STRPTR)x->part, &x->date);

    strncpy(fname, x->name, sizeof(fname) - 1);
    fname[sizeof(fname) - 1] = 0;
    for (attempt = 0; attempt < OBX_UNIQUE_MAX + 4; attempt++) {
        if (Rename((CONST_STRPTR)x->part, (CONST_STRPTR)x->path)) {
            strncpy(x->name, fname, sizeof(x->name) - 1);
            x->name[sizeof(x->name) - 1] = 0;
            x->part[0] = 0;
            fbuf_free(x);
            return OBEX_RESP_SUCCESS;
        }
        err = IoErr();
        if (err == ERROR_INVALID_COMPONENT_NAME && !shortened) {
            /* OFS/FFS: at most 30 characters, extension kept (4 after the dot) */
            obx_name_shorten(fname, OBX_SHORT_NAME_MAX, OBX_SHORT_EXT_MAX);
            shortened = TRUE;
        } else if (err != ERROR_OBJECT_EXISTS && err != ERROR_INVALID_COMPONENT_NAME) {
            break;
        }
        if (!unique_lim(x->dir, fname, fname, sizeof(fname),
                        shortened ? OBX_SHORT_NAME_MAX : OBX_NAME_MAX - 1,
                        shortened ? OBX_SHORT_EXT_MAX : OBX_NAME_EXT_MAX)) {
            err = ERROR_OBJECT_EXISTS;
            break;
        }
        obx_fs_join(x->dir, fname, x->path, sizeof(x->path));
    }
    r = obx_fs_ioerr_resp(err);
    x->failed = 1;
    x->fail_code = r;
    obx_fs_discard(x);
    return r;
}
