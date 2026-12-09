/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * btserial.device: unit table (ENV:BoingTooth/btserial.config) and the
 * resolution of PAIRED=n against the paired-device list of boingtooth.device.
 * One line per unit, parsed with ReadArgs on a CSource. Unit process only.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#include "btserial.h"

#define CONF_FILE_MAX   32768UL
#define PAIRED_MAX      32

#define CONF_TEMPLATE   "UNIT/A/N,ADDRESS/K,PAIRED/K/N,LISTEN/S,CHANNEL/K/N,UUID/K,TIMEOUT/K/N," \
                        "RECONNECT/K/N,RXBUF/K/N,LINKBUF/K/N,CD/K"

enum { A_UNIT, A_ADDRESS, A_PAIRED, A_LISTEN, A_CHANNEL, A_UUID, A_TIMEOUT, A_RECONNECT, A_RXBUF,
       A_LINKBUF, A_CD, A_COUNT };

static char ser_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static BOOL ser_ci_eq(const char *a, const char *b)
{
    while (*a != 0 && *b != 0) {
        if (ser_upper(*a) != ser_upper(*b))
            return FALSE;
        a++;
        b++;
    }
    return *a == *b;
}

static BOOL ser_hex(char c, UBYTE *v)
{
    if (c >= '0' && c <= '9')
        *v = (UBYTE)(c - '0');
    else if (c >= 'a' && c <= 'f')
        *v = (UBYTE)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F')
        *v = (UBYTE)(c - 'A' + 10);
    else
        return FALSE;
    return TRUE;
}

BOOL ser_conf_parse_addr(CONST_STRPTR s, UBYTE addr[6])
{
    UBYTE tmp[6];
    int i;

    if (s == NULL)
        return FALSE;

    for (i = 0; i < 6; i++) {
        UBYTE hi, lo;

        if (!ser_hex(s[0], &hi) || !ser_hex(s[1], &lo))
            return FALSE;
        tmp[i] = (UBYTE)((hi << 4) | lo);
        s += 2;
        if (i < 5) {
            if (*s != ':')
                return FALSE;
            s++;
        }
    }
    if (*s != 0)
        return FALSE;

    memcpy(addr, tmp, 6);
    return TRUE;
}

BOOL ser_conf_parse_uuid(CONST_STRPTR s, struct SerUnitConf *conf)
{
    UBYTE digits[32];
    UBYTE v;
    int n = 0, i;

    if (s == NULL)
        return FALSE;

    for (; *s != 0; s++) {
        if (*s == '-')
            continue;
        if (n >= 32 || !ser_hex(*s, &v))
            return FALSE;
        digits[n++] = v;
    }

    if (n == 4) {
        conf->uuid16 = (UWORD)((digits[0] << 12) | (digits[1] << 8) | (digits[2] << 4) | digits[3]);
        conf->use_uuid128 = 0;
        return conf->uuid16 != 0;
    }
    if (n == 32) {
        for (i = 0; i < 16; i++)
            conf->uuid128[i] = (UBYTE)((digits[2 * i] << 4) | digits[2 * i + 1]);
        conf->use_uuid128 = 1;
        return TRUE;
    }
    return FALSE;
}

static void ser_conf_clear(struct SerUnitConf *conf)
{
    memset(conf, 0, sizeof(*conf));
    conf->uuid16 = 0x1101;
    conf->cd_mode = SER_CD_LINK;
    conf->timeout_s = SER_DEFAULT_TIMEOUT_S;
    conf->rxbuf = SER_RBUF_DEFAULT;
    conf->linkbuf = SER_LINKBUF_DEFAULT;
}

/* Unit 0 listens for anyone, units 1..7 connect to the n-th paired device. */
static BOOL ser_conf_defaults(struct SerUnitConf *conf, ULONG unit)
{
    ser_conf_clear(conf);

    if (unit == 0) {
        conf->listen = 1;
        conf->any_addr = 1;
        return TRUE;
    }
    if (unit <= 7) {
        conf->paired_index = (UWORD)unit;
        return TRUE;
    }
    return FALSE;
}

