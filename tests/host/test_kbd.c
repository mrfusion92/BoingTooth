/* Keyboard reports from the HID descriptor to raw key events: hid_report.c and
   hid_desc.c with the real src/input/inp_keyboard.c. (The Makefile takes the
   one function with 68k assembler, kbd_peek_qualifier(), out of a copy.) */
#include "assert.h"
#include "../../src/hid/hid_report.c"


static UWORD kbd_peek_qualifier(void) { return 0; }
#include "inp_keyboard_host.c"

/* ---- recorders ---------------------------------------------------------------- */

static struct { UWORD code, qual; } sent[64];
static int  sent_n;
static UWORD quals;

BOOL inp_send(UBYTE cls, UWORD code, UWORD qual, WORD x, WORD y, BOOL must)
{
    if (sent_n < 64) {
        sent[sent_n].code = code;
        sent[sent_n].qual = qual;
        sent_n++;
    }
    return TRUE;
}
void  inp_qual_set(UWORD bits, BOOL on) { quals = on ? (quals | bits) : (quals & ~bits); }
UWORD inp_qualifiers(void) { return quals; }
UWORD inp_pool_free(void) { return 32; }
void  hw_quiesce(void) {}
void  ColdReboot(void) {}
void inp_mouse_report(BYTE slot, UBYTE b, LONG dx, LONG dy, LONG w, LONG p) {}
void inp_mouse_close(BYTE slot) {}
void pad_update(BYTE slot, ULONG b, const WORD axes[BTPAD_AXES], UBYTE hat, UBYTE battery) {}
void pad_close(BYTE slot) {}
ULONG hid_quirk_map_button(const struct HidDev *d, UWORD button) { return 0; }
void btstack_run_loop_set_timer(btstack_timer_source_t *t, uint32_t ms) {}
void btstack_run_loop_set_timer_handler(btstack_timer_source_t *t, void (*fn)(btstack_timer_source_t *)) {}
void btstack_run_loop_add_timer(btstack_timer_source_t *t) {}
int  btstack_run_loop_remove_timer(btstack_timer_source_t *t) { return 0; }

UBYTE hid_cl_known[HID_MAX_DEVS][HIDC_DESC_MAX];
static const UBYTE *cur_desc;
static UWORD cur_len;
const uint8_t *hid_descriptor_storage_get_descriptor_data(uint16_t cid) { return cur_desc; }
uint16_t hid_descriptor_storage_get_descriptor_len(uint16_t cid) { return cur_len; }
const uint8_t *hids_host_descriptor_storage_get_descriptor_data(uint16_t cid, uint8_t s) { return cur_desc; }
uint16_t hids_host_descriptor_storage_get_descriptor_len(uint16_t cid, uint8_t s) { return cur_len; }
const uint8_t *btstack_hid_get_boot_descriptor_data(void) { return NULL; }
uint16_t btstack_hid_get_boot_descriptor_len(void) { return 0; }
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

/* ---- descriptors ----------------------------------------------------------------- */

#define KBD_6KRO \
      0x05,0x07, 0x19,0xE0, 0x29,0xE7, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02, \
      0x95,0x01, 0x75,0x08, 0x81,0x01, \
      0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00

static const UBYTE desc_plain[] = { 0x05,0x01, 0x09,0x06, 0xA1,0x01, KBD_6KRO, 0xC0 };

/* the same report in ID 1 and in ID 2 */
static const UBYTE desc_two[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,0x01, KBD_6KRO, 0xC0,
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x85,0x02, KBD_6KRO, 0xC0
};

#define LSHIFT 0x02
#define LCTRL  0x01
#define DOWN(u) BIT_TEST(inp_kbd[0].down, u)

static struct HidDev dev;

static void setup(const UBYTE *desc, UWORD len)
{
    memset(&dev, 0, sizeof(dev));
    memset(inp_kbd, 0, sizeof(inp_kbd));
    quals = 0;
    cur_desc = desc;
    cur_len = len;
    dev.state = HDS_READY;
    dev.transport = HID_TR_CLASSIC;
    dev.protocol = HID_PROTOCOL_MODE_REPORT;
    dev.n_services = 1;
    dev.mouse_slot = dev.pad_slot = -1;
    CHECK_EQ(hid_desc_analyse(desc, len, &dev.caps[0]), BT_OK);
    dev.kbd_slot = inp_kbd_open(FALSE);
    CHECK_EQ(dev.kbd_slot, 0);
    sent_n = 0;
}
#define REPORT(...) \
    do { static const UBYTE r_[] = { __VA_ARGS__ }; sent_n = 0; hid_report_input(&dev, 0, r_, sizeof(r_)); } while (0)
