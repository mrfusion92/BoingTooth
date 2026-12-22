/* src/hid/hid_report.c with BTstack's real report parser and our real
   descriptor analysis (hid_desc.c). The keyboard, mouse and gamepad sides
   (inp_*, pad_*) are recorders. */
#include "assert.h"
#include "../../src/hid/hid_report.c"

/* ---- recorders ---------------------------------------------------------- */

static int  kbd_begin_n, kbd_end_n, kbd_roll_n;
static UBYTE kbd_down[256];          /* keys down after the last inp_kbd_end */
static UBYTE kbd_cur[256];           /* being collected between begin and end */
static int  mouse_n;
static UBYTE mouse_btn;
static LONG mouse_dx, mouse_dy, mouse_wheel, mouse_pan;
static int  pad_n;
static ULONG pad_buttons;
static WORD pad_axes[BTPAD_AXES];
static UBYTE pad_hat;
static int  cons_n;
static UWORD cons_last;
static BOOL cons_down;

void inp_kbd_begin(BYTE slot) { kbd_begin_n++; memset(kbd_cur, 0, sizeof(kbd_cur)); }
void inp_kbd_usage(BYTE slot, UWORD usage, BOOL down) { if (usage < 256) kbd_cur[usage] = down; }
void inp_kbd_rollover(BYTE slot) { kbd_roll_n++; memcpy(kbd_cur, kbd_down, sizeof(kbd_cur)); }
void inp_kbd_end(BYTE slot) { kbd_end_n++; memcpy(kbd_down, kbd_cur, sizeof(kbd_down)); }
void inp_kbd_close(BYTE slot) { memset(kbd_down, 0, sizeof(kbd_down)); }
void inp_consumer(BYTE slot, UWORD usage, BOOL down) { cons_n++; cons_last = usage; cons_down = down; }
void inp_mouse_report(BYTE slot, UBYTE buttons, LONG dx, LONG dy, LONG wheel, LONG pan)
{
    mouse_n++; mouse_btn = buttons; mouse_dx = dx; mouse_dy = dy; mouse_wheel = wheel; mouse_pan = pan;
}
void inp_mouse_close(BYTE slot) { mouse_btn = 0; }
void pad_update(BYTE slot, ULONG buttons, const WORD axes[BTPAD_AXES], UBYTE hat, UBYTE battery)
{
    pad_n++; pad_buttons = buttons; memcpy(pad_axes, axes, sizeof(pad_axes)); pad_hat = hat;
}
static int pad_closed;
void pad_close(BYTE slot) { pad_closed++; }
ULONG hid_quirk_map_button(const struct HidDev *d, UWORD button) { return button >= 1 && button <= 32 ? 1UL << (button - 1) : 0; }

