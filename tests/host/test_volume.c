/* The headphones' volume: src/audio/aud_avrcp.c and BTCMD_VOLUME of
   src/audio/aud_stream.c. BTstack's AVRCP controller is a recorder. */
#include "assert.h"
#include "../../src/audio/aud_avrcp.c"
#include "../../src/audio/aud_stream.c"

struct AudA2dp   aud_a2dp;
struct AudHfp    aud_hfp;
struct AudStream aud_streams[AUD_NUM_SLOTS];
const struct CoreProfile aud_profile_a2dp, aud_profile_hfp;
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

/* recorder */
static int n_set, last_set, n_events, last_event, timer_on;
static BOOL busy;
uint8_t avrcp_controller_set_absolute_volume(uint16_t cid, uint8_t v)
{
    if (busy)
        return ERROR_CODE_COMMAND_DISALLOWED;
    n_set++;
    last_set = v;
    return 0;
}
void aud_post_volume(UBYTE slot, UBYTE what, UBYTE v, UBYTE max) { n_events++; last_event = v; }
void btstack_run_loop_set_timer(btstack_timer_source_t *t, uint32_t ms) {}
void btstack_run_loop_set_timer_handler(btstack_timer_source_t *t, void (*fn)(btstack_timer_source_t *)) { t->process = fn; }
void btstack_run_loop_add_timer(btstack_timer_source_t *t) { timer_on = 1; }
int  btstack_run_loop_remove_timer(btstack_timer_source_t *t) { int r = timer_on; timer_on = 0; return r; }

/* not reached */
uint8_t avrcp_controller_enable_notification(uint16_t c, avrcp_notification_event_id_t e) { return 0; }
uint8_t avrcp_target_support_event(uint16_t c, avrcp_notification_event_id_t e) { return 0; }
uint8_t avrcp_target_set_now_playing_info(uint16_t c, const avrcp_track_t *t, uint16_t n) { return 0; }
uint8_t avrcp_target_set_playback_status(uint16_t c, avrcp_playback_status_t s) { return 0; }
uint8_t avrcp_target_play_status(uint16_t c, uint32_t a, uint32_t b, avrcp_playback_status_t s) { return 0; }
uint8_t avrcp_connect(bd_addr_t a, uint16_t *cid) { *cid = 7; return 0; }
uint8_t avrcp_disconnect(uint16_t c) { return 0; }
void aud_post_avrcp_key(const bd_addr_t a, UBYTE op, UBYTE p) {}
void aud_post_stream_state(UBYTE slot, BTErr r) {}
BTErr aud_resolve_device(UBYTE k, const UBYTE a[6], bd_addr_t o, BOOL *c) { return BTERR_NOTFOUND; }
BTErr aud_a2dp_open(struct AudStream *s, const bd_addr_t a, UBYTE f, ULONG r) { return BT_OK; }
BTErr aud_a2dp_start(struct IOBTReq *io) { return BT_OK; }
BTErr aud_a2dp_suspend(struct IOBTReq *io) { return BT_OK; }
void aud_a2dp_write(struct IOBTReq *io) {}
void aud_a2dp_flush(BTErr e) {}
void aud_a2dp_abort(struct IOBTReq *io) {}
void aud_a2dp_close(void) {}
void aud_a2dp_link_lost(void) {}
void aud_a2dp_log_stats(void) {}
BTErr aud_hfp_open(struct AudStream *s, const bd_addr_t a, UBYTE f) { return BT_OK; }
void aud_hfp_write(struct IOBTReq *io) {}
void aud_hfp_read(struct IOBTReq *io) {}
void aud_hfp_close(void) {}
void aud_hfp_abort(struct IOBTReq *io) {}
void aud_hfp_set_gain(UBYTE a, UBYTE b) {}
void aud_hfp_force_cvsd(void) {}
void aud_hfp_link_lost(void) {}
APTR dev_opener(const struct IOBTReq *io) { return NULL; }
void dev_reply(struct IOBTReq *io, BTErr e) {}
void AddTail(struct List *l, struct Node *n) {}
void Remove(struct Node *n) {}
struct Node *RemHead(struct List *l) { return NULL; }

/* aud_a2dp_set_volume() of aud_a2dp.c, cut out of it by the Makefile's sed */
#include "aud_set_volume_host.c"

static const UBYTE phones[6] = { 1, 2, 3, 4, 5, 6 };

