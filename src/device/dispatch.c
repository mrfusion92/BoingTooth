/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Module table, command index, routing of requests to the handlers of the
 * packages, held and gated lists, aborts.
 */

#include <exec/types.h>
#include <proto/exec.h>

#include "dev.h"
#include "libc_min.h"
#include "hw/hw.h"
#include "port/port.h"
#include "core/core.h"
#include "hid/hid.h"
#include "serial/ser.h"
#include "audio/audio.h"

/* ---- module wrappers ---------------------------------------------------- */

/* P1 reads no settings: the configuration is mapped to the policy here
   (INTEGRATION G-11). */
static BTErr mod_hw_init(void)
{
    const struct BTConfig *c = cfg_get();
    const struct CfgStartOpts *so = cfg_start_opts();
    ULONG policy = HW_POLICY_DEFAULT;

    switch (c->bc_Transport) {
    case BTTRANS_POLL: policy |= HW_POLICY_NO_DMA | HW_POLICY_NO_IRQ | HW_POLICY_NO_LEGACY_IRQ; break;
    case BTTRANS_IRQ:  policy |= HW_POLICY_NO_DMA; break;
    default: break;
    }
    if (so->so_Flags & CSO_NODMA)  policy |= HW_POLICY_NO_DMA;
    if (so->so_Flags & CSO_NOIRQ)  policy |= HW_POLICY_NO_IRQ | HW_POLICY_NO_LEGACY_IRQ;
    if (so->so_Flags & CSO_NOFLOW) policy |= HW_POLICY_NO_FLOW;
    hw_set_policy(policy);
    return hw_init();
}

/* Declared in P2's port_internal.h; the START option NOPARK needs it. */
void port_uart_set_park(BOOL enable);

static BTErr mod_port_init(void)
{
    const struct BTConfig *c = cfg_get();
    const struct CfgStartOpts *so = cfg_start_opts();
    BTErr err;

    port_set_max_baud(c->bc_Baud);
    err = port_set_firmware_path(so->so_Firmware[0] ? so->so_Firmware : NULL);
    if (err != BT_OK)
        BT_LOG(BTLOG_WARN, BTMOD_DEV, "firmware path rejected: %s", err_name(err));
    err = port_set_snoop_path(c->bc_SnoopFile);
    if (err != BT_OK)
        BT_LOG(BTLOG_WARN, BTMOD_DEV, "snoop path rejected: %s", err_name(err));
    if (so->so_BtLogMask)
        port_set_btstack_log((UBYTE)so->so_BtLogMask);
    err = port_init();
    if (err != BT_OK)
        return err;
    if (so->so_Flags & CSO_NOPARK)
        port_uart_set_park(FALSE);
    if (c->bc_Snoop)
        port_snoop(TRUE);
    return BT_OK;
}

static void mod_port_shutdown(void)
{
    port_shutdown();
}

/* ---- module table (DEVM_* order) ----------------------------------------- */

static const struct DevModule modules[DEVM_COUNT] = {
    /* DEVM_DEV    */ { "dev",    BTMOD_DEV,  1, 0, ctrl_init, ctrl_shutdown,
                        dev_ctrl_handlers, ctrl_config_changed, evq_opener_gone },
    /* DEVM_HW     */ { "hw",     BTMOD_HW,   1, 0, mod_hw_init, hw_shutdown,
                        NULL, NULL, NULL },
    /* DEVM_PORT   */ { "port",   BTMOD_PORT, 1, 0, mod_port_init, mod_port_shutdown,
                        NULL, NULL, NULL },
    /* DEVM_CORE   */ { "core",   BTMOD_CORE, 1, 0, core_init, core_shutdown,
                        core_dev_handlers, core_config_changed, core_opener_gone },
    /* DEVM_HID    */ { "hid",    BTMOD_HID,  0, 0, hid_init, hid_shutdown,
                        hid_dev_handlers, hid_config_changed, NULL },
    /* DEVM_SERIAL */ { "serial", BTMOD_SER,  0, 0, ser_init, ser_shutdown,
                        ser_dev_handlers, ser_config_changed, ser_opener_gone },
    /* DEVM_AUDIO  */ { "audio",  BTMOD_AUD,  0, 0, aud_init, aud_shutdown,
                        aud_dev_handlers, aud_config_changed, aud_opener_gone },
};

