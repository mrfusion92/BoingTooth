/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Clocks: the 32.768 kHz low-power oscillator the chip needs on GPIO 43
 * (GPCLK2 of CPRMAN) and the PL011 reference clock (mailbox clock 2), plus the
 * baud divisor arithmetic (design P1-hardware.md sections 9 and 10).
 */

#include "hw_private.h"

#define LPO_WAIT_US     1000

static BOOL hw_cm_wait_busy(BOOL want)
{
    ULONG start = hw_time_us();

    while ((ULONG)(hw_time_us() - start) < LPO_WAIT_US)
        if (((rd32le(HW_CM_REG(CM_GP2CTL)) & CM_CTL_BUSY) != 0) == want)
            return TRUE;

    return ((rd32le(HW_CM_REG(CM_GP2CTL)) & CM_CTL_BUSY) != 0) == want;
}

/* Read-only: HW_LPO_RUNNING if GPCLK2 is enabled and busy and GPIO 43 carries
   it, HW_LPO_NOT_NEEDED if the model has no LPO, else HW_LPO_UNCHECKED (not
   running). */
UBYTE hw_lpo_check(void)
{
    ULONG ctl;

    if (!hw.plat.lpo_needed)
        return HW_LPO_NOT_NEEDED;

    if (hw.plat.cprman_cpu == 0)
        return HW_LPO_UNCHECKED;

    ctl = rd32le(HW_CM_REG(CM_GP2CTL));
    if ((ctl & CM_CTL_ENAB) && (ctl & CM_CTL_BUSY) && hw_gpio_get_function(HW_PIN_LPO) == GPIO_FSEL_ALT0)
        return HW_LPO_RUNNING;

    return HW_LPO_UNCHECKED;
}

BTErr hw_lpo_ensure(void)
{
    ULONG ctl, div, osc, div4096, divi, divf;
    BOOL busy;
    UBYTE pin, pull;

    if (!(hw.flags & HWF_INIT))
        return BTERR_NOTREADY;

    if (!hw.plat.lpo_needed)
    {
        hw.lpo_state = HW_LPO_NOT_NEEDED;
        return BT_OK;
    }

    if (hw.plat.cprman_cpu == 0)
    {
        hw.lpo_state = HW_LPO_FAILED;
        HW_LOG(BTLOG_WARN, "LPO: no CPRMAN address");
        return BT_OK;
    }

    ctl = rd32le(HW_CM_REG(CM_GP2CTL));
    div = rd32le(HW_CM_REG(CM_GP2DIV));
    HW_LOG(BTLOG_DEBUG, "LPO: GP2CTL %08lx GP2DIV %08lx GPIO43 fsel %u", (unsigned long)ctl,
           (unsigned long)div, (unsigned)hw_gpio_get_function(HW_PIN_LPO));

    /* Running: leave it alone, other software may rely on it */
    if (hw_lpo_check() == HW_LPO_RUNNING)
    {
        if ((ctl & CM_CTL_SRC_MASK) == CM_CTL_SRC_OSC && hw.plat.osc_hz != 0)
        {
            unsigned long long d4096 = (unsigned long long)CM_DIV_DIVI_GET(div) * 4096ULL + CM_DIV_DIVF_GET(div);

            if (d4096 != 0)
            {
                ULONG hz = (ULONG)(((unsigned long long)hw.plat.osc_hz * 4096ULL) / d4096);

                if (hz < HW_LPO_HZ - HW_LPO_HZ / 100 || hz > HW_LPO_HZ + HW_LPO_HZ / 100)
                    HW_LOG(BTLOG_WARN, "LPO: running at %lu Hz, expected %lu", (unsigned long)hz,
                           (unsigned long)HW_LPO_HZ);
            }
        }

        hw.lpo_state = HW_LPO_RUNNING;
        return BT_OK;
    }

    /* Program: oscillator / (osc / 32768), as a 12.12 fixed point divider.
       osc * 4096 / 32768 = osc / 8: 19.2 MHz gives 585.9375, 54 MHz gives
       1647.949, both exact for 32768 Hz. */
    osc = hw.plat.osc_hz;
    if (osc == 0)
        osc = (hw.plat.soc == HW_SOC_BCM2711) ? HW_OSC_HZ_2711 : HW_OSC_HZ_2837;

    div4096 = (osc + 4) / 8;
    divi = div4096 >> 12;
    divf = div4096 & 0xFFFUL;
    if (divi == 0 || divi > 0xFFF)
    {
        hw.lpo_state = HW_LPO_FAILED;
        HW_LOG(BTLOG_WARN, "LPO: oscillator %lu Hz out of range", (unsigned long)osc);
        return BT_OK;
    }

    /* 1. Stop and wait for BUSY to drop; KILL once if it does not */
    wr32le(HW_CM_REG(CM_GP2CTL), CM_PASSWD | (ctl & CM_CTL_KEEP & ~CM_CTL_ENAB));
    if (!hw_cm_wait_busy(FALSE))
    {
        wr32le(HW_CM_REG(CM_GP2CTL), CM_PASSWD | CM_CTL_KILL);
        wr32le(HW_CM_REG(CM_GP2CTL), CM_PASSWD);
        hw_cm_wait_busy(FALSE);
    }

    /* 2. Divider, 3. source and MASH, 4. enable (SRC and MASH never change
       together with ENAB, nor while BUSY) */
    wr32le(HW_CM_REG(CM_GP2DIV), CM_PASSWD | CM_DIV_DIVI(divi) | CM_DIV_DIVF(divf));
    wr32le(HW_CM_REG(CM_GP2CTL), CM_PASSWD | CM_CTL_MASH(1) | CM_CTL_SRC_OSC);
    hw_delay_us(10);
    wr32le(HW_CM_REG(CM_GP2CTL), CM_PASSWD | CM_CTL_MASH(1) | CM_CTL_SRC_OSC | CM_CTL_ENAB);
    busy = hw_cm_wait_busy(TRUE);

    /* 5. GPIO 43: pull and function */
    pin = HW_PIN_LPO;
    pull = (hw.plat.pins[HW_PINCFG_LPO].valid && hw.plat.pins[HW_PINCFG_LPO].pull <= GPIO_PULL_UP)
               ? hw.plat.pins[HW_PINCFG_LPO].pull
               : GPIO_PULL_NONE;
    hw_gpio_set_pulls(&pin, &pull, 1);
    hw_gpio_set_function(HW_PIN_LPO, GPIO_FSEL_ALT0);

    if (busy)
    {
        hw.lpo_state = HW_LPO_PROGRAMMED;
        HW_LOG(BTLOG_INFO, "LPO: programmed, divider %lu + %lu/4096", (unsigned long)divi, (unsigned long)divf);
    }
    else
    {
        hw.lpo_state = HW_LPO_FAILED;
        HW_LOG(BTLOG_WARN, "LPO: GPCLK2 never became busy (the chip may still answer)");
    }

    return BT_OK;
}

