/* src/port/port_uart.c under BTstack's real H4 transport: the byte stream of
   the controller goes in, HCI packets come out. The P1 driver (hw_uart_*) is a
   queue. Covers Broadcom's own packet types, events with a one-octet body and
   the detection of a stream that is out of step (issue #3). */
#include "assert.h"
#include "../../src/port/port_uart.c"
#include "hci_transport_h4.h"

/* ---- what the sources link against --------------------------------------- */

struct PortInfo port_info;
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
const char *err_name(BTErr e) { return "err"; }
void hci_dump_log(int level, const char *format, ...) { (void)level; (void)format; }
void hci_dump_packet(uint8_t type, uint8_t in, uint8_t *p, uint16_t len) { }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }
void port_notify(UBYTE what, ULONG value) { }
void port_sup_transport_opened(void) { }
static ULONG now_ms;
ULONG port_time_ms(void) { return now_ms; }
void port_delay_ms(ULONG ms) { now_ms += ms; }
ULONG SetSignal(ULONG a, ULONG b) { return 0; }

/* ---- the UART ------------------------------------------------------------- */

static HWUartCallback cb_received;
static UBYTE  line[4096];
static ULONG  line_n, line_pos;
static UBYTE *rd_buf;
static UWORD  rd_len;
static int    proto_errors;

BTErr hw_uart_open(ULONG baud) { rd_len = 0; line_n = line_pos = 0; return BT_OK; }
void  hw_uart_close(void) { rd_len = 0; }
BTErr hw_uart_set_baud(ULONG baud) { return BT_OK; }
void  hw_uart_set_callbacks(HWUartCallback sent, HWUartCallback received) { cb_received = received; }
void  hw_uart_send_block(const UBYTE *buf, UWORD len) { }
void  hw_uart_receive_block(UBYTE *buf, UWORD len)
{
    if (rd_len != 0)
        proto_errors++;                 /* a second read while one is pending */
    rd_buf = buf;
    rd_len = len;
}
ULONG hw_signals(void) { return 0; }
void  hw_service(ULONG sigs) { }
void  hw_get_info(struct HWInfo *info) { memset(info, 0, sizeof(*info)); }

static void feed(const UBYTE *p, ULONG n)
{
    memcpy(line + line_n, p, n);
    line_n += n;
    while (rd_len != 0 && line_n - line_pos >= rd_len) {
        UWORD len = rd_len;

        memcpy(rd_buf, line + line_pos, len);
        line_pos += len;
        rd_len = 0;
        cb_received();
    }
}
#define FEED(...) do { static const UBYTE b_[] = { __VA_ARGS__ }; feed(b_, sizeof(b_)); } while (0)

/* ---- the HCI side ----------------------------------------------------------- */

static int   pkts;
static UBYTE pkt_type, pkt[300];
static UWORD pkt_len;
static void on_packet(uint8_t type, uint8_t *p, uint16_t size)
{
    pkts++;
    pkt_type = type;
    pkt_len = size;
    memcpy(pkt, p, size < sizeof(pkt) ? size : sizeof(pkt));
}

static const hci_transport_t *h4;
static hci_transport_config_uart_t cfg = { HCI_TRANSPORT_CONFIG_UART, 115200, 0, 1, NULL, 0 };

static void start(UBYTE state)
{
    memset(&port_info, 0, sizeof(port_info));
    port_info.state = state;
    h4 = hci_transport_h4_instance_for_uart(port_uart_instance());
    h4->init(&cfg);
    h4->register_packet_handler(on_packet);
    CHECK_EQ(h4->open(), 0);
    pkts = 0;
    proto_errors = 0;
}

static void reset_answer(void) { FEED(0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00); }

/* ---- tests ------------------------------------------------------------------- */

static void test_plain(void)
{
    UBYTE last;

    start(PORT_STATE_WORKING);
    reset_answer();
    CHECK_EQ(pkts, 1);
    CHECK_EQ(pkt_type, HCI_EVENT_PACKET);
    CHECK_EQ(pkt_len, 6);
    /* ACL, 3 octets */
    FEED(0x02, 0x0B, 0x20, 0x03, 0x00, 0xAA, 0xBB, 0xCC);
    CHECK_EQ(pkts, 2);
    CHECK_EQ(pkt_type, HCI_ACL_DATA_PACKET);
    CHECK_EQ(port_uart_take_bad_types(&last), 0);
    CHECK_EQ(port_info.rx_packets, 2);
}

/* Inquiry Complete has one octet of parameters, usually 0x00: it is not a type
   (the "invalid H4 packet type 0x00" seen at the end of a search). */
