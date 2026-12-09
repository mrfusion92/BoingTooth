/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "btstack_config.h"
#include "core_int.h"
#include <proto/dos.h>
#include "btstack_util.h"
#include "common/config.h"

/*
 * core_store.c: the device file.
 *
 *   ENV:BoingTooth/Devices        working copy, read first
 *   ENVARC:BoingTooth/Devices     permanent copy
 *   ENVARC:BoingTooth/Devices.bak previous permanent copy
 *
 * Text format, one record per "device" ... "end" block. Strings are quoted
 * with \" \\ and \xHH for bytes below 0x20 or from 0x7F; raw bytes are
 * accepted when reading. Unknown keys are ignored, unknown profile tokens
 * are kept (up to CORE_UNK_TOKENS per record) and written back.
 *
 * Link keys and LE bonds are not stored here; they live in BTstack's TLV
 * databases (P2). The paired state is derived from them in core_rec_reconcile().
 */

#define F_ENV      BT_ENV_DIR "/Devices"
#define F_ARC      BT_ENVARC_DIR "/Devices"
#define F_NEW      BT_ENVARC_DIR "/Devices.new"
#define F_BAK      BT_ENVARC_DIR "/Devices.bak"

#define NAME_CUT   24                   /* degrade level 1: name bytes kept */
#define QUOTE_MAX  (CORE_STORE_LINE - 16)

static UBYTE store_buf[CORE_STORE_BUF + 1];
static BOOL  store_dirty;
static BOOL  store_armed;

/* ---- writer --------------------------------------------------------------- */

struct Wr {
    UBYTE *buf;
    ULONG  size;
    ULONG  pos;
    BOOL   over;
};

static void w_ch(struct Wr *w, char c)
{
    if (w->pos < w->size)
        w->buf[w->pos++] = (UBYTE)c;
    else
        w->over = TRUE;
}

static void w_str(struct Wr *w, const char *s)
{
    while (*s)
        w_ch(w, *s++);
}

static void w_num(struct Wr *w, LONG v, UBYTE base, UBYTE digits)
{
    char tmp[12];
    UBYTE n = 0;
    ULONG u;

    if (base == 10 && v < 0) {
        w_ch(w, '-');
        u = (ULONG)(-(v + 1)) + 1;
    } else {
        u = (ULONG)v;
    }
    do {
        UBYTE d = (UBYTE)(u % base);
        tmp[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        u /= base;
    } while (u);
    while (n < digits)
        tmp[n++] = '0';
    while (n)
        w_ch(w, tmp[--n]);
}

static void w_hex(struct Wr *w, ULONG v, UBYTE digits)
{
    w_str(w, "0x");
    w_num(w, (LONG)v, 16, digits);
}

/* Quoted string of at most `limit` source bytes (0 = all); escapes are never split. */
static void w_quoted(struct Wr *w, const char *s, ULONG limit)
{
    ULONG n = 0, out = 0;

    w_ch(w, '"');
    while (*s && (limit == 0 || n < limit)) {
        UBYTE c = (UBYTE)*s;
        ULONG cost = (c == '"' || c == '\\') ? 2 : (c < 0x20 || c >= 0x7F) ? 4 : 1;

        if (out + cost > QUOTE_MAX)
            break;
        if (cost == 2) {
            w_ch(w, '\\');
            w_ch(w, (char)c);
        } else if (cost == 4) {
            w_str(w, "\\x");
            w_num(w, c, 16, 2);
        } else {
            w_ch(w, (char)c);
        }
        out += cost;
        s++;
        n++;
    }
    w_ch(w, '"');
}

static BOOL key_plain(ULONG key)
{
    UBYTE i;
    for (i = 0; i < 4; i++) {
        UBYTE c = (UBYTE)(key >> (24 - 8 * i));
        if (c <= 0x20 || c >= 0x7F)
            return FALSE;
    }
    return TRUE;
}

static ULONG name_cut(const char *s)
{
    ULONG n = strnlen(s, CORE_NAME_LEN);

    if (n <= NAME_CUT)
        return n;
    n = NAME_CUT;
    while (n > 0 && ((UBYTE)s[n] & 0xC0) == 0x80)      /* back to a UTF-8 boundary */
        n--;
    return n;
}

static void w_tokens(struct Wr *w, const char *label, const struct CoreRecord *r, ULONG mask, UBYTE which)
{
    UBYTE i;

    w_str(w, label);
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && (mask & core_profiles[i]->mask)) {
            w_ch(w, ' ');
            w_str(w, core_profiles[i]->name);
        }
    for (i = 0; i < CORE_UNK_TOKENS; i++)
        if (r->unk[i].which == which) {
            w_ch(w, ' ');
            w_str(w, r->unk[i].text);
        }
    w_ch(w, '\n');
}

