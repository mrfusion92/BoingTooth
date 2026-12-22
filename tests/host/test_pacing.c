/* A2DP pacing and link priority of src/audio/aud_a2dp.c: a radio stall is made
   up for, a late client is not. BTstack is a recorder. */
#include "assert.h"
#include "audio/aud_internal.h"
#include "bluetooth_company_id.h"
#include "btstack_util.h"

struct AudA2dp aud_a2dp;
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }

static uint32_t now_ms;
static int sent, wanted, prio_timer_on, cmds, last_prio, last_handle;
static BOOL hci_busy, link_up = TRUE;
static UWORD manufacturer = 0x000F;

uint32_t btstack_run_loop_get_time_ms(void) { return now_ms; }
void btstack_run_loop_set_timer(btstack_timer_source_t *t, uint32_t ms) {}
void btstack_run_loop_add_timer(btstack_timer_source_t *t) { if (t == &aud_a2dp.prio_timer) prio_timer_on = 1; }
int  btstack_run_loop_remove_timer(btstack_timer_source_t *t) { if (t == &aud_a2dp.prio_timer) prio_timer_on = 0; return 0; }
void a2dp_source_stream_endpoint_request_can_send_now(uint16_t c, uint8_t s) { wanted = 1; }
uint8_t a2dp_source_stream_send_media_payload_rtp(uint16_t c, uint8_t s, uint8_t m, uint32_t ts, uint8_t *p, uint16_t n) { sent++; return 0; }
HCI_STATE hci_get_state(void) { return HCI_STATE_WORKING; }
hci_connection_t *hci_connection_for_handle(hci_con_handle_t h) { static hci_connection_t c; return link_up ? &c : NULL; }
bool hci_can_send_command_packet_now(void) { return !hci_busy; }
uint8_t hci_send_cmd(const hci_cmd_t *cmd, ...)
{
    va_list a;

    CHECK(cmd->opcode == 0xFC57 && strcmp(cmd->format, "H1") == 0);
    va_start(a, cmd);
    last_handle = va_arg(a, int);
    last_prio = va_arg(a, int);
    va_end(a);
    cmds++;
    return 0;
}
void port_get_info(struct PortInfo *i) { memset(i, 0, sizeof(*i)); i->manufacturer = manufacturer; }

/* the request list of aud_stream.c; the queue is a plain array here */
static struct IOBTReq *q[16];
static int qn;
void aud_req_add_tail(struct MinList *l, struct IOBTReq *io) { q[qn++] = io; }
struct IOBTReq *aud_req_head(struct MinList *l) { return qn ? q[0] : NULL; }

static uint32_t aud_samples_per_frame(void) { return 128; }
static uint16_t aud_chunk_samples(const struct IOBTReq *io) { return ((const struct BTAudioChunk *)io->iobt_Req.io_Data)->bach_Samples; }
static void aud_a2dp_pop_reply(struct IOBTReq *io, BTErr err, ULONG actual)
{
    qn--;
    memmove(q, q + 1, qn * sizeof(q[0]));
    aud_a2dp.status_bits = 0;
}
static void aud_a2dp_timer_stop(btstack_timer_source_t *t) { btstack_run_loop_remove_timer(t); }
static void aud_a2dp_timer_start(btstack_timer_source_t *t, uint32_t ms) { btstack_run_loop_add_timer(t); }

#include "aud_pacing_host.c"

static UBYTE data[1100];
static struct IOBTReq req;

/* 'ms' of streaming; the client keeps 3 chunks queued, the radio takes any number */
static void run(int ms, BOOL client, BOOL radio)
{
    for (; ms > 0; ms -= 5) {
        now_ms += 5;
        aud_a2dp_tick(&aud_a2dp.tick);
        do {
            while (client && qn < 3)
                aud_a2dp_write(&req);
            if (!radio || !wanted)
                break;
            wanted = 0;
            aud_a2dp_send_now();
        } while (wanted);
    }
}

static int due(int ms) { return (int)((long long)ms * 44100 / 1000 / 640); }

int main(void)
{
    struct BTAudioChunk *c = (struct BTAudioChunk *)data;
    int before;

    c->bach_Samples = 640;                /* 5 frames, as in the log of the report */
    c->bach_Bytes = 595;
    req.iobt_Req.io_Data = (APTR)c;
    aud_a2dp.state = A2S_STREAMING;
    aud_a2dp.rate = 44100;
    aud_a2dp.frames_per_chunk = 5;

    run(10000, TRUE, TRUE);
    CHECK(abs(sent - due(10000)) <= 2 && aud_a2dp.underruns == 0);

    /* ten stalls of 200 ms: nothing is lost */
    before = sent;
    for (int i = 0; i < 10; i++) {
        run(200, TRUE, FALSE);
        run(800, TRUE, TRUE);
    }
    CHECK(abs(sent - before - due(10000)) <= 2);
    CHECK(aud_a2dp.underruns == 0 && aud_a2dp.congestion > 0);
    CHECK(aud_a2dp.wait_max_ms >= 150 && aud_a2dp.wait_max_ms <= 205);

    /* a stall longer than the limit: 300 ms are made up for */
    before = sent;
    run(2000, TRUE, FALSE);
    run(1000, TRUE, TRUE);
    CHECK(abs(sent - before - due(1300)) <= 2);

    /* a late client: one underrun, no burst of the missing second */
    run(100, FALSE, TRUE);
    before = sent;
    run(1000, FALSE, TRUE);
    CHECK(aud_a2dp.underruns == 1 && sent == before);
    run(1000, TRUE, TRUE);
    CHECK(sent - before <= due(1000) + AUD_A2DP_LATE_CHUNKS + 1);

    /* link priority */
    aud_a2dp.acl = 0x0E;
    aud_a2dp_set_priority(1);
    CHECK(cmds == 1 && last_prio == 1 && last_handle == 0x0E);
    hci_busy = TRUE;
    aud_a2dp_set_priority(0);
    CHECK(cmds == 1 && prio_timer_on);
    hci_busy = FALSE;
    aud_a2dp_prio_run(&aud_a2dp.prio_timer);
    CHECK(cmds == 2 && last_prio == 0);
    link_up = FALSE;
    aud_a2dp_set_priority(1);
    CHECK(cmds == 2);
    link_up = TRUE;
    manufacturer = 0x0002;                /* not a Broadcom controller */
    aud_a2dp_set_priority(1);
    CHECK(cmds == 2);
    aud_a2dp.acl = HCI_CON_HANDLE_INVALID;
    aud_a2dp_set_priority(1);
    CHECK(cmds == 2);

    return t_done("pacing");
}
