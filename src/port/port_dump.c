/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: hci_dump_t. Routes BTstack's log_* into the P7
 * log ring (BTMOD_STACK), writes a btsnoop file on demand (Linux Monitor
 * datalink, readable by Wireshark) and tracks the outstanding HCI command for
 * the watchdog.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "common/config.h"

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include "btstack_config.h"
#include "btstack_util.h"
#include "bluetooth.h"
#include "hci_dump.h"
#include "port_internal.h"

#define SNOOP_BUF       16384UL
#define SNOOP_LIMIT     (4UL * 1024UL * 1024UL)
#define AMIGA_TO_UNIX   252460800UL     /* seconds 1970-01-01 .. 1978-01-01 */
#define RL_WINDOW_MS    100
#define RL_LINES        64
#define OP_HOST_NUM_COMPLETED 0x0C35    /* no Command Complete for it */

static BPTR   snoop_fh;
static UBYTE *snoop_buf;
static ULONG  snoop_fill, snoop_bytes;
static char   snoop_cur[PORT_PATH_LEN];
static char   msg[HCI_DUMP_MAX_MESSAGE_LEN];
static UWORD  cmd_opcode;
static ULONG  cmd_time;
static BOOL   cmd_out;
static UBYTE  mask = PORT_BTLOG_ERROR | PORT_BTLOG_INFO;
static ULONG  rl_start, rl_count;

static const UBYTE snoop_file_header[16] = {
    'b', 't', 's', 'n', 'o', 'o', 'p', 0,
    0, 0, 0, 1,                         /* version 1 */
    0, 0, 0x07, 0xD1                    /* datalink 2001: Linux Monitor */
};

/* ---- snoop file ---------------------------------------------------------- */

static void snoop_fail(void)
{
    BT_LOG(BTLOG_ERROR, BTMOD_PORT, "snoop file write failed: snoop off");
    if (snoop_fh != 0)
        Close(snoop_fh);
    snoop_fh = 0;
    if (snoop_buf != NULL)
        FreeVec(snoop_buf);
    snoop_buf = NULL;
    snoop_fill = 0;
    port_info.snoop_on = 0;
}

static BOOL snoop_flush(void)
{
    if (snoop_fh == 0 || snoop_fill == 0)
        return TRUE;
    if (Write(snoop_fh, snoop_buf, (LONG)snoop_fill) != (LONG)snoop_fill) {
        snoop_fail();
        return FALSE;
    }
    snoop_bytes += snoop_fill;
    snoop_fill = 0;
    return TRUE;
}

static BTErr snoop_open_file(const char *path)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    APTR old_win = me->pr_WindowPtr;

    me->pr_WindowPtr = (APTR)-1;
    snoop_fh = Open((CONST_STRPTR)path, MODE_NEWFILE);
    me->pr_WindowPtr = old_win;
    if (snoop_fh == 0)
        return BTERR_FILE;
    memcpy(snoop_buf, snoop_file_header, sizeof(snoop_file_header));
    snoop_fill = sizeof(snoop_file_header);
    snoop_bytes = 0;
    return BT_OK;
}

BTErr port_dump_snoop_open(const char *path)
{
    BTErr err;

    port_dump_snoop_close();
    snoop_buf = AllocVec(SNOOP_BUF, MEMF_ANY);
    if (snoop_buf == NULL)
        return BTERR_NOMEM;
    err = snoop_open_file(path);
    if (err != BT_OK) {
        FreeVec(snoop_buf);
        snoop_buf = NULL;
        return err;
    }
    strncpy(snoop_cur, path, sizeof(snoop_cur) - 1);
    snoop_cur[sizeof(snoop_cur) - 1] = '\0';
    port_info.snoop_on = 1;
    port_info.snoop_bytes = snoop_fill;
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "snoop on: %s", snoop_cur);
    return BT_OK;
}

void port_dump_snoop_close(void)
{
    if (snoop_fh != 0) {
        snoop_flush();
        if (snoop_fh != 0) {
            Close(snoop_fh);
            snoop_fh = 0;
            BT_LOG(BTLOG_INFO, BTMOD_PORT, "snoop off (%lu bytes)", (unsigned long)snoop_bytes);
        }
    }
    if (snoop_buf != NULL) {
        FreeVec(snoop_buf);
        snoop_buf = NULL;
    }
    snoop_fill = 0;
    port_info.snoop_on = 0;
}

void port_dump_flush(void)
{
    snoop_flush();
}

static void snoop_wrap(void)
{
    if (snoop_fh == 0)
        return;
    if (!snoop_flush())
        return;
    Close(snoop_fh);
    snoop_fh = 0;
    if (snoop_open_file(snoop_cur) != BT_OK) {
        snoop_fail();
        return;
    }
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "snoop file wrapped");
}

