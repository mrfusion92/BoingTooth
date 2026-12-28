/* The BCM2712 device-tree probe of src/hw/hw_dt.c on a small tree, with the
   address maps of Emu68 26.0 (soc ranges rewritten to 68k addresses) and of the
   earlier test builds (40-bit ranges and /emu68/bcm2712-mmio). The real code is
   cut out by the Makefile. */
#define __INTELLISENSE__            /* compiler.h: REGARG without 68k registers */
#include "assert.h"
#include "amiga_host.h"
struct Interrupt { struct Node is_Node; APTR is_Data; void (*is_Code)(void); };
#include "hw_private.h"
#include "common/libc_min.h"

struct HWState hw;
volatile LONG  log_level = BTLOG_DEBUG;
static int log_lines;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...)
{
    (void)level; (void)module; (void)fmt;
    log_lines++;
}

/* ---- devicetree.resource on static tables ---- */

struct Prop { const char *name; const void *val; ULONG len; };
struct Key { const char *path; struct Key *parent; struct Prop p[8]; };

#define STR(n, s)   { n, s, sizeof(s) }
#define CELLS(n, c) { n, c, sizeof(c) }

static const ULONG soc_new[] = {        /* Emu68 26.0, start_bcm2712.c */
    0x7c000000, 0, 0xf4000000, 0x02000000,
    0x7fff9000, 0, 0xf2480000, 0x00003000,
    0x00000000, 0, 0xf6000000, 0x02000000 };
static const ULONG soc_old[] = { 0x00000000, 0x10, 0x00000000, 0x80000000 };
static const ULONG win_rp1[] = { 0x1f, 0x00000000, 0xf3000000, 0x00400000 };
static const ULONG win_vc7[] = { 0x10, 0x7c000000, 0xf4000000, 0x02000000 };
static const ULONG win_axi[] = { 0x10, 0x00000000, 0xf6000000, 0x02000000 };
static const ULONG uart_reg[] = { 0x7d50c000, 0x20 }, uart_clk[] = { 96000000 }, uart_irq[] = { 0, 276, 4 };
static const ULONG gio_reg[] = { 0x7d508500, 0x40 }, gio_ph[] = { 7 }, bt_gpio[] = { 7, 29, 0 };
static const ULONG pctl_reg[] = { 0x7d504100, 0x30 }, aon_reg[] = { 0x7d510700, 0x20 }, tmr_reg[] = { 0x7c003000, 0x1000 };

static struct Key keys[] = {
    { "/", NULL, { STR("compatible", "raspberrypi,5-compute-module\0brcm,bcm2712") } },
    { "/aliases", &keys[0], { STR("bluetooth", "/soc@107c000000/serial@7d50c000/bluetooth") } },
    { "/soc@107c000000", &keys[0], { { NULL, NULL, 0 } } },
    { "/soc@107c000000/serial@7d50c000", &keys[2], { STR("compatible", "brcm,bcm7271-uart"),
      CELLS("reg", uart_reg), CELLS("clock-frequency", uart_clk), CELLS("interrupts", uart_irq),
      { "uart-has-rtscts", "", 0 } } },
    { "/soc@107c000000/serial@7d50c000/bluetooth", &keys[3], { CELLS("shutdown-gpios", bt_gpio) } },
    { "/soc@107c000000/pinctrl@7d510700", &keys[2], { STR("compatible", "brcm,bcm2712-aon-pinctrl"),
      CELLS("reg", aon_reg) } },
    { "/soc@107c000000/pinctrl@7d504100", &keys[2], { STR("compatible", "brcm,bcm2712c0-pinctrl"),
      CELLS("reg", pctl_reg) } },
    { "/soc@107c000000/gpio@7d508500", &keys[2], { STR("compatible", "brcm,bcm7445-gpio\0brcm,brcmstb-gpio"),
      CELLS("reg", gio_reg), CELLS("phandle", gio_ph) } },
    { "/soc@107c000000/timer@7c003000", &keys[2], { STR("compatible", "brcm,bcm2835-system-timer"),
      CELLS("reg", tmr_reg) } },
    { "/emu68/bcm2712-mmio", NULL, { CELLS("rp1", win_rp1), CELLS("soc-vc7", win_vc7), CELLS("soc-axi", win_axi) } },
};
#define N_KEYS (int)(sizeof(keys) / sizeof(keys[0]))
static int n_keys = N_KEYS;             /* one less: no /emu68/bcm2712-mmio */