BOOL hw_baud_divisors(ULONG clock, ULONG baud, UWORD *ibrd, UBYTE *fbrd, ULONG *actual)
{
    ULONG div64, act, diff;

    if (clock == 0 || baud == 0 || baud > HW_BAUD_LIMIT || clock > 0x3FFFFFFFUL)
        return FALSE;

    div64 = (clock * 4UL + baud / 2) / baud;
    if ((div64 >> 6) < 1 || (div64 >> 6) > 65535UL)
        return FALSE;

    act = (clock * 4UL + div64 / 2) / div64;
    diff = (act > baud) ? act - baud : baud - act;

    if (diff > baud * HW_BAUD_TOLERANCE_PERMILLE / 1000UL)      /* baud <= 3 Mbaud: no overflow */
        return FALSE;

    if (ibrd != NULL)
        *ibrd = (UWORD)(div64 >> 6);
    if (fbrd != NULL)
        *fbrd = (UBYTE)(div64 & 63UL);
    if (actual != NULL)
        *actual = act;
    return TRUE;
}

BTErr hw_uart_clock_ensure(ULONG baud, ULONG *clock)
{
    ULONG state = 0, rate = 0, actual = 0;

    if (baud == 0 || baud > HW_BAUD_LIMIT)
        return BTERR_UNSUPPORTED;

    if (!hw_mbox_get_clock_state(MB_CLOCK_UART, &state))
        return BTERR_HWFAIL;

    if (!(state & MB_CLOCK_STATE_ON))
        if (!hw_mbox_set_clock_state(MB_CLOCK_UART, TRUE))
            return BTERR_HWFAIL;

    /* The programmed rate, not the measured one (MB_GetClockRate) */
    if (!hw_mbox_get_clock_rate(MB_CLOCK_UART, &rate))
        return BTERR_HWFAIL;

    if (hw_baud_divisors(rate, baud, NULL, NULL, NULL))
    {
        *clock = rate;
        return BT_OK;
    }

    if (!hw_mbox_set_clock_rate(MB_CLOCK_UART, HW_UART_CLOCK_TARGET, &actual))
        return BTERR_HWFAIL;

    if (!hw_mbox_get_clock_rate(MB_CLOCK_UART, &rate) || rate == 0)
        rate = actual;

    if (rate > HW_UART_CLOCK_MAX || !hw_baud_divisors(rate, baud, NULL, NULL, NULL))
        return BTERR_UNSUPPORTED;

    HW_LOG(BTLOG_INFO, "UART clock raised to %lu Hz", (unsigned long)rate);
    *clock = rate;
    return BT_OK;
}
