/* The sniff policy of src/core/core_conn.c: input links get a short interval
   while another link carries audio. The real code is cut out by the Makefile. */
#include "assert.h"
#include "btstack_config.h"
#include "core_int.h"
#include "gap.h"

#define TK_NONE  0
#define TK_ROLE  1
#define TK_SNIFF 2

struct CoreLink core_links[CORE_MAX_LINKS];
const struct CoreProfile *core_profiles[CORE_MAX_PROFILES];
static UBYTE link_tk[CORE_MAX_LINKS];
void hci_dump_log(int log_level, const char *format, ...) { (void)log_level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

static UBYTE link_idx(const struct CoreLink *l) { return (UBYTE)(l - core_links); }
static void link_arm(struct CoreLink *l, UBYTE kind, ULONG ms) { (void)ms; link_tk[link_idx(l)] = kind; }
static void link_disarm(struct CoreLink *l) { link_tk[link_idx(l)] = TK_NONE; }

static int enters, exits;
static hci_con_handle_t last_h;
static uint16_t last_max;
uint8_t gap_sniff_mode_enter(hci_con_handle_t h, uint16_t min, uint16_t max, uint16_t attempt, uint16_t timeout)
{
    (void)min; (void)attempt; (void)timeout;
    enters++;
    last_h = h;
    last_max = max;
    return 0;
}
uint8_t gap_sniff_mode_exit(hci_con_handle_t h) { exits++; last_h = h; return 0; }
struct CoreLink *core_link_by_handle(hci_con_handle_t h)
{
    int i;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use && core_links[i].handle == h)
            return &core_links[i];
    return NULL;
}
static struct CoreRecord rec;
struct CoreRecord *core_rec_find(const bd_addr_t a, UBYTE t) { (void)a; (void)t; return &rec; }

#include "core_sniff_host.c"

static struct CoreProfile hid = { .mask = 1, .flags = CORE_PROF_F_DEVICE_SNIFF };
static struct CoreProfile a2dp = { .mask = 2 };

static void add(int i, hci_con_handle_t h, ULONG prof)
{
    memset(&core_links[i], 0, sizeof(core_links[i]));
    core_links[i].in_use = 1;
    core_links[i].transport = CORE_TRANSPORT_CLASSIC;
    core_links[i].state = CORE_LINK_UP;
    core_links[i].handle = h;
    core_links[i].role = HCI_ROLE_MASTER;
    core_links[i].prof_connected = prof;
}

int main(void)
{
    core_profiles[0] = &hid;
    core_profiles[1] = &a2dp;
    rec.cod = 0x2580;                       /* mouse */
    add(0, 11, 1);
    add(1, 14, 2);

    links_eval_sniff();                     /* no audio: the mouse link is left alone */
    CHECK_EQ(enters, 0);
    CHECK_EQ(link_tk[0], TK_NONE);
    CHECK_EQ(link_tk[1], TK_SNIFF);

    core_link_power_mode(&a2dp, 14, CORE_LPM_ACTIVE);
    CHECK_EQ(enters, 1);
    CHECK_EQ(last_h, 11);
    CHECK_EQ(last_max, CORE_SNIFF_INPUT_MAX);
    CHECK_EQ(link_tk[1], TK_NONE);
    links_eval_sniff();                     /* refused or still running: asked once */
    CHECK_EQ(enters, 1);
    core_links[0].mode = 2;
    links_eval_sniff();
    CHECK_EQ(enters, 1);
    CHECK_EQ(exits, 0);

    core_link_power_mode(&a2dp, 14, CORE_LPM_IDLE);
    CHECK_EQ(exits, 1);
    CHECK_EQ(last_h, 11);
    core_links[0].mode = 0;
    links_eval_sniff();
    CHECK_EQ(exits, 1);

    /* a device already in sniff mode by itself keeps it, also afterwards */
    core_links[0].mode = 2;
    core_link_power_mode(&a2dp, 14, CORE_LPM_ACTIVE);
    core_link_power_mode(&a2dp, 14, CORE_LPM_IDLE);
    CHECK_EQ(enters, 1);
    CHECK_EQ(exits, 1);
    core_links[0].mode = 0;

    /* not a game controller; a device of unknown class yes */
    rec.cod = 0x2508;
    core_link_power_mode(&a2dp, 14, CORE_LPM_ACTIVE);
    CHECK_EQ(enters, 1);
    rec.cod = 0;
    links_eval_sniff();
    CHECK_EQ(enters, 2);

    /* the audio link is lost */
    core_links[1].in_use = 0;
    links_eval_sniff();
    CHECK_EQ(exits, 2);

    return t_done("sniff");
}
