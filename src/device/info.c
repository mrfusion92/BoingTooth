/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* BTInfo snapshot for the quick BTCMD_GETINFO. */

#include <exec/types.h>
#include <proto/exec.h>

#include "dev.h"
#include "libc_min.h"
#include "hw/hw.h"
#include "port/port.h"
#include "core/core.h"
#include "audio/audio.h"

static void put_str(char *dst, ULONG size, const char *src)
{
    ULONG n = strlen(src);

    if (n >= size)
        n = size - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static void fill_hw(struct BTInfo *bi, const struct HWInfo *hw)
{
    UBYTE t = 0;

    if (hw->tx_mode == HW_XFER_POLL || hw->rx_mode == HW_XFER_POLL) t |= BTTRF_POLL;
    if (hw->tx_mode == HW_XFER_IRQ  || hw->rx_mode == HW_XFER_IRQ)  t |= BTTRF_IRQ;
    if (hw->tx_mode == HW_XFER_DMA) t |= BTTRF_DMA_TX;
    if (hw->rx_mode == HW_XFER_DMA) t |= BTTRF_DMA_RX;
    bi->bi_Transport = t;
    bi->bi_UartClock = hw->uart_clock;
    bi->bi_Baud = hw->baud;
    bi->bi_PowerPin = hw->power_kind == HW_PWR_NONE ? 0xFF : hw->power_pin;
    bi->bi_PowerFlags = (UBYTE)(((hw->flags & HWF_DT_POWER) ? BTPWF_FROM_DT : 0) |
                                ((hw->flags & HWF_POWER_SHARED) ? BTPWF_SHARED : 0) |
                                ((hw->flags & HWF_POWER_WAS_ON) ? BTPWF_WAS_ON : 0));
    bi->bi_DmaTx = hw->dma_tx_ch;
    bi->bi_DmaRx = hw->dma_rx_ch;
    bi->bi_Irq = hw->irq_number;
    bi->bi_PeriphBase = hw->periph_cpu;
    bi->bi_UartBase = hw->uart_cpu;
    bi->bi_RxBytes = hw->stats.rx_bytes;
    bi->bi_TxBytes = hw->stats.tx_bytes;
    bi->bi_RxErrors = hw->stats.rx_overrun + hw->stats.rx_framing +
                      hw->stats.rx_parity + hw->stats.rx_break;
    if (hw->model_name)
        put_str(bi->bi_Model, sizeof(bi->bi_Model), (const char *)hw->model_name);
}

static void fill_port(struct BTInfo *bi, const struct PortInfo *pi, const struct HWInfo *hw, BOOL have_hw)
{
    const char *fw;

    bi->bi_HciVersion = pi->hci_version;
    bi->bi_HciRevision = pi->hci_revision;
    bi->bi_LmpVersion = pi->lmp_version;
    bi->bi_LmpSubversion = pi->lmp_subversion;
    bi->bi_Manufacturer = pi->manufacturer;
    bi->bi_Snoop = pi->snoop_on;
    bi->bi_HwErrors = pi->hw_errors + pi->power_cycles;
    bi->bi_Uptime = pi->uptime_ms / 1000;
    bi->bi_TimerLateMax = pi->timer_late_max_ms;
    if (pi->baud_current)
        bi->bi_Baud = pi->baud_current;
    memcpy(bi->bi_Addr, pi->bd_addr, 6);
    switch (pi->addr_source) {
    case PORT_ADDR_CHIP:
        bi->bi_AddrSource = BTADDRSRC_CHIP;
        break;
    case PORT_ADDR_SEED:
        bi->bi_AddrSource = BTADDRSRC_UNKNOWN;
        if (have_hw) {
            if (hw->bdaddr_source == HW_BDSRC_SERIAL)
                bi->bi_AddrSource = BTADDRSRC_SERIAL;
            else if (hw->bdaddr_source == HW_BDSRC_MAC || hw->bdaddr_source == HW_BDSRC_DT)
                bi->bi_AddrSource = BTADDRSRC_MAC;
        }
        break;
    default:
        bi->bi_AddrSource = BTADDRSRC_UNKNOWN;
        break;
    }
    if (pi->fw_status == PORT_FW_LOADED) {
        fw = strrchr(pi->fw_path, '/');
        if (!fw)
            fw = strrchr(pi->fw_path, ':');
        fw = fw ? fw + 1 : pi->fw_path;
        put_str(bi->bi_Firmware, sizeof(bi->bi_Firmware), fw);
    } else {
        bi->bi_Firmware[0] = 0;
    }
}

void info_refresh(void)
{
    struct DevBase *db = DevBase;
    struct BTInfo bi;
    const struct BTConfig *cfg = cfg_get();

    Forbid();
    bi = db->db_Info;
    Permit();

    bi.bi_Version = BTINFO_VERSION;
    bi.bi_Size = sizeof(bi);
    bi.bi_DevVersion = db->db_Device.dd_Library.lib_Version;
    bi.bi_DevRevision = db->db_Device.dd_Library.lib_Revision;
    bi.bi_RunState = db->db_RunState;
    bi.bi_CtrlState = db->db_CtrlState;
    bi.bi_MaxConnections = BT_MAX_CONNECTIONS;
    bi.bi_LogLevel = log_get_level();
    bi.bi_ModulesUp = db->db_ModUp;
    bi.bi_ModulesFailed = db->db_ModFailed;
    bi.bi_LastError = db->db_LastError;
    bi.bi_StackUsed = task_stack_used();
    bi.bi_StackSize = BT_TASK_STACK;
    bi.bi_TimerLateMax = 0;
    bi.bi_AudState = 0;
    bi.bi_AudRate = 0;
    bi.bi_AudLoss = 0;
    if (bi.bi_Name[0] == 0)
        put_str(bi.bi_Name, sizeof(bi.bi_Name), cfg->bc_Name);

    {
        struct HWInfo hw;
        struct PortInfo pi;
        BOOL have_hw = dispatch_module_up(DEVM_HW);

        memset(&hw, 0, sizeof(hw));

        if (have_hw) {
            hw_get_info(&hw);
            fill_hw(&bi, &hw);
        }
        if (dispatch_module_up(DEVM_PORT)) {
            port_get_info(&pi);
            fill_port(&bi, &pi, &hw, have_hw);
        }
    }
    if (dispatch_module_up(DEVM_AUDIO)) {
        struct AudInfo ai;

        aud_get_info(&ai);
        bi.bi_AudState = ((ULONG)ai.a2dp_state << 24) | ((ULONG)ai.hfp_state << 16) |
                         ((ULONG)ai.codec << 8) | ai.bitpool_max;
        bi.bi_AudRate = ai.sample_rate;
        bi.bi_AudLoss = ((ai.underruns > 0xFFFF ? 0xFFFFUL : ai.underruns) << 16) |
                        (ai.drops > 0xFFFF ? 0xFFFFUL : ai.drops);
    }
    if (dispatch_module_up(DEVM_CORE)) {
        struct CoreInfo ci;

        core_get_info(&ci);
        bi.bi_ScanMode = ci.scan_mode;
        bi.bi_Connections = ci.num_links;
        bi.bi_Paired = ci.num_paired;
        if (ci.local_name[0])
            put_str(bi.bi_Name, sizeof(bi.bi_Name), ci.local_name);
        if (ci.local_addr[0] | ci.local_addr[1] | ci.local_addr[2] |
            ci.local_addr[3] | ci.local_addr[4] | ci.local_addr[5])
            memcpy(bi.bi_Addr, ci.local_addr, 6);
    }

    Forbid();
    db->db_Info = bi;
    Permit();
}

void info_copy(APTR dst, ULONG len)
{
    if (len > sizeof(struct BTInfo))
        len = sizeof(struct BTInfo);
    Forbid();
    DevBase->db_Info.bi_RunState = DevBase->db_RunState;
    DevBase->db_Info.bi_CtrlState = DevBase->db_CtrlState;
    DevBase->db_Info.bi_LastError = DevBase->db_LastError;
    memcpy(dst, &DevBase->db_Info, len);
    Permit();
}