UBYTE hid_cl_known[HID_MAX_DEVS][HIDC_DESC_MAX];
static const UBYTE *cur_desc;
static UWORD cur_len;
const UBYTE *hid_descriptor_storage_get_descriptor_data(uint16_t cid) { return cur_desc; }
uint16_t hid_descriptor_storage_get_descriptor_len(uint16_t cid) { return cur_len; }
const uint8_t *hids_host_descriptor_storage_get_descriptor_data(uint16_t cid, uint8_t s) { return cur_desc; }
uint16_t hids_host_descriptor_storage_get_descriptor_len(uint16_t cid, uint8_t s) { return cur_len; }
const uint8_t *btstack_hid_get_boot_descriptor_data(void) { return NULL; }
uint16_t btstack_hid_get_boot_descriptor_len(void) { return 0; }
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int log_level, const char *format, ...) { (void)log_level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

/* ---- descriptors ----------------------------------------------------------- */

/* Gamepad: sticks in ID 1, 8 buttons in ID 2, battery in ID 3 (same collection). */
static const UBYTE desc_pad_ids[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01,
      0x85,0x01, 0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x33, 0x09,0x34,
                 0x15,0x00, 0x26,0xFF,0x00, 0x75,0x08, 0x95,0x04, 0x81,0x02,
      0x85,0x02, 0x05,0x09, 0x19,0x01, 0x29,0x08, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
      0x85,0x03, 0x05,0x06, 0x09,0x20, 0x15,0x00, 0x26,0x64,0x00, 0x75,0x08, 0x95,0x01, 0x81,0x02,
    0xC0
};

/* Gamepad without IDs: X, Y and a two-entry array of button numbers 1..8
   (Input (Data,Array), page 9). */
static const UBYTE desc_pad_array[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01,
      0x05,0x01, 0x09,0x30, 0x09,0x31, 0x15,0x00, 0x26,0xFF,0x00, 0x75,0x08, 0x95,0x02, 0x81,0x02,
      0x05,0x09, 0x19,0x01, 0x29,0x08, 0x15,0x00, 0x25,0x08, 0x75,0x08, 0x95,0x02, 0x81,0x00,
    0xC0
};

/* Keyboard in two report IDs: 6KRO boot-style in ID 1, NKRO bitmap (usages 4..0x43) in ID 2. */
static const UBYTE desc_kbd_ids[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
      0x85,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
      0x95,0x01, 0x75,0x08, 0x81,0x01,
      0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,
    0xC0,
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
      0x85,0x02, 0x05,0x07, 0x19,0x04, 0x29,0x43, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x40, 0x81,0x02,
    0xC0
};

/* The same 6KRO keyboard without report IDs. */
static const UBYTE desc_kbd_plain[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
      0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
      0x95,0x01, 0x75,0x08, 0x81,0x01,
      0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,
    0xC0
};

/* Mouse: buttons in ID 1, motion and wheel in ID 2. */
static const UBYTE desc_mouse_ids[] = {
    0x05,0x01, 0x09,0x02, 0xA1,0x01, 0x09,0x01, 0xA1,0x00,
      0x85,0x01, 0x05,0x09, 0x19,0x01, 0x29,0x03, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x03, 0x81,0x02,
                 0x75,0x05, 0x95,0x01, 0x81,0x03,
      0x85,0x02, 0x05,0x01, 0x09,0x30, 0x09,0x31, 0x09,0x38, 0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x03, 0x81,0x06,
    0xC0, 0xC0
};

static struct HidDev dev;

static void setup(const UBYTE *desc, UWORD len, BOOL kbd, BOOL mouse, BOOL pad)
{
    memset(&dev, 0, sizeof(dev));
    cur_desc = desc;
    cur_len = len;
    dev.state = HDS_READY;
    dev.transport = HID_TR_CLASSIC;
    dev.protocol = HID_PROTOCOL_MODE_REPORT;
    dev.n_services = 1;
    dev.kbd_slot = kbd ? 0 : -1;
    dev.mouse_slot = mouse ? 0 : -1;
    dev.pad_slot = pad ? 0 : -1;
    dev.ds4_battery = 0xFF;
    CHECK_EQ(hid_desc_analyse(desc, len, &dev.caps[0]), BT_OK);
    dev.kinds = dev.caps[0].kinds;
    kbd_begin_n = kbd_end_n = kbd_roll_n = mouse_n = pad_n = cons_n = 0;
    memset(kbd_down, 0, sizeof(kbd_down));
    mouse_btn = 0;
    pad_buttons = 0;
    memset(pad_axes, 0, sizeof(pad_axes));
}

#define SETUP(d, k, m, p) setup(d, sizeof(d), k, m, p)
#define REPORT(...) \
    do { static const UBYTE r_[] = { __VA_ARGS__ }; hid_report_input(&dev, 0, r_, sizeof(r_)); } while (0)

/* ---- tests ---------------------------------------------------------------- */

static void test_pad_ids(void)
{
    int n;

    SETUP(desc_pad_ids, FALSE, FALSE, TRUE);
    CHECK(dev.kinds & HIDK_PAD);

    /* buttons in ID 2: button 1 and 3 down */
    REPORT(2, 0x05);
    CHECK_EQ(pad_n, 1);
    CHECK_EQ(pad_buttons, 0x05);

    /* sticks in ID 1: buttons from ID 2 stay, X at the top, Y at the bottom */
    REPORT(1, 0xFF, 0x00, 0x80, 0x80);
    CHECK_EQ(pad_n, 2);
    CHECK_EQ(pad_buttons, 0x05);
    CHECK(pad_axes[BTPAD_AX_LX] > 32000);
    CHECK(pad_axes[BTPAD_AX_LY] < -32000);

    /* a battery report in the pad collection changes nothing and does not
       reach the pad side at all */
    n = pad_n;
    REPORT(3, 77);
    CHECK_EQ(pad_n, n);
    CHECK_EQ(pad_buttons, 0x05);
    REPORT(1, 0xFF, 0x00, 0x80, 0x80);
    CHECK_EQ(pad_buttons, 0x05);

    /* release in ID 2 keeps the axes */
    REPORT(2, 0x00);
    CHECK_EQ(pad_buttons, 0);
    CHECK(pad_axes[BTPAD_AX_LX] > 32000);

    /* release_all closes the slot and clears the kept state */
    hid_report_release_all(&dev);
    CHECK_EQ(dev.pad_slot, -1);
    CHECK_EQ(dev.pad_st.buttons, 0);
}

static void test_pad_array(void)
{
    SETUP(desc_pad_array, FALSE, FALSE, TRUE);

    REPORT(0x80, 0x80, 3, 0);                 /* button 3 down */
    CHECK_EQ(pad_n, 1);
    CHECK_EQ(pad_buttons, 1UL << 2);
    REPORT(0x80, 0x80, 3, 5);                 /* 3 and 5 */
    CHECK_EQ(pad_buttons, (1UL << 2) | (1UL << 4));
    REPORT(0x80, 0x80, 5, 0);                 /* 3 released */
    CHECK_EQ(pad_buttons, 1UL << 4);
    REPORT(0x80, 0x80, 0, 0);                 /* all released */
    CHECK_EQ(pad_buttons, 0);
}

static void test_kbd_ids(void)
{
    SETUP(desc_kbd_ids, TRUE, FALSE, FALSE);

    /* A (usage 4) from the 6KRO report */
    REPORT(1, 0x00, 0x00, 0x04, 0, 0, 0, 0, 0);
    CHECK(kbd_down[4]);
    /* B (usage 5) from the NKRO bitmap: A must stay down */
    REPORT(2, 0x02, 0, 0, 0, 0, 0, 0, 0);
    CHECK(kbd_down[4]);
    CHECK(kbd_down[5]);
    /* the 6KRO report with nothing down releases A only */
    REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!kbd_down[4]);
    CHECK(kbd_down[5]);
    /* the bitmap with nothing down releases B */
    REPORT(2, 0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!kbd_down[5]);
}