static void snoop_append(UBYTE packet_type, UBYTE in, const UBYTE *data, UWORD len)
{
    UBYTE hdr[HCI_DUMP_HEADER_SIZE_BTSNOOP];
    __typeof__(((struct timerequest *)0)->tr_time) tv;
    unsigned long long ts;

    if (snoop_fh == 0)
        return;
    if (packet_type != HCI_COMMAND_DATA_PACKET && packet_type != HCI_EVENT_PACKET &&
        packet_type != HCI_ACL_DATA_PACKET && packet_type != HCI_SCO_DATA_PACKET &&
        packet_type != LOG_MESSAGE_PACKET)
        return;
    if (snoop_bytes + snoop_fill > SNOOP_LIMIT)
        snoop_wrap();
    if (snoop_fh == 0)
        return;
    GetSysTime(&tv);
    ts = 0x00DCDDB30F2F8000ULL
       + 1000000ULL * ((unsigned long long)tv.tv_secs + AMIGA_TO_UNIX)
       + tv.tv_micro;
    hci_dump_setup_header_btsnoop(hdr, (uint32_t)(ts >> 32), (uint32_t)(ts & 0xFFFFFFFFULL), 0,
                                  packet_type, in, len);
    if (snoop_fill + sizeof(hdr) + len > SNOOP_BUF - 1024 && !snoop_flush())
        return;
    memcpy(&snoop_buf[snoop_fill], hdr, sizeof(hdr));
    snoop_fill += sizeof(hdr);
    memcpy(&snoop_buf[snoop_fill], data, len);
    snoop_fill += len;
    port_info.snoop_bytes = snoop_bytes + snoop_fill;
}

/* ---- hci_dump_t ---------------------------------------------------------- */

static void pd_reset(void)
{
    snoop_wrap();
}

static void pd_log_packet(uint8_t packet_type, uint8_t in, uint8_t *packet, uint16_t len)
{
    if (packet_type == HCI_COMMAND_DATA_PACKET && !in && len >= 3) {
        UWORD op = little_endian_read_16(packet, 0);

        if (op != OP_HOST_NUM_COMPLETED) {
            cmd_opcode = op;
            cmd_time = port_time_ms();
            cmd_out = TRUE;
        }
    } else if (packet_type == HCI_EVENT_PACKET && in && len >= 1 &&
               (packet[0] == HCI_EVENT_COMMAND_COMPLETE || packet[0] == HCI_EVENT_COMMAND_STATUS)) {
        cmd_out = FALSE;
    }
    snoop_append(packet_type, in, packet, len);
}

static void pd_log_message(int level, const char *format, va_list argptr)
{
    UBYTE bit, lvl;
    ULONG now;
    va_list ap2;

    switch (level) {
    case HCI_DUMP_LOG_LEVEL_ERROR: bit = PORT_BTLOG_ERROR; lvl = BTLOG_ERROR; break;
    case HCI_DUMP_LOG_LEVEL_INFO:  bit = PORT_BTLOG_INFO;  lvl = BTLOG_DEBUG; break;
    case HCI_DUMP_LOG_LEVEL_PRINT: bit = PORT_BTLOG_INFO;  lvl = BTLOG_INFO;  break;
    default:                       bit = PORT_BTLOG_DEBUG; lvl = BTLOG_DEBUG; break;
    }
    if (!(mask & bit))
        return;

    now = port_time_ms();
    if (now - rl_start >= RL_WINDOW_MS) {
        rl_start = now;
        rl_count = 0;
    }
    if (++rl_count > RL_LINES) {
        port_info.log_dropped++;
        return;
    }

    va_copy(ap2, argptr);
    if (lvl <= log_level)
        log_vwrite(lvl, BTMOD_STACK, format, argptr);
    if (snoop_fh != 0) {
        int n = vsnprintf(msg, sizeof(msg), format, ap2);

        if (n < 0)
            n = 0;
        if ((size_t)n >= sizeof(msg))
            n = sizeof(msg) - 1;
        snoop_append(LOG_MESSAGE_PACKET, 0, (const UBYTE *)msg, (UWORD)n);
    }
    va_end(ap2);
}

static const hci_dump_t port_dump = {
    pd_reset,
    pd_log_packet,
    pd_log_message,
};

const hci_dump_t *port_dump_instance(void)
{
    return &port_dump;
}

void port_dump_set_mask(UBYTE m)
{
    mask = m;
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_DEBUG, (m & PORT_BTLOG_DEBUG) != 0);
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_INFO, (m & PORT_BTLOG_INFO) != 0);
    hci_dump_enable_log_level(HCI_DUMP_LOG_LEVEL_ERROR, (m & PORT_BTLOG_ERROR) != 0);
}

ULONG port_dump_cmd_age_ms(ULONG now, UWORD *opcode)
{
    ULONG age;

    if (!cmd_out)
        return 0;
    if (opcode != NULL)
        *opcode = cmd_opcode;
    age = now - cmd_time;
    return age == 0 ? 1 : age;
}

void port_dump_cmd_reset(void)
{
    cmd_out = FALSE;
}