/* Start order (STUDY/DESIGN section 2): hw, port, ctrl, core, hid, ser, aud.
   Shutdown goes the other way. */
static const UBYTE init_order[DEVM_COUNT] = {
    DEVM_HW, DEVM_PORT, DEVM_DEV, DEVM_CORE, DEVM_HID, DEVM_SERIAL, DEVM_AUDIO
};

static ULONG mod_bit(UBYTE m)
{
    return 1UL << modules[m].dm_BtMod;
}

BOOL dispatch_module_up(UBYTE mod)
{
    if (mod == DEVM_DEV)
        return TRUE;
    return mod < DEVM_COUNT && (DevBase->db_ModUp & mod_bit(mod)) != 0;
}

BOOL dispatch_build(struct DevBase *db)
{
    UBYTE m;
    ULONG i;

    for (i = 0; i <= BTCMD_LAST; i++) {
        db->db_Index[i] = NULL;
        db->db_IndexMod[i] = 0;
    }
    for (m = 0; m < DEVM_COUNT; m++) {
        const struct DevHandler *h = modules[m].dm_Handlers;

        if (!h)
            continue;
        for (; h->dh_Command; h++) {
            if (h->dh_Command > BTCMD_LAST) {
                BT_LOG(BTLOG_ERROR, BTMOD_DEV, "%s: command %u out of range",
                       modules[m].dm_Name, (unsigned)h->dh_Command);
                return FALSE;
            }
            if (db->db_Index[h->dh_Command]) {
                BT_LOG(BTLOG_ERROR, BTMOD_DEV, "%s: command %u already served by %s",
                       modules[m].dm_Name, (unsigned)h->dh_Command,
                       modules[db->db_IndexMod[h->dh_Command]].dm_Name);
                return FALSE;
            }
            if (!h->dh_Fn) {
                BT_LOG(BTLOG_ERROR, BTMOD_DEV, "%s: command %u has no handler",
                       modules[m].dm_Name, (unsigned)h->dh_Command);
                return FALSE;
            }
            db->db_Index[h->dh_Command] = h;
            db->db_IndexMod[h->dh_Command] = m;
        }
    }
    return TRUE;
}

const struct DevHandler *dispatch_lookup(UWORD cmd, UBYTE *mod)
{
    if (cmd > BTCMD_LAST)
        return NULL;
    if (mod)
        *mod = DevBase->db_IndexMod[cmd];
    return DevBase->db_Index[cmd];
}

/* ---- module loops ------------------------------------------------------- */

void modules_shutdown(int from)
{
    int pos, i;

    for (pos = 0; pos < DEVM_COUNT; pos++)
        if (init_order[pos] == (UBYTE)from)
            break;
    if (pos == DEVM_COUNT)
        pos = 0;
    for (i = DEVM_COUNT - 1; i >= pos; i--) {
        UBYTE m = init_order[i];
        const struct DevModule *dm = &modules[m];

        if (!(DevBase->db_ModUp & mod_bit(m)))
            continue;
        BT_LOG(BTLOG_DEBUG, BTMOD_DEV, "shutdown %s", dm->dm_Name);
        DevBase->db_ModUp &= ~mod_bit(m);
        if (dm->dm_Shutdown)
            dm->dm_Shutdown();
    }
}

BTErr modules_init(void)
{
    int i;

    for (i = 0; i < DEVM_COUNT; i++) {
        UBYTE m = init_order[i];
        const struct DevModule *dm = &modules[m];
        BTErr err = dm->dm_Init();

        if (err == BT_OK) {
            DevBase->db_ModUp |= mod_bit(m);
            continue;
        }
        DevBase->db_ModFailed |= mod_bit(m);
        BT_LOG(BTLOG_ERROR, BTMOD_DEV, "%s failed to start: %s", dm->dm_Name, err_name(err));
        if (dm->dm_Fatal) {
            modules_shutdown(DEVM_HW);
            return err;
        }
        dev_post_error(dm->dm_BtMod, err, "%s failed to start: %s", dm->dm_Name, err_name(err));
    }
    return BT_OK;
}