static void test_kbd_plain(void)
{
    SETUP(desc_kbd_plain, TRUE, FALSE, FALSE);

    REPORT(0x00, 0x00, 0x04, 0x05, 0, 0, 0, 0);
    CHECK(kbd_down[4] && kbd_down[5]);

    /* ErrorRollOver (usage 1 in the array) keeps the keys */
    REPORT(0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01);
    CHECK_EQ(kbd_roll_n, 1);
    CHECK(kbd_down[4] && kbd_down[5]);

    /* an all-zero report is a release, not a missing report */
    REPORT(0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!kbd_down[4] && !kbd_down[5]);
    CHECK_EQ(kbd_end_n, 3);

    /* modifiers (usage 0xE1 = left shift) are keys of the same report */
    REPORT(0x02, 0, 0, 0, 0, 0, 0, 0);
    CHECK(kbd_down[0xE1]);
    REPORT(0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!kbd_down[0xE1]);
}

static void test_mouse_ids(void)
{
    SETUP(desc_mouse_ids, FALSE, TRUE, FALSE);

    REPORT(1, 0x01);                          /* left button */
    CHECK_EQ(mouse_n, 1);
    CHECK_EQ(mouse_btn, 1);
    REPORT(2, 5, 0xFD, 1);                    /* motion: dx 5, dy -3, wheel 1 */
    CHECK_EQ(mouse_n, 2);
    CHECK_EQ(mouse_btn, 1);                   /* button state survives */
    CHECK_EQ(mouse_dx, 5);
    CHECK_EQ(mouse_dy, -3);
    CHECK_EQ(mouse_wheel, 1);
    REPORT(1, 0x06);                          /* left up, right and middle down */
    CHECK_EQ(mouse_btn, 6);
    REPORT(2, 0, 0, 0);
    CHECK_EQ(mouse_btn, 6);
    REPORT(1, 0x00);
    CHECK_EQ(mouse_btn, 0);

    hid_report_release_all(&dev);
    CHECK_EQ(dev.mouse_slot, -1);
}

int main(void)
{
    test_pad_ids();
    test_pad_array();
    test_kbd_ids();
    test_kbd_plain();
    test_mouse_ids();
    return t_done("hid");
}