static void connect_sink(void)
{
    memset(&aud_a2dp, 0, sizeof(aud_a2dp));
    for (int i = 0; i < AUD_NUM_SLOTS; i++)
        aud_list_init(&aud_streams[i].waitq);
    aud_avrcp_volume_reset();
    aud_a2dp.a2dp_cid = 5;
    aud_a2dp.avrcp_cid = 7;
    memcpy(aud_a2dp.addr, phones, 6);
    n_set = n_events = 0;
    last_set = last_event = -1;
    busy = FALSE;
    timer_on = 0;
}
static void ev_state(BOOL on)
{
    UBYTE e[8] = { HCI_EVENT_AVRCP_META, 6, AVRCP_SUBEVENT_NOTIFICATION_STATE, 7, 0, on ? 0 : 0x11, on,
                   AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED };
    aud_avrcp_controller_handler(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static void ev_sink(UBYTE v)
{
    UBYTE e[7] = { HCI_EVENT_AVRCP_META, 5, AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED, 7, 0, 0, v };
    aud_avrcp_controller_handler(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static void ev_answer(UBYTE ctype, UBYTE v)
{
    UBYTE e[7] = { HCI_EVENT_AVRCP_META, 5, AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE, 7, 0, ctype, v };
    aud_avrcp_controller_handler(HCI_EVENT_PACKET, 0, e, sizeof(e));
}
static struct IOBTReq rq;
static LONG cmd(ULONG op, ULONG v, const UBYTE *a)
{
    memset(&rq, 0, sizeof(rq));
    if (a)
        memcpy(rq.iobt_Addr, a, 6);
    rq.iobt_Arg1 = op;
    rq.iobt_Arg2 = v;
    return aud_cmd_volume(&rq);
}

int main(void)
{
    static const UBYTE other[6] = { 9 };

    /* the connection does not touch the sink's volume */
    connect_sink();
    CHECK_EQ(cmd(BTVOL_GET, 0, NULL), BTERR_UNSUPPORTED);
    ev_state(TRUE);
    ev_sink(33);
    CHECK_EQ(n_set, 0);
    CHECK_EQ(n_events, 1);
    CHECK_EQ(cmd(BTVOL_GET, 0, NULL), BT_OK);
    CHECK_EQ(rq.iobt_Arg2, 33);
    CHECK(memcmp(rq.iobt_Addr, phones, 6) == 0);
    ev_sink(33);
    CHECK_EQ(n_events, 1);
    ev_sink(40);                                 /* its own buttons */
    CHECK_EQ(last_event, 40);
    CHECK_EQ(n_set, 0);

    /* set by the preferences */
    CHECK_EQ(cmd(BTVOL_SET, 90, phones), BT_OK);
    CHECK_EQ(last_set, 90);
    CHECK_EQ(last_event, 90);
    CHECK_EQ(rq.iobt_Arg2, 90);
    ev_answer(AVRCP_CTYPE_RESPONSE_ACCEPTED, 88); /* the sink rounds */
    CHECK_EQ(aud_a2dp.volume, 88);
    CHECK_EQ(cmd(BTVOL_SET, 20, NULL), BT_OK);
    ev_answer(AVRCP_CTYPE_RESPONSE_REJECTED, 1);  /* refused: 1 is an error code */
    CHECK_EQ(aud_a2dp.volume, 88);
    CHECK_EQ(last_event, 88);

    /* AVRCP busy: the last value wins */
    busy = TRUE;
    n_set = 0;
    cmd(BTVOL_SET, 10, NULL);
    cmd(BTVOL_SET, 11, NULL);
    CHECK_EQ(n_set, 0);
    CHECK(timer_on);
    busy = FALSE;
    aud_a2dp.volume_timer.process(&aud_a2dp.volume_timer);
    CHECK_EQ(n_set, 1);
    CHECK_EQ(last_set, 11);
    CHECK(!timer_on);

    /* arguments */
    CHECK_EQ(cmd(BTVOL_SET, 128, NULL), BTERR_BADPARAM);
    CHECK_EQ(cmd(2, 0, NULL), BTERR_BADPARAM);
    CHECK_EQ(cmd(BTVOL_GET, 0, other), BTERR_NOTCONNECTED);

    /* a sink without absolute volume */
    connect_sink();
    ev_state(FALSE);
    CHECK_EQ(cmd(BTVOL_GET, 0, NULL), BTERR_UNSUPPORTED);
    CHECK_EQ(cmd(BTVOL_SET, 5, NULL), BTERR_UNSUPPORTED);
    CHECK_EQ(n_set, 0);
    CHECK_EQ(aud_a2dp.volume, 127);

    /* a program sets it through its stream before AVRCP is up */
    connect_sink();
    aud_a2dp_set_volume(50);
    CHECK_EQ(n_set, 0);
    ev_state(TRUE);
    ev_sink(100);
    CHECK_EQ(n_set, 1);
    CHECK_EQ(last_set, 50);
    ev_answer(AVRCP_CTYPE_RESPONSE_ACCEPTED, 50);
    CHECK_EQ(aud_a2dp.volume, 50);

    /* the next sink does not inherit it */
    aud_avrcp_volume_reset();
    aud_a2dp.a2dp_cid = 0;
    aud_a2dp_set_volume(70);
    aud_a2dp.a2dp_cid = 5;
    n_set = 0;
    ev_sink(12);
    CHECK_EQ(n_set, 0);
    CHECK_EQ(aud_a2dp.volume, 12);
    return t_done("volume");
}