void modules_config_changed(void)
{
    UBYTE m;

    for (m = 0; m < DEVM_COUNT; m++)
        if (modules[m].dm_Config && (m == DEVM_DEV || (DevBase->db_ModUp & mod_bit(m))))
            modules[m].dm_Config();
}

void modules_opener_gone(APTR opener)
{
    UBYTE m;

    for (m = 0; m < DEVM_COUNT; m++)
        if (modules[m].dm_OpenerGone && (m == DEVM_DEV || (DevBase->db_ModUp & mod_bit(m))))
            modules[m].dm_OpenerGone(opener);
}

/* ---- request completion ------------------------------------------------- */

static void set_state(struct IOBTReq *io, ULONG state)
{
    Forbid();
    io->iobt_Internal = (io->iobt_Internal & ~(ULONG)(IOBTI_STATE_MASK | IOBTI_GATED)) | state;
    Permit();
}

void dev_reply(struct IOBTReq *io, BTErr err)
{
    Forbid();
    if ((io->iobt_Internal & IOBTI_STATE_MASK) == IOBTS_HELD) {
        if (io->iobt_Internal & IOBTI_GATED) {
            Remove(&io->iobt_Req.io_Message.mn_Node);
        } else {
            Remove((struct Node *)DEV_HELD_NODE(io));
            io->iobt_Reserved[0] = io->iobt_Reserved[1] = 0;
        }
    }
    io->iobt_Internal &= ~(ULONG)(IOBTI_STATE_MASK | IOBTI_GATED | IOBTI_ABORT);
    io->iobt_BTError = err;
    io->iobt_Req.io_Error = err_to_ioerr(err);
    Permit();
    ReplyMsg(&io->iobt_Req.io_Message);
}

APTR dev_opener(const struct IOBTReq *io)
{
    return io->iobt_Private;
}

static void hold(struct IOBTReq *io, struct List *list)
{
    Forbid();
    io->iobt_Internal = (io->iobt_Internal & ~(ULONG)(IOBTI_STATE_MASK | IOBTI_GATED)) |
                        IOBTS_HELD | (list == &DevBase->db_Gate ? IOBTI_GATED : 0);
    if (list == &DevBase->db_Gate)
        AddTail(list, &io->iobt_Req.io_Message.mn_Node);
    else
        AddTail((struct List *)&DevBase->db_Held, (struct Node *)DEV_HELD_NODE(io));
    Permit();
}

/* ---- routing ------------------------------------------------------------ */

static void dispatch_one(struct IOBTReq *io)
{
    struct DevBase *db = DevBase;
    const struct DevHandler *h;
    UBYTE mod;
    LONG r;

    if (io->iobt_Internal & IOBTI_ABORT) {
        dev_reply(io, BTERR_ABORTED);
        return;
    }
    if (db->db_RunState == BTRUN_STOPPING) {
        dev_reply(io, BTERR_STOPPED);
        return;
    }
    h = dispatch_lookup(io->iobt_Req.io_Command, &mod);
    if (!h) {
        dev_reply(io, BTERR_NOCMD);
        return;
    }
    if (!dispatch_module_up(mod)) {
        dev_reply(io, BTERR_UNSUPPORTED);
        return;
    }
    if (h->dh_Flags & DHF_READY) {
        UBYTE cs = db->db_CtrlState;

        if (cs == BTCTRL_OFF) {
            struct CoreInfo ci;

            /* power-on requested but the HCI state has not moved yet */
            core_get_info(&ci);
            if (ci.power == CORE_PWR_STARTING || ci.power == CORE_PWR_RECOVERING)
                cs = BTCTRL_INITIALIZING;
        }
        if (cs == BTCTRL_INITIALIZING) {
            hold(io, &db->db_Gate);
            return;
        }
        if (cs != BTCTRL_WORKING && cs != BTCTRL_SLEEPING) {
            dev_reply(io, BTERR_NOTREADY);
            return;
        }
    }
    set_state(io, IOBTS_ACTIVE);
    r = h->dh_Fn(io);
    if (r == DEV_HELD) {
        /* A handler may complete the request before it returns DEV_HELD (A2DP:
           BTstack can call the send handler at once). Then it is already back
           at the client, which may have sent it again: never hold it. */
        Forbid();
        if ((io->iobt_Internal & IOBTI_STATE_MASK) == IOBTS_ACTIVE)
            hold(io, NULL);
        Permit();
    } else {
        dev_reply(io, (BTErr)r);
    }
}