static ULONG ser_clamp(ULONG v, ULONG lo, ULONG hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static BOOL ser_conf_fill(struct SerUnitConf *conf, const LONG *args)
{
    ser_conf_clear(conf);

    if (args[A_ADDRESS] != 0) {
        CONST_STRPTR a = (CONST_STRPTR)args[A_ADDRESS];

        if (ser_ci_eq((const char *)a, "ANY"))
            conf->any_addr = 1;
        else if (ser_conf_parse_addr(a, conf->addr))
            conf->has_addr = 1;
        else
            return FALSE;
    }
    if (args[A_PAIRED] != 0) {
        LONG n = *(const LONG *)args[A_PAIRED];

        if (n < 1 || n > 255)
            return FALSE;
        conf->paired_index = (UWORD)n;
    }
    conf->listen = (args[A_LISTEN] != 0) ? 1 : 0;

    if (conf->any_addr && !conf->listen)
        return FALSE;
    if (conf->has_addr)
        conf->paired_index = 0;             /* an address wins */
    if (!conf->has_addr && conf->paired_index == 0 && !conf->any_addr) {
        if (!conf->listen)
            return FALSE;
        conf->any_addr = 1;
    }
    if (conf->any_addr)
        conf->paired_index = 0;

    if (args[A_CHANNEL] != 0) {
        LONG n = *(const LONG *)args[A_CHANNEL];

        if (n < 0 || n > 30)
            return FALSE;
        conf->channel = (UBYTE)n;
    }
    if (args[A_UUID] != 0 && !ser_conf_parse_uuid((CONST_STRPTR)args[A_UUID], conf))
        return FALSE;
    if (args[A_TIMEOUT] != 0) {
        LONG n = *(const LONG *)args[A_TIMEOUT];

        if (n < 1 || n > 3600)
            return FALSE;
        conf->timeout_s = (ULONG)n;
    }
    if (args[A_RECONNECT] != 0) {
        LONG n = *(const LONG *)args[A_RECONNECT];

        if (n < 0 || n > 86400)
            return FALSE;
        conf->reconnect_s = (ULONG)n;
    }
    if (args[A_RXBUF] != 0)
        conf->rxbuf = ser_clamp((ULONG)*(const LONG *)args[A_RXBUF], SER_RBUF_MIN, SER_RBUF_MAX);
    if (args[A_LINKBUF] != 0)
        conf->linkbuf = ser_clamp((ULONG)*(const LONG *)args[A_LINKBUF], 2048, 65536);
    if (args[A_CD] != 0) {
        CONST_STRPTR c = (CONST_STRPTR)args[A_CD];

        if (ser_ci_eq((const char *)c, "LINK"))
            conf->cd_mode = SER_CD_LINK;
        else if (ser_ci_eq((const char *)c, "DV"))
            conf->cd_mode = SER_CD_DV;
        else
            return FALSE;
    }
    return TRUE;
}

/* Value of the first token when it is a unit number (optionally "UNIT=n"). */
static BOOL ser_line_unit(const char *s, ULONG *unit)
{
    ULONG v = 0;
    int digits = 0;

    while (*s == ' ' || *s == '\t')
        s++;
    if (ser_upper(s[0]) == 'U' && ser_upper(s[1]) == 'N' && ser_upper(s[2]) == 'I' &&
        ser_upper(s[3]) == 'T' && s[4] == '=')
        s += 5;
    while (*s >= '0' && *s <= '9' && digits < 6) {
        v = v * 10 + (ULONG)(*s - '0');
        s++;
        digits++;
    }
    if (digits == 0 || (*s != 0 && *s != ' ' && *s != '\t'))
        return FALSE;

    *unit = v;
    return TRUE;
}

/* Parses one line; *found tells whether it was the line of this unit. */
static BOOL ser_conf_line(struct SerUnitConf *conf, ULONG unit, char *line, ULONG len, BOOL *found)
{
    struct RDArgs *rda;
    LONG args[A_COUNT];
    ULONG lu;
    BOOL ok;

    *found = FALSE;
    if (!ser_line_unit(line, &lu) || lu != unit)
        return TRUE;

    *found = TRUE;
    line[len] = '\n';                       /* the buffer has room for it */

    rda = (struct RDArgs *)AllocDosObject(DOS_RDARGS, NULL);
    if (rda == NULL)
        return FALSE;

    memset(args, 0, sizeof(args));
    rda->RDA_Source.CS_Buffer = (UBYTE *)line;
    rda->RDA_Source.CS_Length = (LONG)len + 1;
    rda->RDA_Source.CS_CurChr = 0;
    rda->RDA_Flags |= RDAF_NOPROMPT;

    ok = FALSE;
    if (ReadArgs(CONF_TEMPLATE, args, rda) != NULL) {
        ok = (*(const LONG *)args[A_UNIT] == (LONG)unit) && ser_conf_fill(conf, args);
        FreeArgs(rda);
    }
    FreeDosObject(DOS_RDARGS, rda);
    return ok;
}

BOOL ser_conf_load(struct SerUnitConf *conf, ULONG unit)
{
    BPTR fh;
    UBYTE *buf;
    LONG size;
    char *p, *end;

    fh = Open((STRPTR)SER_CONF_FILE, MODE_OLDFILE);
    if (fh == 0)
        return ser_conf_defaults(conf, unit);

    Seek(fh, 0, OFFSET_END);
    size = Seek(fh, 0, OFFSET_BEGINNING);
    if (size <= 0) {
        Close(fh);
        return ser_conf_defaults(conf, unit);
    }
    if ((ULONG)size > CONF_FILE_MAX)
        size = (LONG)CONF_FILE_MAX;

    buf = (UBYTE *)AllocMem((ULONG)size + 2, MEMF_PUBLIC | MEMF_CLEAR);
    if (buf == NULL) {
        Close(fh);
        return FALSE;
    }
    size = Read(fh, buf, size);
    Close(fh);
    if (size < 0)
        size = 0;

    p = (char *)buf;
    end = (char *)buf + size;
    while (p < end) {
        char *line = p, *q;
        BOOL found, ok;

        while (p < end && *p != '\n' && *p != '\r')
            p++;
        if (p < end)
            *p++ = 0;                       /* the byte after the text is free for ser_conf_line */
        else
            *p = 0;

        for (q = line; *q != 0; q++) {
            if (*q == ';' || *q == '#') {
                *q = 0;
                break;
            }
        }

        {
            ULONG len = (ULONG)strlen(line);

            /* ser_conf_line() appends a newline after the text: make sure the
               next byte is writable (it is: it was a separator or the extra
               byte allocated at the end). */
            ok = ser_conf_line(conf, unit, line, len, &found);
        }
        if (found) {
            FreeMem(buf, (ULONG)size + 2);
            return ok;
        }
    }

    FreeMem(buf, (ULONG)size + 2);
    return ser_conf_defaults(conf, unit);
}

BOOL ser_conf_resolve_paired(struct SerUnit *u)
{
    struct BTDeviceInfo *list;
    struct IOBTReq *io = u->ctl_req;
    ULONG bytes = PAIRED_MAX * sizeof(struct BTDeviceInfo);
    ULONG i, count, nth = 0;
    BOOL ok = FALSE;

    if (u->conf.has_addr || u->conf.paired_index == 0)
        return u->conf.has_addr || u->conf.any_addr;

    list = (struct BTDeviceInfo *)AllocMem(bytes, MEMF_PUBLIC | MEMF_CLEAR);
    if (list == NULL)
        return FALSE;

    io->iobt_Req.io_Command = BTCMD_LISTPAIRED;
    io->iobt_Req.io_Flags = 0;
    io->iobt_Req.io_Data = list;
    io->iobt_Req.io_Length = bytes;
    io->iobt_Req.io_Actual = 0;
    io->iobt_Arg1 = BTLISTF_PAIRED;
    io->iobt_Arg2 = 0;

    if (DoIO(&io->iobt_Req) == 0) {
        count = io->iobt_Req.io_Actual / sizeof(struct BTDeviceInfo);
        for (i = 0; i < count; i++) {
            if (list[i].bd_AddrType != BTADDR_CLASSIC)
                continue;
            if (++nth == u->conf.paired_index) {
                memcpy(u->conf.addr, list[i].bd_Addr, 6);
                u->conf.has_addr = 1;
                ok = TRUE;
                break;
            }
        }
    }

    FreeMem(list, bytes);
    return ok;
}
