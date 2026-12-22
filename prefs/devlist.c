/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Device list model: paired and connected records (LISTPAIRED) plus the
 * devices found by a search (events). Kept sorted: connected, paired, found,
 * then by name.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <clib/alib_protos.h>
#include <proto/utility.h>

#include "prefs.h"
#include "libc_min.h"

#define STALE 1

static struct List dl_list;
static LONG dl_n;
static BOOL dl_dirty;

void dl_init(void)
{
    NewList(&dl_list);
    dl_n = 0;
    dl_dirty = TRUE;
}

/* The listview walks the nodes from Intuition's context: the labels must be
   detached before a node is removed, added, reordered or its text changes. */
static void remove_entry(struct DLEntry *e)
{
    gui_list_detach();
    Remove(&e->de_Node);
    FreeVec(e);
    dl_n--;
    dl_dirty = TRUE;
}

void dl_free(void)
{
    struct Node *n;

    while ((n = RemHead(&dl_list)) != NULL)
        FreeVec(n);
    dl_n = 0;
}

static BOOL is_paired(const struct DLEntry *e)
{
    return (e->de_Flags & (BTDF_PAIRED | BTDF_BONDED)) != 0;
}

static BOOL is_connected(const struct DLEntry *e)
{
    return (e->de_Flags & BTDF_CONNECTED) != 0;
}

static int rank(const struct DLEntry *e)
{
    if (is_connected(e)) return 0;
    if (is_paired(e))    return 1;
    return 2;
}

static const char *shown_name(const struct DLEntry *e)
{
    return e->de_Config.dc_Alias[0] ? e->de_Config.dc_Alias : e->de_Name;
}

static int before(const struct DLEntry *a, const struct DLEntry *b)
{
    int ra = rank(a), rb = rank(b);

    if (ra != rb)
        return ra < rb;
    return Stricmp((STRPTR)shown_name(a), (STRPTR)shown_name(b)) < 0;
}

static void sort_list(void)
{
    struct List tmp;
    struct Node *n;

    NewList(&tmp);
    while ((n = RemHead(&dl_list)) != NULL) {
        struct DLEntry *e = (struct DLEntry *)n;
        struct Node *p;

        for (p = tmp.lh_Head; p->ln_Succ; p = p->ln_Succ)
            if (before(e, (struct DLEntry *)p))
                break;
        Insert(&tmp, n, p->ln_Pred->ln_Pred ? p->ln_Pred : NULL);
    }
    while ((n = RemHead(&tmp)) != NULL)
        AddTail(&dl_list, n);
}

void dl_format(struct DLEntry *e)
{
    const char *state = is_connected(e) ? "Connected" : (is_paired(e) ? "Paired" : "Found");
    static const char *const bars[] = { "   ", "|  ", "|| ", "|||" };    /* BTSIGNAL_* */
    char extra[12];
    char name[25];
    int i;

    extra[0] = 0;
    if (is_connected(e) || is_paired(e)) {
        const char *sig = bars[is_connected(e) && e->de_Signal <= BTSIGNAL_GOOD ? e->de_Signal : 0];

        if (e->de_Battery != 0xFF)
            snprintf(extra, sizeof(extra), "%s %3u%%", sig, (unsigned)e->de_Battery);
        else
            snprintf(extra, sizeof(extra), "%s", sig);
    } else if (e->de_Rssi != 127) {
        snprintf(extra, sizeof(extra), "%ddBm", (int)e->de_Rssi);
    }
    strncpy(name, shown_name(e), 24);
    name[24] = 0;
    for (i = (int)strlen(name); i < 24; i++)
        name[i] = ' ';
    name[24] = 0;
    snprintf(e->de_Line, sizeof(e->de_Line), "%c %s %-10s %-9s %s",
             is_connected(e) ? '*' : ' ', name, (const char *)btc_kind(e->de_Kind), state, extra);
}

LONG dl_count(void)
{
    return dl_n;
}

struct DLEntry *dl_get(LONG index)
{
    struct Node *n;
    LONG i = 0;