static void test_one_octet_body(void)
{
    start(PORT_STATE_WORKING);
    FEED(0x04, 0x01, 0x01, 0x00);
    CHECK_EQ(pkts, 1);
    CHECK_EQ(pkt[0], 0x01);
    CHECK_EQ(pkt_len, 3);
    FEED(0x04, 0x10, 0x01, 0x42);        /* Hardware Error, code 0x42 */
    CHECK_EQ(pkts, 2);
    CHECK_EQ(pkt[2], 0x42);
    FEED(0x04, 0x01, 0x01, 0x07);        /* the value of a diagnostic packet's type */
    CHECK_EQ(pkts, 3);
    reset_answer();
    CHECK_EQ(pkts, 4);
    CHECK_EQ(port_uart_take_bad_types(NULL), 0);
    CHECK_EQ(port_info.rx_vendor, 0);
    CHECK_EQ(port_info.rx_packets, 4);

    /* a body of one octet that does not come is a stall like any other */
    FEED(0x04, 0x01, 0x01);
    CHECK_EQ(port_uart_rx_wait_ms(now_ms + 700), 700);
    FEED(0x00);
    CHECK_EQ(port_uart_rx_wait_ms(now_ms + 700), 0);
}

static void test_vendor(UBYTE state)
{
    UBYTE diag[64];
    int i;

    start(state);
    reset_answer();
    FEED(0x00);
    reset_answer();
    CHECK_EQ(pkts, 2);
    reset_answer();
    FEED(0x31);
    reset_answer();
    reset_answer();
    FEED(0x34);
    reset_answer();
    reset_answer();
    CHECK_EQ(pkts, 7);

    /* 63 octets that look like packets, bad types and more diagnostics */
    for (i = 0; i < 64; i++)
        diag[i] = (UBYTE)(i % 5 == 0 ? 0x04 : i % 5 == 1 ? 0x07 : i * 37);
    diag[0] = 0x07;
    feed(diag, sizeof(diag));
    CHECK_EQ(pkts, 7);
    CHECK_EQ(port_uart_rx_wait_ms(now_ms + 1000), 0);
    reset_answer();
    CHECK_EQ(pkts, 8);

    /* in pieces: an unfinished one is a packet the chip stopped in */
    reset_answer();
    feed(diag, 10);
    CHECK_EQ(port_uart_rx_wait_ms(now_ms + 600), 600);
    feed(diag + 10, 54);
    reset_answer();
    CHECK_EQ(pkts, 10);
    CHECK_EQ(port_uart_take_bad_types(NULL), 0);
    CHECK_EQ(port_info.rx_vendor, 5);
    CHECK_EQ(proto_errors, 0);
}

/* Feeds zeros until the filter reports; returns how many it took. */
static int zeros_until_bad(void)
{
    int n = 0;

    while (n < 100) {
        n++;
        FEED(0x00);
        if (port_uart_take_bad_types(NULL) != 0)
            break;
    }
    return n;
}

static void test_out_of_step(void)
{
    UBYTE last = 0;
    int i, n;

    /* an unknown type is reported at once, in any state */
    start(PORT_STATE_WORKING);
    FEED(0x0E);
    CHECK_EQ(port_uart_take_bad_types(&last), 1);
    CHECK_EQ(last, 0x0E);
    CHECK_EQ(port_uart_take_bad_types(&last), 0);

    /* a line full of zeros */
    start(PORT_STATE_WORKING);
    CHECK_EQ(zeros_until_bad(), 5);
    start(PORT_STATE_STARTING);
    CHECK_EQ(zeros_until_bad(), 2);

    /* bring-up, one 0x00 in front of every answer: a rhythm, not a filler */
    start(PORT_STATE_STARTING);
    for (n = 0; n < 50; n++) {
        FEED(0x00);
        if (port_uart_take_bad_types(NULL) != 0)
            break;
        reset_answer();
    }
    CHECK_EQ(n, 2);                      /* the third */

    /* issue #3: a stray 0x04 at open shifts the framing of the answers that
       BTstack asks for again and again; it must show within a few of them */
    start(PORT_STATE_STARTING);
    FEED(0x04);
    for (i = 0; i < 20; i++) {
        reset_answer();
        if (port_uart_take_bad_types(NULL) != 0)
            break;
    }
    CHECK(i < 8);

    /* a re-open starts from scratch, also inside a diagnostic packet */
    start(PORT_STATE_WORKING);
    FEED(0x07, 1, 2, 3);
    h4->close();
    CHECK_EQ(h4->open(), 0);
    reset_answer();
    CHECK_EQ(pkts, 1);
    CHECK_EQ(proto_errors, 0);
}

int main(void)
{
    test_plain();
    test_one_octet_body();
    test_vendor(PORT_STATE_WORKING);
    test_vendor(PORT_STATE_CONFIG);
    test_out_of_step();
    return t_done("h4");
}