void dispatch_port(void)
{
    struct DevBase *db = DevBase;

    for (;;) {
        struct IOBTReq *io;

        Forbid();
        io = (struct IOBTReq *)GetMsg(&db->db_Port);
        if (io)
            io->iobt_Internal = (io->iobt_Internal & ~(ULONG)IOBTI_STATE_MASK) | IOBTS_ACTIVE;
        Permit();
        if (!io)
            break;
        switch (io->iobt_Req.io_Command) {
        case DEVCMD_CLOSE:
            dispatch_close_opener(io);
            break;
        case DEVCMD_STOP: {
            BOOL busy;

            Forbid();
            busy = !IsListEmpty(&db->db_Openers) || db->db_Resident;
            Permit();
            if (busy || db->db_RunState == BTRUN_STOPPING)
                ReplyMsg(&io->iobt_Req.io_Message);
            else
                task_stop_request(io);
            break;
        }
        default:
            dispatch_one(io);
            break;
        }
    }
}

static void abort_request(struct IOBTReq *io)
{
    const struct DevHandler *h;

    Forbid();
    io->iobt_Internal &= ~(ULONG)IOBTI_ABORT;
    Permit();
    if (io->iobt_Internal & IOBTI_GATED) {
        dev_reply(io, BTERR_ABORTED);
        return;
    }
    h = dispatch_lookup(io->iobt_Req.io_Command, NULL);
    if (h && h->dh_Abort)
        h->dh_Abort(io);
    else
        dev_reply(io, BTERR_ABORTED);
}

void dispatch_ctl(void)
{
    struct DevBase *db = DevBase;
    ULONG flags;

    Forbid();
    flags = db->db_CtlFlags;
    db->db_CtlFlags = 0;
    Permit();

    if (flags & DCF_ABORT) {
        struct MinNode *m, *mnext;
        struct Node *n, *next;

        for (m = db->db_Held.mlh_Head; m->mln_Succ; m = mnext) {
            struct IOBTReq *io = DEV_HELD_REQ(m);

            mnext = m->mln_Succ;
            if (io->iobt_Internal & IOBTI_ABORT)
                abort_request(io);
        }
        for (n = db->db_Gate.lh_Head; n->ln_Succ; n = next) {
            struct IOBTReq *io = (struct IOBTReq *)n;

            next = n->ln_Succ;
            if (io->iobt_Internal & IOBTI_ABORT)
                abort_request(io);
        }
    }
    if (flags & DCF_CONFIG) {
        cfg_refresh();
        modules_config_changed();
    }
}

void dispatch_gate_run(UBYTE ctrl)
{
    struct DevBase *db = DevBase;
    struct Node *n;

    if (ctrl == BTCTRL_WORKING) {
        /* replay in order; a request that is held again goes to the tail of
           db_Held, not back to the gate */
        while ((n = RemHead(&db->db_Gate)) != NULL) {
            struct IOBTReq *io = (struct IOBTReq *)n;

            set_state(io, IOBTS_ACTIVE);
            dispatch_one(io);
        }
    } else if (ctrl == BTCTRL_OFF || ctrl == BTCTRL_ERROR) {
        BTErr err = db->db_RunState == BTRUN_STOPPING ? BTERR_STOPPED : BTERR_NOTREADY;

        while (!IsListEmpty(&db->db_Gate))
            dev_reply((struct IOBTReq *)db->db_Gate.lh_Head, err);
    }
}