static APTR DT_OpenKey(CONST_STRPTR name)
{
    int i;

    for (i = 0; i < n_keys; i++)
        if (strcmp(keys[i].path, name) == 0)
            return &keys[i];
    return NULL;
}
static void DT_CloseKey(APTR key) { (void)key; }
static APTR DT_GetParent(APTR key) { return ((struct Key *)key)->parent; }
static APTR DT_GetChild(APTR key, APTR prev)
{
    int i = prev != NULL ? (int)((struct Key *)prev - keys) + 1 : 0;

    for (; i < n_keys; i++)
        if (keys[i].parent == key)
            return &keys[i];
    return NULL;
}
static APTR DT_GetProperty(APTR key, APTR prev)
{
    struct Prop *p = prev != NULL ? (struct Prop *)prev + 1 : ((struct Key *)key)->p;

    return p->name != NULL ? p : NULL;
}
static APTR DT_FindProperty(APTR key, CONST_STRPTR name)
{
    struct Prop *p;

    for (p = ((struct Key *)key)->p; p->name != NULL; p++)
        if (strcmp(p->name, name) == 0)
            return p;
    return NULL;
}
static ULONG DT_GetPropLen(APTR p) { return ((struct Prop *)p)->len; }
static const void *DT_GetPropValue(APTR p) { return ((struct Prop *)p)->val; }

static APTR DeviceTreeBase;
#define DT_PATH_MAX 96
#include "hw_dt2712_host.c"
static void dt_read_bt(struct HWPlatform *p, APTR bt) { (void)p; (void)bt; }

static void probe(struct HWPlatform *p, const ULONG *ranges, ULONG len, BOOL windows)
{
    keys[2].p[0].name = ranges != NULL ? "ranges" : NULL;
    keys[2].p[0].val = ranges;
    keys[2].p[0].len = len;
    n_keys = windows ? N_KEYS : N_KEYS - 1;
    memset(p, 0, sizeof(*p));
    CHECK(hw_dt_is_bcm2712());
    CHECK_EQ(dt_probe_bcm2712(p), BT_OK);
    CHECK_EQ(p->uart_bus, 0x7d50c000);
    CHECK_EQ(p->uart_clock_dt, 96000000);
    CHECK_EQ(p->irq_number, 308);
}

static void check_mapped(const struct HWPlatform *p)
{
    CHECK_EQ(p->uart_cpu, 0xf550c000);
    CHECK_EQ(p->gio_cpu, 0xf5508500);       /* the addresses Emu68 itself uses */
    CHECK_EQ(p->pinctrl_cpu, 0xf5504100);
    CHECK_EQ(p->stimer_cpu, 0xf4003000);
    CHECK_EQ(p->power.kind, HW_PWR_GIO);
    CHECK_EQ(p->power.pin, 29);
}

int main(void)
{
    struct HWPlatform p;

    (void)dt_cells;                     /* used by the other SoCs only */
    hw.dt_base = &hw;

    probe(&p, soc_new, sizeof(soc_new), TRUE);          /* 26.0 */
    check_mapped(&p);
    CHECK_EQ(dt_bus_to_m68k(0x7fff9000, 0x1000), 0xf2480000);
    CHECK_EQ(dt_bus_to_m68k(0x00fff000, 0x1000), 0xf6fff000);
    CHECK_EQ(dt_bus_to_m68k(0x7dfffff0, 0x10), 0xf5fffff0);
    CHECK_EQ(dt_bus_to_m68k(0x7dfffff0, 0x20), 0);      /* runs over the end */
    CHECK_EQ(dt_bus_to_m68k(0x7e000000, 4), 0);

    probe(&p, soc_new, sizeof(soc_new), FALSE);         /* rewritten ranges are enough */
    check_mapped(&p);

    probe(&p, soc_old, sizeof(soc_old), TRUE);          /* earlier test builds */
    check_mapped(&p);
    CHECK_EQ(dt_bus_to_m68k(0x7fff9000, 0x1000), 0);    /* in no window */

    probe(&p, soc_old, sizeof(soc_old), FALSE);         /* ARM addresses, no windows */
    CHECK_EQ(p.uart_cpu, 0);
    CHECK_EQ(p.power.kind, HW_PWR_NONE);
    log_lines = 0;
    hw_dt_log_bcm2712();
    CHECK_EQ(log_lines, 2);

    probe(&p, NULL, 0, TRUE);                           /* no ranges */
    CHECK_EQ(p.uart_cpu, 0);

    return t_done("dt2712");
}