    if (index < 0 || index >= dl_n)
        return NULL;
    for (n = dl_list.lh_Head; n->ln_Succ; n = n->ln_Succ, i++)
        if (i == index)
            return (struct DLEntry *)n;
    return NULL;
}

LONG dl_find(const UBYTE addr[6])
{
    struct Node *n;
    LONG i = 0;

    for (n = dl_list.lh_Head; n->ln_Succ; n = n->ln_Succ, i++)
        if (memcmp(((struct DLEntry *)n)->de_Addr, addr, 6) == 0)
            return i;
    return -1;
}

struct List *dl_exec_list(void)
{
    return &dl_list;
}

BOOL dl_changed(void)
{
    BOOL c = dl_dirty;

    dl_dirty = FALSE;
    return c;
}

static struct DLEntry *get_or_add(const UBYTE addr[6], UBYTE type)
{
    LONG i = dl_find(addr);
    struct DLEntry *e;

    if (i >= 0)
        return dl_get(i);
    e = AllocVec(sizeof(*e), MEMF_PUBLIC | MEMF_CLEAR);
    if (!e)
        return NULL;
    memcpy(e->de_Addr, addr, 6);
    e->de_AddrType = type;
    e->de_Handle = BT_NO_HANDLE;
    e->de_Rssi = 127;
    e->de_Battery = 0xFF;
    e->de_Node.ln_Name = e->de_Line;
    AddTail(&dl_list, &e->de_Node);
    dl_n++;
    dl_dirty = TRUE;
    return e;
}

static void set_name(struct DLEntry *e, const char *name)
{
    if (name[0]) {
        strncpy(e->de_Name, name, sizeof(e->de_Name) - 1);
        e->de_Name[sizeof(e->de_Name) - 1] = 0;
    } else if (!e->de_Name[0]) {
        btc_addrstr(e->de_Addr, e->de_Name);
    }
}

void dl_clear_found(void)
{
    struct Node *n, *next;

    for (n = dl_list.lh_Head; n->ln_Succ; n = next) {
        struct DLEntry *e = (struct DLEntry *)n;

        next = n->ln_Succ;
        if (!is_paired(e) && !is_connected(e))
            remove_entry(e);
    }
}

void dl_update_from_list(const struct BTDeviceInfo *info, ULONG n)
{
    struct Node *p, *next;
    ULONG i;

    gui_list_detach();
    for (p = dl_list.lh_Head; p->ln_Succ; p = p->ln_Succ)
        p->ln_Pri = STALE;
    for (i = 0; i < n; i++) {
        struct DLEntry *e = get_or_add(info[i].bd_Addr, info[i].bd_AddrType);

        if (!e)
            break;
        e->de_Node.ln_Pri = 0;
        e->de_AddrType = info[i].bd_AddrType;
        e->de_Kind = info[i].bd_Kind;
        e->de_Class = info[i].bd_ClassOfDevice;
        e->de_Flags = info[i].bd_Flags;
        e->de_Profiles = info[i].bd_Profiles;
        e->de_Active = info[i].bd_ActiveProfiles;
        e->de_Handle = info[i].bd_Handle;
        e->de_Rssi = info[i].bd_Rssi;
        e->de_Battery = info[i].bd_Battery;
        e->de_Signal = info[i].bd_Signal;
        e->de_Config = info[i].bd_Config;
        e->de_Name[0] = 0;
        set_name(e, info[i].bd_Name);
    }
    for (p = dl_list.lh_Head; p->ln_Succ; p = next) {
        struct DLEntry *e = (struct DLEntry *)p;

        next = p->ln_Succ;
        if (p->ln_Pri != STALE)
            continue;
        if (e->de_Flags & BTDF_FOUND) {
            /* found by a search and not in the list: no longer paired */
            e->de_Flags &= (UWORD)~(BTDF_PAIRED | BTDF_BONDED | BTDF_CONNECTED);
            e->de_Handle = BT_NO_HANDLE;
            e->de_Active = 0;
        } else {
            remove_entry(e);
        }
    }
    for (p = dl_list.lh_Head; p->ln_Succ; p = p->ln_Succ) {
        p->ln_Pri = 0;
        dl_format((struct DLEntry *)p);
    }
    sort_list();
    dl_dirty = TRUE;
}

