/* src/core/core_signal.c: levels with hysteresis, periodic reading while there
   are links, BTEV_SIGNAL only for real changes. The real file is included. */
#include "assert.h"
#include "../../src/core/core_signal.c"

struct CoreLink core_links[CORE_MAX_LINKS];
void hci_dump_log(int log_level, const char *format, ...) { (void)log_level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

static void (*timer_fn)(btstack_timer_source_t *);
static ULONG timer_ms;
void core_timer_start(btstack_timer_source_t *t, ULONG ms, void (*fn)(btstack_timer_source_t *), void *ctx)
{
    (void)t; (void)ctx;
    timer_fn = fn;
    timer_ms = ms;
}
void core_timer_stop(btstack_timer_source_t *t) { (void)t; timer_fn = NULL; }
static void fire(void)
{
    void (*fn)(btstack_timer_source_t *) = timer_fn;

    timer_fn = NULL;
    if (fn)
        fn(&signal_timer);
}

static int reads;
int gap_read_rssi(hci_con_handle_t h) { (void)h; reads++; return 1; }
struct CoreLink *core_link_by_handle(hci_con_handle_t h)
{
    int i;

    for (i = 0; i < CORE_MAX_LINKS; i++)
        if (core_links[i].in_use && core_links[i].handle == h)
            return &core_links[i];
    return NULL;
}
static int posts;
static struct BTEvent last;
void core_event_init(struct BTEvent *ev, UWORD type, const bd_addr_t a, UBYTE bd_type, hci_con_handle_t h)
{
    (void)a; (void)bd_type;
    memset(ev, 0, sizeof(*ev));
    ev->be_Type = type;
    ev->be_Handle = h;
}
void core_post(const struct BTEvent *ev) { posts++; last = *ev; }

static void answer(hci_con_handle_t h, int db)
{
    uint8_t p[5] = { GAP_EVENT_RSSI_MEASUREMENT, 3, (uint8_t)h, (uint8_t)(h >> 8), (uint8_t)db };

    core_signal_on_event(p);
}

static void add(int i, UBYTE transport, hci_con_handle_t h)
{
    memset(&core_links[i], 0, sizeof(core_links[i]));
    core_links[i].in_use = 1;
    core_links[i].transport = transport;
    core_links[i].state = CORE_LINK_UP;
    core_links[i].handle = h;
    core_signal_start();
}

int main(void)
{
    /* levels */
    CHECK_EQ(core_signal_level(FALSE, 0, 0), BTSIGNAL_GOOD);
    CHECK_EQ(core_signal_level(FALSE, 12, 0), BTSIGNAL_GOOD);
    CHECK_EQ(core_signal_level(FALSE, -12, 0), BTSIGNAL_FAIR);
    CHECK_EQ(core_signal_level(FALSE, -30, 0), BTSIGNAL_WEAK);
    CHECK_EQ(core_signal_level(TRUE, -50, 0), BTSIGNAL_GOOD);
    CHECK_EQ(core_signal_level(TRUE, -80, 0), BTSIGNAL_FAIR);
    CHECK_EQ(core_signal_level(TRUE, -95, 0), BTSIGNAL_WEAK);
    CHECK_EQ(core_signal_level(TRUE, -72, BTSIGNAL_GOOD), BTSIGNAL_GOOD);
    CHECK_EQ(core_signal_level(TRUE, -72, BTSIGNAL_FAIR), BTSIGNAL_FAIR);
    CHECK_EQ(core_signal_level(TRUE, -74, BTSIGNAL_GOOD), BTSIGNAL_FAIR);
    CHECK_EQ(core_signal_level(TRUE, -87, BTSIGNAL_FAIR), BTSIGNAL_FAIR);
    CHECK_EQ(core_signal_level(TRUE, -87, BTSIGNAL_WEAK), BTSIGNAL_WEAK);

    /* the timer: first reading soon, then slower, one reading per live link */
    add(0, CORE_TRANSPORT_CLASSIC, 11);
    CHECK_EQ(timer_ms, CORE_SIGNAL_FIRST_MS);
    fire();
    CHECK_EQ(reads, 1);
    CHECK_EQ(timer_ms, CORE_SIGNAL_MS);
    add(1, CORE_TRANSPORT_LE, 64);
    CHECK_EQ(timer_ms, CORE_SIGNAL_MS);
    core_links[0].state = CORE_LINK_DISCONNECTING;
    fire();
    CHECK_EQ(reads, 2);
    core_links[0].state = CORE_LINK_UP;

    /* events */
    answer(11, 0);
    CHECK_EQ(posts, 1);                     /* 0 dB is a value, not "nothing yet" */
    CHECK_EQ(last.be_Type, BTEV_SIGNAL);
    CHECK_EQ(last.be_Handle, 11);
    CHECK_EQ(last.be_U.Signal.Level, BTSIGNAL_GOOD);
    answer(11, -3);
    CHECK_EQ(posts, 1);
    CHECK_EQ(core_links[0].signal_db, -3);
    answer(11, -5);
    CHECK_EQ(posts, 2);
    CHECK_EQ(last.be_U.Signal.Db, -5);
    answer(64, 127);
    CHECK_EQ(core_links[1].signal, BTSIGNAL_UNKNOWN);
    answer(64, -90);
    CHECK_EQ(posts, 3);
    CHECK_EQ(last.be_U.Signal.Level, BTSIGNAL_WEAK);
    answer(99, -40);                        /* a link that is gone */
    CHECK_EQ(posts, 3);

    /* no links: it stops, and starts again with the next one */
    core_links[0].in_use = core_links[1].in_use = 0;
    fire();
    CHECK(timer_fn == NULL);
    add(0, CORE_TRANSPORT_LE, 65);
    CHECK(timer_fn != NULL);
    core_signal_stop();
    CHECK(timer_fn == NULL);
    core_signal_start();
    CHECK(timer_fn != NULL);
    return t_done("signal");
}