static void w_record(struct Wr *w, const struct CoreRecord *r, UBYTE level)
{
    UBYTE i;

    w_str(w, "device ");
    w_str(w, bd_addr_to_str((UBYTE *)r->addr));
    w_str(w, r->addr_type == BD_ADDR_TYPE_ACL ? " classic\n" :
             r->addr_type == BD_ADDR_TYPE_LE_RANDOM ? " le-random\n" : " le-public\n");
    if (level < 2 && r->name[0]) {
        w_str(w, "name ");
        w_quoted(w, r->name, level == 0 ? 0 : name_cut(r->name));
        w_ch(w, '\n');
    }
    if (level == 0 && r->alias[0]) {
        w_str(w, "alias ");
        w_quoted(w, r->alias, 0);
        w_ch(w, '\n');
    }
    w_str(w, "transports");
    if (r->transports & CORE_TRANSPORT_CLASSIC)
        w_str(w, " classic");
    if (r->transports & CORE_TRANSPORT_LE)
        w_str(w, " le");
    w_ch(w, '\n');
    if (r->cod) {
        w_str(w, "cod ");
        w_hex(w, r->cod, 6);
        w_ch(w, '\n');
    }
    if (r->appearance) {
        w_str(w, "appearance ");
        w_hex(w, r->appearance, 4);
        w_ch(w, '\n');
    }
    w_tokens(w, "profiles", r, r->profiles, 1);
    w_tokens(w, "autoconnect", r, r->autoconnect, 2);
    w_str(w, (r->flags & CORE_RECF_TRUSTED) ? "trusted yes\n" : "trusted no\n");
    w_str(w, "seq ");
    w_num(w, (LONG)r->seq, 10, 0);
    w_ch(w, '\n');
    w_str(w, "set DCFL ");
    w_num(w, r->dc_flags, 10, 0);
    w_ch(w, '\n');
    for (i = 0; i < r->num_settings; i++) {
        if (r->settings[i].key == CORE_SET_DCFL || !key_plain(r->settings[i].key))
            continue;
        w_str(w, "set ");
        w_ch(w, (char)(r->settings[i].key >> 24));
        w_ch(w, (char)(r->settings[i].key >> 16));
        w_ch(w, (char)(r->settings[i].key >> 8));
        w_ch(w, (char)r->settings[i].key);
        w_ch(w, ' ');
        w_num(w, r->settings[i].value, 10, 0);
        w_ch(w, '\n');
    }
    w_str(w, "end\n");
}

LONG core_store_format(UBYTE *buf, ULONG size)
{
    struct Wr w;
    UWORD i;

    w.buf = buf;
    w.size = size;
    w.pos = 0;
    w.over = FALSE;
    w_str(&w, "version 1\n");
    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        const struct CoreRecord *r = &core_records[i];
        UBYTE level;
        ULONG mark = w.pos;

        if (!r->in_use || (r->flags & CORE_RECF_PENDING))
            continue;
        for (level = 0; level < 3; level++) {
            w.pos = mark;
            w.over = FALSE;
            w_record(&w, r, level);
            if (!w.over)
                break;
        }
        if (w.over)
            return -1;
    }
    return (LONG)w.pos;
}

