/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: lifecycle, info snapshot, settings, listeners,
 * snoop control and the containment of BTstack assertions.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "common/config.h"
#include "hw/hw.h"

#include <proto/exec.h>

#include "btstack_config.h"
#include "btstack_debug.h"
#include "btstack_memory.h"
#include "hci.h"
#include "hci_transport_h4.h"
#include "port_internal.h"

#define CTX_NONE      0
#define CTX_INIT      1
#define CTX_RUN       2
#define CTX_SHUTDOWN  3

#define INIT_RUNLOOP  0x01
#define INIT_DUMP     0x02
#define INIT_TLV      0x04
#define INIT_HCI      0x08
#define INIT_SUP      0x10

struct PortInfo port_info;
hci_transport_config_uart_t port_uart_config;
ULONG port_user_max_baud;

static struct PortListener *listeners;
static jmp_buf              ctx_jmp[4];
static volatile UBYTE       jmp_ctx;
static volatile BOOL        fatal;
static BOOL                 inited;         /* port_init succeeded */
static UBYTE                init_stage;
static UWORD                realtime_nest;
static UBYTE                log_mask_setting = PORT_BTLOG_ERROR | PORT_BTLOG_INFO;

static void port_undo(void);
static void set_state_forced(UBYTE state);

/* ---- state, listeners -------------------------------------------------- */

static void set_state_forced(UBYTE state)
{
    if (port_info.state == state)
        return;
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "state %u -> %u", (unsigned)port_info.state, (unsigned)state);
    port_info.state = state;
    port_notify(PORT_NOTE_STATE, state);
}

void port_set_state(UBYTE state)
{
    /* FATAL is terminal; GAVEUP is left only by port_clear_failure(). */
    if (port_info.state == PORT_STATE_FATAL)
        return;
    if (port_info.state == PORT_STATE_GAVEUP && state != PORT_STATE_GAVEUP)
        return;
    set_state_forced(state);
}

void port_notify(UBYTE what, ULONG value)
{
    struct PortListener *l = listeners;

    while (l != NULL) {
        struct PortListener *next = l->next;
        if (l->notify != NULL)
            l->notify(what, value);
        l = next;
    }
}

void port_add_listener(struct PortListener *l)
{
    struct PortListener *p;

    for (p = listeners; p != NULL; p = p->next)
        if (p == l)
            return;
    l->next = listeners;
    listeners = l;
}

void port_remove_listener(struct PortListener *l)
{
    struct PortListener **pp;

    for (pp = &listeners; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == l) {
            *pp = l->next;
            l->next = NULL;
            return;
        }
    }
}

/* ---- lifecycle --------------------------------------------------------- */

static BTErr port_init_steps(void)
{
    BTErr err;
    struct Task *t = FindTask(NULL);

    if (t->tc_Node.ln_Type != NT_PROCESS)
        return BTERR_NOTREADY;

    err = port_runloop_open();
    if (err != BT_OK)
        return err;
    init_stage |= INIT_RUNLOOP;

    btstack_memory_init();
    btstack_run_loop_init(port_runloop_instance());

    hci_dump_init(port_dump_instance());
    port_dump_set_mask(log_mask_setting);
    init_stage |= INIT_DUMP;

    err = port_tlv_open();
    if (err != BT_OK)
        return err;
    init_stage |= INIT_TLV;
    btstack_tlv_set_instance(port_tlv_instance(), port_tlv_context());

    port_chipset_reset();
    port_info.baud_preflight_max = port_uart_preflight();

    memset(&port_uart_config, 0, sizeof(port_uart_config));
    port_uart_config.type          = HCI_TRANSPORT_CONFIG_UART;
    port_uart_config.baudrate_init = 115200;
    port_uart_config.baudrate_main = 0;     /* chosen after Read_Local_Version */
    port_uart_config.flowcontrol   = BTSTACK_UART_FLOWCONTROL_ON;
    port_uart_config.device_name   = NULL;
    port_uart_config.parity        = BTSTACK_UART_PARITY_OFF;

    hci_init(hci_transport_h4_instance_for_uart(port_uart_instance()), &port_uart_config);
    init_stage |= INIT_HCI;
    hci_set_chipset(port_chipset_instance());
    hci_set_control(port_control_instance());

    port_chipset_prepare_addr();

    err = port_sup_init();
    if (err != BT_OK)
        return err;
    init_stage |= INIT_SUP;
    return BT_OK;
}

BTErr port_init(void)
{
    BTErr err;
    static char snoop_keep[PORT_PATH_LEN];   /* set by port_set_snoop_path() before port_init() */

    if (inited)
        return BT_OK;

    memcpy(snoop_keep, port_info.snoop_path, sizeof(snoop_keep));
    memset(&port_info, 0, sizeof(port_info));
    memcpy(port_info.snoop_path, snoop_keep, sizeof(snoop_keep));
    port_info.sco_route_status = -1;
    port_info.stack_size = BT_TASK_STACK;
    port_info.baud_init = 115200;
    port_info.state = PORT_STATE_OFF;
    init_stage = 0;
    fatal = FALSE;
    if (port_info.snoop_path[0] == '\0')
        strcpy(port_info.snoop_path, BT_SNOOP_DEFAULT);

    jmp_ctx = CTX_INIT;
    if (setjmp(ctx_jmp[CTX_INIT]) == 0)
        err = port_init_steps();
    else
        err = BTERR_HWFAIL;
    jmp_ctx = CTX_NONE;

    if (err != BT_OK) {
        port_undo();
        return err;
    }
    inited = TRUE;
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "port ready, UART preflight max %lu baud",
           (unsigned long)port_info.baud_preflight_max);
    return BT_OK;
}