/* Everything of an entry except its list node. */
static void copy_body(struct DLEntry *dst, const struct DLEntry *src)
{
    memcpy((UBYTE *)dst + sizeof(struct Node), (const UBYTE *)src + sizeof(struct Node),
           sizeof(*dst) - sizeof(struct Node));
}

/* The change is applied to a copy first: the list (and the listview showing
   it) is touched only when the entry really differs afterwards. */
void dl_on_event(const struct BTEvent *ev)
{
    struct DLEntry w, *e;
    BOOL add;

    switch (ev->be_Type) {
    case BTEV_DEVICE_FOUND:
    case BTEV_NAME:
    case BTEV_CONNECTED:
        add = TRUE;
        break;
    case BTEV_DISCONNECTED:
    case BTEV_PROFILE_UP:
    case BTEV_PROFILE_DOWN:
    case BTEV_BATTERY:
    case BTEV_SIGNAL:
        add = FALSE;
        break;
    default:
        return;
    }
    e = dl_get(dl_find(ev->be_Addr));
    if (e) {
        copy_body(&w, e);
    } else if (add) {
        memset(&w, 0, sizeof(w));
        memcpy(w.de_Addr, ev->be_Addr, 6);
        w.de_AddrType = ev->be_AddrType;
        w.de_Handle = BT_NO_HANDLE;
        w.de_Rssi = 127;
        w.de_Battery = 0xFF;
    } else {
        return;
    }

    switch (ev->be_Type) {
    case BTEV_DEVICE_FOUND:
        w.de_Flags |= BTDF_FOUND;
        w.de_Class = ev->be_U.Found.ClassOfDevice;
        w.de_Rssi = ev->be_U.Found.Rssi;
        w.de_Profiles = ev->be_U.Found.Profiles;
        w.de_Kind = ev->be_U.Found.Kind;
        set_name(&w, ev->be_U.Found.Name);
        break;
    case BTEV_NAME:
        set_name(&w, ev->be_U.Name.Name);
        break;
    case BTEV_CONNECTED:
        w.de_Flags |= BTDF_CONNECTED;
        w.de_Handle = ev->be_Handle;
        w.de_Class = ev->be_U.Conn.ClassOfDevice;
        w.de_Kind = ev->be_U.Conn.Kind;
        w.de_Profiles |= ev->be_U.Conn.Profiles;
        set_name(&w, ev->be_U.Conn.Name);
        break;
    case BTEV_DISCONNECTED:
        w.de_Flags &= (UWORD)~BTDF_CONNECTED;
        w.de_Handle = BT_NO_HANDLE;
        w.de_Active = 0;
        w.de_Signal = BTSIGNAL_UNKNOWN;
        break;
    case BTEV_PROFILE_UP:
    case BTEV_PROFILE_DOWN:
        if (ev->be_Profile > 15)
            return;
        if (ev->be_Type == BTEV_PROFILE_UP)
            w.de_Active |= (UWORD)(1U << ev->be_Profile);
        else
            w.de_Active &= (UWORD)~(1U << ev->be_Profile);
        break;
    case BTEV_BATTERY:
        w.de_Battery = ev->be_U.Battery.Percent;
        break;
    case BTEV_SIGNAL:
        w.de_Signal = ev->be_U.Signal.Level;
        break;
    default:
        return;
    }
    dl_format(&w);
    if (e && memcmp((const UBYTE *)e + sizeof(struct Node), (const UBYTE *)&w + sizeof(struct Node),
                    sizeof(w) - sizeof(struct Node)) == 0)
        return;

    if (e) {
        gui_list_detach();
    } else {
        e = AllocVec(sizeof(*e), MEMF_PUBLIC | MEMF_CLEAR);
        if (!e)
            return;
        gui_list_detach();
        e->de_Node.ln_Name = e->de_Line;
        AddTail(&dl_list, &e->de_Node);
        dl_n++;
    }
    copy_body(e, &w);
    sort_list();
    dl_dirty = TRUE;
}