#define ROLL 1, 1, 1, 1, 1, 1

static void test_plain(void)
{
    setup(desc_plain, sizeof(desc_plain));

    REPORT(0, 0, 4, 5, 0, 0, 0, 0);              /* A B */
    CHECK(DOWN(4) && DOWN(5));
    CHECK_EQ(sent_n, 2);

    REPORT(LSHIFT, 0, ROLL);                     /* too many keys, Shift goes down */
    CHECK(DOWN(4) && DOWN(5) && DOWN(0xE1));
    CHECK_EQ(sent_n, 1);
    CHECK_EQ(sent[0].code, 0x60);
    CHECK_EQ(quals, IEQUALIFIER_LSHIFT);

    REPORT(LSHIFT, 0, ROLL);                     /* repeated: nothing new */
    CHECK_EQ(sent_n, 0);

    REPORT(LCTRL, 0, ROLL);                      /* Shift up, Ctrl down */
    CHECK(DOWN(4) && DOWN(5) && !DOWN(0xE1) && DOWN(0xE0));
    CHECK_EQ(sent_n, 2);
    CHECK_EQ(sent[0].code, 0x60 | IECODE_UP_PREFIX);
    CHECK_EQ(sent[1].code, 0x63);
    CHECK_EQ(quals, IEQUALIFIER_CONTROL);

    REPORT(0, 0, ROLL);                          /* Ctrl up */
    CHECK(DOWN(4) && DOWN(5) && !DOWN(0xE0));
    CHECK_EQ(quals, 0);

    REPORT(0, 0, 5, 0, 0, 0, 0, 0);              /* the end of it: A is up */
    CHECK(!DOWN(4) && DOWN(5));
    CHECK_EQ(sent_n, 1);

    /* ordinary keys next to the error code are phantoms as well */
    REPORT(0, 0, 1, 9, 9, 9, 9, 9);
    CHECK(DOWN(5) && !DOWN(9));
    CHECK_EQ(sent_n, 0);

    /* Caps Lock held during a rollover does not toggle again */
    REPORT(0, 0, 0x39, 0, 0, 0, 0, 0);
    CHECK(inp_caps_on);
    REPORT(LSHIFT, 0, ROLL);
    REPORT(0, 0, 0x39, 0, 0, 0, 0, 0);
    CHECK(inp_caps_on);
}

static void test_two_ids(void)
{
    setup(desc_two, sizeof(desc_two));

    REPORT(1, LCTRL, 0, 4, 0, 0, 0, 0, 0);       /* ID 1: Ctrl A */
    REPORT(2, 0, 0, 5, 0, 0, 0, 0, 0);           /* ID 2: B */
    CHECK(DOWN(4) && DOWN(5) && DOWN(0xE0));

    REPORT(2, LSHIFT, 0, ROLL);                  /* ID 2 rolls over with Shift */
    CHECK(DOWN(4) && DOWN(5) && DOWN(0xE0) && DOWN(0xE1));
    CHECK_EQ(sent_n, 1);
    CHECK_EQ(sent[0].code, 0x60);

    REPORT(2, 0, 0, ROLL);                       /* Shift up; ID 1's Ctrl is not its business */
    CHECK(DOWN(0xE0) && !DOWN(0xE1));
    CHECK_EQ(dev.kbd_owner[0xE1], 0);

    REPORT(1, 0, 0, ROLL);                       /* ID 1 lets go of Ctrl */
    CHECK(DOWN(4) && DOWN(5) && !DOWN(0xE0));

    REPORT(1, 0, 0, 0, 0, 0, 0, 0, 0);           /* owners survived: A up, B stays */
    CHECK(!DOWN(4) && DOWN(5));
    REPORT(2, 0, 0, 0, 0, 0, 0, 0, 0);
    CHECK(!DOWN(5));
    CHECK_EQ(quals, 0);
}

int main(void)
{
    test_plain();
    test_two_ids();
    return t_done("kbd");
}