void port_run(void)
{
    if (!inited)
        return;
    if (fatal) {
        port_runloop_degraded();
        return;
    }
    jmp_ctx = CTX_RUN;
    if (setjmp(ctx_jmp[CTX_RUN]) != 0) {
        jmp_ctx = CTX_NONE;
        port_runloop_degraded();
        return;
    }
    port_runloop_execute();
    jmp_ctx = CTX_NONE;
}

static void port_undo(void)
{
    if (init_stage & INIT_SUP) {
        if (!fatal)
            port_sup_shutdown();
        init_stage &= ~INIT_SUP;
    }
    if ((init_stage & INIT_HCI) && !fatal)
        hci_close();
    init_stage &= ~INIT_HCI;
    port_dump_snoop_close();
    if (init_stage & INIT_TLV) {
        port_tlv_close();
        init_stage &= ~INIT_TLV;
    }
    if (init_stage & INIT_DUMP)
        init_stage &= ~INIT_DUMP;
    if (init_stage & INIT_RUNLOOP) {
        btstack_run_loop_deinit();
        port_runloop_close();
        init_stage &= ~INIT_RUNLOOP;
    }
}

void port_shutdown(void)
{
    if (!inited && init_stage == 0)
        return;
    jmp_ctx = CTX_SHUTDOWN;
    if (setjmp(ctx_jmp[CTX_SHUTDOWN]) == 0)
        port_undo();
    else {
        /* An assertion inside hci_close(): BTstack is not touched again. */
        init_stage &= ~(INIT_SUP | INIT_HCI);
        port_undo();
    }
    jmp_ctx = CTX_NONE;
    inited = FALSE;
    listeners = NULL;
}

/* ---- info -------------------------------------------------------------- */

void port_get_info(struct PortInfo *info)
{
    if (port_is_bt_task()) {
        port_info.uptime_ms = port_time_ms();
        port_info.stack_used_max = task_stack_used();
    }
    Forbid();
    *info = port_info;
    Permit();
}

UBYTE port_get_state(void)
{
    return port_info.state;
}

/* ---- settings ---------------------------------------------------------- */

void port_set_max_baud(ULONG baud)
{
    port_user_max_baud = baud;
}

BTErr port_set_firmware_path(const char *path)
{
    if (path == NULL)
        path = "";
    if (strlen(path) >= PORT_PATH_LEN)
        return BTERR_BADPARAM;
    port_chipset_set_path(path);
    return BT_OK;
}

void port_set_btstack_log(UBYTE mask)
{
    log_mask_setting = mask;
    port_dump_set_mask(mask);
}

void port_set_realtime(BOOL on)
{
    if (on) {
        if (realtime_nest++ == 0)
            hw_set_realtime(TRUE);
    } else if (realtime_nest > 0) {
        if (--realtime_nest == 0)
            hw_set_realtime(FALSE);
    }
}

/* ---- snoop ------------------------------------------------------------- */

void port_snoop(BOOL on)
{
    if (on) {
        BTErr err = port_dump_snoop_open(port_info.snoop_path);

        if (err != BT_OK)
            BT_LOG(BTLOG_ERROR, BTMOD_PORT, "snoop: cannot open %s (%s)",
                   port_info.snoop_path, err_name(err));
    } else {
        port_dump_snoop_close();
    }
}

BTErr port_set_snoop_path(const char *path)
{
    BOOL was_on = port_info.snoop_on;

    if (path == NULL || path[0] == '\0')
        path = BT_SNOOP_DEFAULT;
    if (strlen(path) >= PORT_PATH_LEN)
        return BTERR_BADPARAM;
    if (strcmp(path, port_info.snoop_path) == 0)
        return BT_OK;
    strcpy(port_info.snoop_path, path);
    if (was_on) {
        port_dump_snoop_close();
        port_snoop(TRUE);
    }
    return BT_OK;
}

/* ---- assertions -------------------------------------------------------- */

void port_fatal(const char *file, UWORD line)
{
    UBYTE ctx = jmp_ctx;
    static char text[64];

    BT_LOG(BTLOG_ERROR, BTMOD_STACK, "BTstack assert %s:%u", file, (unsigned)line);
    port_dump_flush();
    fatal = TRUE;
    port_info.last_fault = PORT_FAULT_ASSERT;
    port_info.last_fault_code = 0;
    port_info.faults++;
    if (port_info.state != PORT_STATE_FATAL) {
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "state %u -> %u", (unsigned)port_info.state,
               (unsigned)PORT_STATE_FATAL);
        port_info.state = PORT_STATE_FATAL;     /* listeners are not called: they may call BTstack */
    }

    if (ctx == CTX_INIT || ctx == CTX_SHUTDOWN)
        longjmp(ctx_jmp[ctx], 1);

    snprintf(text, sizeof(text), "BTstack assert %s:%u", file, (unsigned)line);
    hw_uart_close();
    if (inited)
        dev_report_fatal(BTMOD_PORT, BTERR_HWFAIL, text);

    if (ctx == CTX_RUN)
        longjmp(ctx_jmp[CTX_RUN], 1);

    /* Outside port_run() (for example inside core_init()): there is no frame
       to return to. Serve the signal sources until port_stop(), then wait
       forever; the system needs a restart of the stack anyway. */
    port_runloop_degraded();
    for (;;)
        Wait(0);
}

void btstack_assert_failed(const char *file, uint16_t line_nr)
{
    port_fatal(file, line_nr);
    for (;;)
        ;   /* port_fatal() does not return */
}

void port_force_recovery(void)
{
    port_sup_fault(PORT_FAULT_USER, 0);
}

void port_clear_failure(void)
{
    port_control_clear_failure();
    if (port_info.state == PORT_STATE_GAVEUP)
        set_state_forced(PORT_STATE_OFF);
}
