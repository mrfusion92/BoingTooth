/* obex/obx_wb.c: the "Bluetooth" menu, its fall-back to Tools and the AppIcon
   setting. The Makefile cuts the menu and AppIcon part out of the real file;
   workbench.library is a small model here. */
#include "assert.h"
#include "amiga_host.h"

#define CONST_STRPTR            const char *
#define TAG_DONE                0UL
#define TAG_IGNORE              1UL
#define WBAPPMENUA_UseKey       0x8000A042UL
#define WBAPPMENUA_GetTitleKey  0x8000A04DUL
#define NO_ICON_POSITION        0x80000000UL
#define WBTOOL                  3

struct TagItem    { ULONG ti_Tag, ti_Data; };
struct DiskObject { LONG do_CurrentX, do_CurrentY; };
struct AppIcon    { int dummy; };
struct AppMenuItem { ULONG id, key; int used, title; };
struct ObxTimer   { int armed; };

static struct {
    struct MsgPort *appport;
    struct AppIcon *appicon;
    struct DiskObject *appdobj;
    struct AppMenuItem *menu_send, *menu_prefs;
    struct { UBYTE appicon; } prefs;
} obx_g;
static struct Library wb_lib, icon_lib;
static struct Library *WorkbenchBase = &wb_lib, *IconBase = &icon_lib;
static struct MsgPort port;

/* ---- the model ---- */
enum { TITLES, IGNORES_TAGS, NO_TITLES };      /* what this Workbench does with the title tag */
static int mode, running, start_after;         /* start_after: starts after n refused calls */
static struct AppMenuItem items[8];
static struct AppIcon the_icon;
static struct DiskObject the_dobj;
static int icons, dobjs, bad;
static ULONG *title_key;

static struct AppMenuItem *AddAppMenuItemA(ULONG id, ULONG ud, const char *text, struct MsgPort *p,
                                           struct TagItem *tags)
{
    int i, title = 0;
    ULONG key = 0;

    (void)ud; (void)text; (void)p;
    if (!running) {
        if (start_after && --start_after == 0)
            running = 1;
        return NULL;
    }
    if (tags && tags[0].ti_Tag == WBAPPMENUA_GetTitleKey) {
        if (mode == NO_TITLES)
            return NULL;
        title = mode == TITLES;
    }
    if (tags && tags[0].ti_Tag == WBAPPMENUA_UseKey) {
        key = tags[0].ti_Data;
        if (key != 77)
            bad++;
    }
    for (i = 0; i < 8; i++)
        if (!items[i].used) {
            items[i].used = 1;
            items[i].id = id;
            items[i].key = key;
            items[i].title = title;
            if (title)
                *title_key = 77;
            return &items[i];
        }
    return NULL;
}

static BOOL RemoveAppMenuItem(struct AppMenuItem *it)
{
    int i;

    if (!it->used)
        bad++;
    if (it->title)
        for (i = 0; i < 8; i++)
            if (items[i].used && items[i].key)
                bad++;                          /* title removed before its items */
    it->used = 0;
    return TRUE;
}

static struct AppIcon *AddAppIconA(ULONG id, ULONG ud, const char *t, struct MsgPort *p, int l,
                                   struct DiskObject *d, struct TagItem *tags)
{
    (void)id; (void)ud; (void)t; (void)p; (void)l; (void)d; (void)tags;
    if (!running)
        return NULL;
    icons++;
    return &the_icon;
}
static BOOL RemoveAppIcon(struct AppIcon *i) { (void)i; icons--; return TRUE; }
static struct DiskObject *GetDiskObject(STRPTR n) { (void)n; dobjs++; return &the_dobj; }
static struct DiskObject *GetDefDiskObject(LONG t) { (void)t; dobjs++; return &the_dobj; }
static void FreeDiskObject(struct DiskObject *d) { (void)d; dobjs--; }
static void obx_timer_set(struct ObxTimer *t, ULONG ms) { (void)ms; t->armed = 1; }
static void obx_timer_stop(struct ObxTimer *t) { t->armed = 0; }
void obx_wb_refresh(void);

#include "obx_wb_menu_host.c"

static int count(ULONG id, ULONG key)
{
    int i, n = 0;

    for (i = 0; i < 8; i++)
        n += items[i].used && !items[i].title && items[i].id == id && items[i].key == key;
    return n;
}

static int used(void)
{
    int i, n = 0;

    for (i = 0; i < 8; i++)
        n += items[i].used;
    return n;
}

static void setup(int version, int m, int run, int after, int icon)
{
    wb_lib.lib_Version = version;
    mode = m;
    running = run;
    start_after = after;
    title_key = &menu_key;
    obx_g.appport = &port;
    obx_g.prefs.appicon = icon;
    wb_retry_t.armed = 0;
}

static void finish(void)
{
    icon_remove();
    menu_remove();
    CHECK_EQ(used(), 0);
    CHECK_EQ(icons, 0);
    CHECK_EQ(dobjs, 0);
    CHECK_EQ(bad, 0);
}

static void expect(int in_own_menu, int icon)
{
    ULONG key = in_own_menu ? 77 : 0;

    CHECK_EQ(count(ID_APPSEND, key), 1);
    CHECK_EQ(count(ID_APPPREFS, key), 1);
    CHECK_EQ(used(), in_own_menu ? 3 : 2);
    CHECK_EQ(icons, icon);
    CHECK_EQ(wb_retry_t.armed, 0);
}

int main(void)
{
    int after;

    (void)wb_retry;                        /* only obx_wb_init() names it */

    /* own menu; a second refresh adds nothing; the AppIcon follows the setting */
    setup(47, TITLES, 1, 0, 0);
    obx_wb_refresh();
    expect(1, 0);
    obx_wb_refresh();
    expect(1, 0);
    obx_g.prefs.appicon = 1;
    obx_wb_refresh();
    expect(1, 1);
    obx_g.prefs.appicon = 0;
    obx_wb_refresh();
    expect(1, 0);
    finish();

    /* AmigaOS 3.1; a replacement that ignores the tag; one that refuses it */
    setup(40, TITLES, 1, 0, 0);
    obx_wb_refresh();
    expect(0, 0);
    finish();
    setup(45, IGNORES_TAGS, 1, 0, 1);
    obx_wb_refresh();
    expect(0, 1);
    finish();
    setup(45, NO_TITLES, 1, 0, 0);
    obx_wb_refresh();
    expect(0, 0);
    finish();

    /* before LoadWB: retried; Workbench may start between any two calls */
    for (after = 1; after <= 5; after++) {
        int tries;

        setup(47, TITLES, 0, after, 0);
        for (tries = 0; tries < 6; tries++)
            obx_wb_refresh();
        expect(1, 0);
        finish();
    }
    setup(47, TITLES, 0, 0, 0);
    obx_wb_refresh();
    CHECK_EQ(used(), 0);
    CHECK_EQ(wb_retry_t.armed, 1);
    finish();
    return t_done("wbmenu");
}