/* ---- parser ---------------------------------------------------------------- */

static char *skip_ws(char *p)
{
    while (*p == ' ' || *p == '\t')
        p++;
    return p;
}

/* Next space-separated token: NUL-terminates it, advances *pp. NULL at the end. */
static char *next_tok(char **pp)
{
    char *p = skip_ws(*pp), *t = p;

    if (!*p)
        return NULL;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p++ = 0;
    *pp = p;
    return t;
}

static BOOL parse_num(const char *s, LONG *out)
{
    BOOL neg = FALSE;
    ULONG v = 0, base = 10;
    BOOL any = FALSE;

    if (*s == '-') {
        neg = TRUE;
        s++;
    }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    for (; *s; s++) {
        ULONG d;
        char c = *s;
        if (c >= '0' && c <= '9')
            d = (ULONG)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f')
            d = (ULONG)(c - 'a' + 10);
        else if (base == 16 && c >= 'A' && c <= 'F')
            d = (ULONG)(c - 'A' + 10);
        else
            return FALSE;
        v = v * base + d;
        any = TRUE;
    }
    if (!any)
        return FALSE;
    *out = neg ? -(LONG)v : (LONG)v;
    return TRUE;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Quoted string at p (after the keyword). Copies to dst (size incl. NUL). */
static BOOL parse_quoted(char *p, char *dst, ULONG dstsize)
{
    ULONG o = 0;

    p = skip_ws(p);
    if (*p != '"')
        return FALSE;
    p++;
    while (*p && *p != '"') {
        char c = *p++;
        if (c == '\\') {
            if (*p == '"' || *p == '\\') {
                c = *p++;
            } else if (*p == 'x' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                c = (char)(hexval(p[1]) * 16 + hexval(p[2]));
                p += 3;
            }
        }
        if (o + 1 < dstsize)
            dst[o++] = c;
    }
    dst[o] = 0;
    return TRUE;
}

static void parse_tokens(struct CoreRecord *r, char *p, UBYTE which)
{
    char *t;
    ULONG mask = 0;
    UBYTE i;

    for (i = 0; i < CORE_UNK_TOKENS; i++)
        if (r->unk[i].which == which)
            r->unk[i].which = 0;
    while ((t = next_tok(&p)) != NULL) {
        const struct CoreProfile *pr = core_prof_by_name(t);

        if (pr) {
            mask |= pr->mask;
            continue;
        }
        for (i = 0; i < CORE_UNK_TOKENS; i++)
            if (r->unk[i].which == 0) {
                r->unk[i].which = which;
                strncpy(r->unk[i].text, t, CORE_UNK_LEN - 1);
                r->unk[i].text[CORE_UNK_LEN - 1] = 0;
                break;
            }
    }
    if (which == 1)
        r->profiles = mask;
    else
        r->autoconnect = mask;
}

BOOL core_store_parse_line(char *line, struct CoreRecord **cur)
{
    char *p = skip_ws(line);
    char *kw;
    struct CoreRecord *r = *cur;

    if (*p == 0 || *p == '#' || *p == ';')
        return TRUE;
    kw = next_tok(&p);
    if (!kw)
        return TRUE;

    if (strcmp(kw, "version") == 0)
        return TRUE;

    if (strcmp(kw, "device") == 0) {
        char *as = next_tok(&p), *ts = next_tok(&p);
        bd_addr_t a;
        UBYTE bt;

        *cur = NULL;
        if (!as || !ts || !sscanf_bd_addr(as, a))
            return FALSE;
        if (strcmp(ts, "classic") == 0)
            bt = BD_ADDR_TYPE_ACL;
        else if (strcmp(ts, "le-public") == 0)
            bt = BD_ADDR_TYPE_LE_PUBLIC;
        else if (strcmp(ts, "le-random") == 0)
            bt = BD_ADDR_TYPE_LE_RANDOM;
        else
            return FALSE;
        r = core_rec_create(a, bt);
        if (!r)
            return FALSE;
        r->flags &= ~CORE_RECF_PENDING;
        r->transports = core_transport_of(bt);
        *cur = r;
        return TRUE;
    }

    if (strcmp(kw, "end") == 0) {
        *cur = NULL;
        return TRUE;
    }
    if (!r)
        return TRUE;                    /* key outside a block: ignored */

    if (strcmp(kw, "name") == 0)
        return parse_quoted(p, r->name, sizeof(r->name)) ? (r->flags |= CORE_RECF_NAME_VALID, TRUE) : FALSE;
    if (strcmp(kw, "alias") == 0)
        return parse_quoted(p, r->alias, sizeof(r->alias));
    if (strcmp(kw, "transports") == 0) {
        char *t;
        UBYTE m = 0;
        while ((t = next_tok(&p)) != NULL) {
            if (strcmp(t, "classic") == 0)
                m |= CORE_TRANSPORT_CLASSIC;
            else if (strcmp(t, "le") == 0)
                m |= CORE_TRANSPORT_LE;
        }
        if (m)
            r->transports = m;
        return TRUE;
    }
    if (strcmp(kw, "cod") == 0 || strcmp(kw, "appearance") == 0 || strcmp(kw, "seq") == 0) {
        char *v = next_tok(&p);
        LONG n;

        if (!v || !parse_num(v, &n) || n < 0)
            return FALSE;
        if (kw[0] == 'c')
            r->cod = (ULONG)n & 0xFFFFFF;
        else if (kw[0] == 'a')
            r->appearance = (UWORD)n;
        else {
            r->seq = (ULONG)n;
            if ((ULONG)n > core_state.rec_seq)
                core_state.rec_seq = (ULONG)n;
        }
        return TRUE;
    }
    if (strcmp(kw, "profiles") == 0) {
        parse_tokens(r, p, 1);
        return TRUE;
    }
    if (strcmp(kw, "autoconnect") == 0) {
        parse_tokens(r, p, 2);
        return TRUE;
    }
    if (strcmp(kw, "trusted") == 0) {
        char *v = next_tok(&p);
        if (!v)
            return FALSE;
        if (strcmp(v, "yes") == 0)
            r->flags |= CORE_RECF_TRUSTED;
        else
            r->flags &= ~CORE_RECF_TRUSTED;
        return TRUE;
    }
    if (strcmp(kw, "set") == 0) {
        char *k = next_tok(&p), *v = next_tok(&p);
        LONG n;
        ULONG key;

        if (!k || !v || strlen(k) != 4 || !parse_num(v, &n))
            return FALSE;
        key = CORE_4CC(k[0], k[1], k[2], k[3]);
        if (key == CORE_SET_DCFL) {
            r->dc_flags = (UWORD)(n & ~(BTDCF_TRUSTED | BTDCF_AUTOCONNECT));
        } else {
            struct CoreSetting *s = core_rec_setting(r, key, TRUE);
            if (!s)
                return FALSE;
            s->value = n;
        }
        return TRUE;
    }
    return TRUE;                        /* unknown key of a later release */
}

/* ---- file access ------------------------------------------------------------ */

static LONG read_file(const char *path)
{
    BPTR fh = Open((CONST_STRPTR)path, MODE_OLDFILE);
    LONG n, total = 0;

    if (!fh)
        return -1;
    while (total < CORE_STORE_BUF) {
        n = Read(fh, store_buf + total, CORE_STORE_BUF - total);
        if (n <= 0)
            break;
        total += n;
    }
    Close(fh);
    return total;
}

BTErr core_store_load(void)
{
    static const char *const paths[] = { F_ENV, F_ARC, F_BAK };
    LONG len = -1;
    UBYTE i;
    LONG pos, start;
    struct CoreRecord *cur = NULL;
    BOOL truncated;
    UWORD bad = 0;

    for (i = 0; i < 3 && len < 0; i++) {
        len = read_file(paths[i]);
        if (len >= 0)
            CORE_LOG(BTLOG_INFO, "device file: %s (%ld bytes)", paths[i], (long)len);
    }
    if (len < 0)
        return BTERR_FILE;

    memset(core_records, 0, sizeof(core_records));
    truncated = len >= CORE_STORE_BUF;
    start = 0;
    for (pos = 0; pos <= len; pos++) {
        BOOL eol = pos == len || store_buf[pos] == '\n';

        if (!eol)
            continue;
        if (pos == len && truncated)
            break;                      /* partial last line */
        if (pos - start > CORE_STORE_LINE) {
            bad++;
        } else {
            char line[CORE_STORE_LINE + 1];
            LONG n = pos - start;

            if (n > 0 && store_buf[start + n - 1] == '\r')
                n--;
            memcpy(line, store_buf + start, (size_t)n);
            line[n] = 0;
            if (!core_store_parse_line(line, &cur))
                bad++;
        }
        start = pos + 1;
    }
    if (bad)
        CORE_LOG(BTLOG_WARN, "device file: %u unusable lines ignored", (unsigned)bad);
    store_dirty = FALSE;
    return BT_OK;
}

static void ensure_dir(const char *path)
{
    BPTR l = Lock((CONST_STRPTR)path, ACCESS_READ);

    if (!l)
        l = CreateDir((CONST_STRPTR)path);
    if (l)
        UnLock(l);
}

static BOOL write_file(const char *path, const UBYTE *data, LONG len)
{
    BPTR fh = Open((CONST_STRPTR)path, MODE_NEWFILE);
    BOOL ok;

    if (!fh)
        return FALSE;
    ok = len == 0 || Write(fh, data, len) == len;
    if (!Close(fh))
        ok = FALSE;
    return ok;
}

BTErr core_store_flush(void)
{
    LONG len;

    if (store_armed) {
        core_timer_stop(&core_state.store_timer);
        store_armed = FALSE;
    }
    if (!store_dirty)
        return BT_OK;

    len = core_store_format(store_buf, CORE_STORE_BUF);
    if (len < 0) {
        CORE_LOG(BTLOG_ERROR, "device file does not fit %d bytes", CORE_STORE_BUF);
        return BTERR_FILE;
    }

    ensure_dir(BT_ENVARC_DIR);
    if (!write_file(F_NEW, store_buf, len)) {
        DeleteFile((CONST_STRPTR)F_NEW);
        CORE_LOG(BTLOG_ERROR, "cannot write %s", F_NEW);
        return BTERR_FILE;
    }
    DeleteFile((CONST_STRPTR)F_BAK);
    Rename((CONST_STRPTR)F_ARC, (CONST_STRPTR)F_BAK);       /* fails when there is no old file: fine */
    if (!Rename((CONST_STRPTR)F_NEW, (CONST_STRPTR)F_ARC)) {
        Rename((CONST_STRPTR)F_BAK, (CONST_STRPTR)F_ARC);
        CORE_LOG(BTLOG_ERROR, "cannot rename %s", F_NEW);
        return BTERR_FILE;
    }

    ensure_dir(BT_ENV_DIR);
    if (!write_file(F_ENV, store_buf, len))
        CORE_LOG(BTLOG_WARN, "cannot write %s", F_ENV);

    store_dirty = FALSE;
    return BT_OK;
}

static void store_timeout(btstack_timer_source_t *t)
{
    UNUSED(t);
    store_armed = FALSE;
    (void)core_store_flush();
}

void core_store_schedule(void)
{
    store_dirty = TRUE;
    if (!store_armed) {
        store_armed = TRUE;
        core_timer_start(&core_state.store_timer, CORE_STORE_DEBOUNCE_MS, store_timeout, NULL);
    }
}