void dispatch_flush_opener(struct DevOpener *o, BTErr err)
{
    struct DevBase *db = DevBase;
    struct Node *n, *next;

    /* queued in the port */
    Forbid();
    for (n = db->db_Port.mp_MsgList.lh_Head; n->ln_Succ; n = next) {
        struct IOBTReq *io = (struct IOBTReq *)n;

        next = n->ln_Succ;
        if (io->iobt_Private == o && io->iobt_Req.io_Command < DEVCMD_CLOSE &&
            io->iobt_Req.io_Command != BTCMD_RESIDENT) {
            Remove(n);
            io->iobt_Internal &= ~(ULONG)IOBTI_STATE_MASK;
            io->iobt_BTError = err;
            io->iobt_Req.io_Error = err_to_ioerr(err);
            ReplyMsg(&io->iobt_Req.io_Message);
        }
    }
    Permit();

    /* gated */
    for (n = db->db_Gate.lh_Head; n->ln_Succ; n = next) {
        struct IOBTReq *io = (struct IOBTReq *)n;

        next = n->ln_Succ;
        if (io->iobt_Private == o)
            dev_reply(io, err);
    }
    /* held */
    {
        struct MinNode *m, *mnext;

        for (m = db->db_Held.mlh_Head; m->mln_Succ; m = mnext) {
            struct IOBTReq *io = DEV_HELD_REQ(m);

            mnext = m->mln_Succ;
            if (io->iobt_Private == o && io->iobt_Req.io_Command != BTCMD_RESIDENT)
                abort_request(io);
        }
    }
    evq_opener_gone(o);
}

void dispatch_close_opener(struct IOBTReq *io)
{
    struct DevOpener *o = io->iobt_Private;

    dispatch_flush_opener(o, BTERR_ABORTED);
    modules_opener_gone(o);
    Forbid();
    Remove(&o->o_Node);
    Permit();
    FreeMem(o, sizeof(*o));
    io->iobt_Private = NULL;
    ReplyMsg(&io->iobt_Req.io_Message);
}

void dispatch_fail_all(BTErr err)
{
    struct DevBase *db = DevBase;
    struct Node *n, *next;
    struct IOBTReq *io;

    /* messages still in the port */
    for (;;) {
        Forbid();
        io = (struct IOBTReq *)GetMsg(&db->db_Port);
        Permit();
        if (!io)
            break;
        if (io->iobt_Req.io_Command == DEVCMD_CLOSE) {
            dispatch_close_opener(io);
        } else if (io->iobt_Req.io_Command == DEVCMD_STOP) {
            ReplyMsg(&io->iobt_Req.io_Message);
        } else if (db->db_Restart && io->iobt_Req.io_Command == BTCMD_RESIDENT &&
                   io->iobt_Req.io_Length == 1) {
            /* served by the restarted stack: put it back */
            PutMsg(&db->db_Port, &io->iobt_Req.io_Message);
        } else {
            io->iobt_Internal &= ~(ULONG)IOBTI_STATE_MASK;
            io->iobt_BTError = err;
            io->iobt_Req.io_Error = err_to_ioerr(err);
            ReplyMsg(&io->iobt_Req.io_Message);
        }
    }
    for (n = db->db_Gate.lh_Head; n->ln_Succ; n = next) {
        next = n->ln_Succ;
        dev_reply((struct IOBTReq *)n, err);
    }
    /* held: abort hook first, then reply directly what is left */
    {
        struct MinNode *m, *mnext;

        for (m = db->db_Held.mlh_Head; m->mln_Succ; m = mnext) {
            mnext = m->mln_Succ;
            abort_request(DEV_HELD_REQ(m));
        }
        while (db->db_Held.mlh_Head->mln_Succ != NULL)
            dev_reply(DEV_HELD_REQ(db->db_Held.mlh_Head), err);
    }
}
