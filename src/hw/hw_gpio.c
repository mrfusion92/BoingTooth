/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * SoC GPIO: function select, pulls (BCM2837 clocked pull and BCM2711 pull
 * registers), levels and the pin setup of the Bluetooth UART (design
 * P1-hardware.md section 7). Read-modify-write sequences run under Disable():
 * other drivers write GPFSEL3/4 too, and an interrupt or a task switch must
 * not split ours.
 */

#include <proto/exec.h>

#include "hw_private.h"

#define GPIO_MAX_PIN    57

void hw_gpio_set_function(UBYTE pin, UBYTE fsel)
{
    volatile void *reg;
    ULONG shift, v;

    if (pin > GPIO_MAX_PIN || hw.plat.gpio_cpu == 0)
        return;

    reg = HW_GPIO_REG(GPIO_GPFSEL0 + (ULONG)(pin / 10) * 4UL);
    shift = (ULONG)(pin % 10) * 3UL;

    Disable();
    v = rd32le(reg);
    v &= ~(7UL << shift);
    v |= ((ULONG)fsel & 7UL) << shift;
    wr32le(reg, v);
    Enable();
}

UBYTE hw_gpio_get_function(UBYTE pin)
{
    ULONG v;

    if (pin > GPIO_MAX_PIN || hw.plat.gpio_cpu == 0)
        return GPIO_FSEL_INPUT;

    v = rd32le(HW_GPIO_REG(GPIO_GPFSEL0 + (ULONG)(pin / 10) * 4UL));
    return (UBYTE)((v >> ((ULONG)(pin % 10) * 3UL)) & 7UL);
}

/* BCM2711: two bits per pin in GPIO_PUP_PDN_CNTRL_REGx */
static void hw_gpio_pull_2711(UBYTE pin, UBYTE pull)
{
    volatile void *reg = HW_GPIO_REG(GPIO_PUP_PDN0 + (ULONG)(pin / 16) * 4UL);
    ULONG shift = (ULONG)(pin % 16) * 2UL;
    ULONG code;

    switch (pull)
    {
        case GPIO_PULL_UP:
            code = GPIO_PUP_PDN_UP;
            break;
        case GPIO_PULL_DOWN:
            code = GPIO_PUP_PDN_DOWN;
            break;
        default:
            code = GPIO_PUP_PDN_NONE;
            break;
    }

    Disable();
    wr32le(reg, (rd32le(reg) & ~(3UL << shift)) | (code << shift));
    Enable();
}

/* BCM2837: GPPUD selects the pull, GPPUDCLKn clocks it into the pins; one pass
   per distinct pull value */
static void hw_gpio_pull_2837(const UBYTE *pins, const UBYTE *pulls, UBYTE n)
{
    UBYTE value;

    for (value = GPIO_PULL_NONE; value <= GPIO_PULL_UP; value++)
    {
        ULONG clk0 = 0, clk1 = 0;
        UBYTE i;

        for (i = 0; i < n; i++)
        {
            UBYTE pull = (pulls[i] <= GPIO_PULL_UP) ? pulls[i] : GPIO_PULL_NONE;

            if (pull != value)
                continue;

            if (pins[i] < 32)
                clk0 |= 1UL << pins[i];
            else if (pins[i] <= GPIO_MAX_PIN)
                clk1 |= 1UL << (pins[i] - 32);
        }

        if (clk0 == 0 && clk1 == 0)
            continue;

        Disable();
        wr32le(HW_GPIO_REG(GPIO_GPPUD), value);
        hw_delay_us(HW_GPIO_PULL_WAIT_US);
        if (clk0 != 0)
            wr32le(HW_GPIO_REG(GPIO_GPPUDCLK0), clk0);
        if (clk1 != 0)
            wr32le(HW_GPIO_REG(GPIO_GPPUDCLK1), clk1);
        hw_delay_us(HW_GPIO_PULL_WAIT_US);
        wr32le(HW_GPIO_REG(GPIO_GPPUD), 0);
        wr32le(HW_GPIO_REG(GPIO_GPPUDCLK0), 0);
        wr32le(HW_GPIO_REG(GPIO_GPPUDCLK1), 0);
        Enable();
    }
}

void hw_gpio_set_pulls(const UBYTE *pins, const UBYTE *pulls, UBYTE n)
{
    UBYTE i;

    if (hw.plat.gpio_cpu == 0)
        return;

    if (hw.plat.soc == HW_SOC_BCM2711)
    {
        for (i = 0; i < n; i++)
            if (pins[i] <= GPIO_MAX_PIN)
                hw_gpio_pull_2711(pins[i], pulls[i]);
    }
    else
        hw_gpio_pull_2837(pins, pulls, n);
}

void hw_gpio_write(UBYTE pin, BOOL high)
{
    ULONG off;

    if (pin > GPIO_MAX_PIN || hw.plat.gpio_cpu == 0)
        return;

    off = (pin < 32) ? (high ? GPIO_GPSET0 : GPIO_GPCLR0) : (high ? GPIO_GPSET1 : GPIO_GPCLR1);
    wr32le(HW_GPIO_REG(off), 1UL << (pin & 31));
}

BOOL hw_gpio_read(UBYTE pin)
{
    ULONG v;

    if (pin > GPIO_MAX_PIN || hw.plat.gpio_cpu == 0)
        return FALSE;

    v = rd32le(HW_GPIO_REG((pin < 32) ? GPIO_GPLEV0 : GPIO_GPLEV1));
    return (v >> (pin & 31)) & 1UL ? TRUE : FALSE;
}

/* Pull of one UART pin: the device tree wins, else the board default */
static UBYTE hw_gpio_uart_pull(UBYTE idx, UBYTE dflt)
{
    const struct HWPinCfg *c = &hw.plat.pins[idx];

    return (c->valid && c->pull <= GPIO_PULL_UP) ? c->pull : dflt;
}

void hw_gpio_setup_uart(BOOL flow)
{
    UBYTE pins[4];
    UBYTE pulls[4];
    UBYTE n = 0;
    UBYTE i;

    if (flow)
    {
        pins[n] = HW_PIN_CTS;
        pulls[n++] = hw_gpio_uart_pull(HW_PINCFG_CTS, GPIO_PULL_UP);
        pins[n] = HW_PIN_RTS;
        pulls[n++] = hw_gpio_uart_pull(HW_PINCFG_RTS, GPIO_PULL_NONE);
    }

    pins[n] = HW_PIN_TXD;
    pulls[n++] = hw_gpio_uart_pull(HW_PINCFG_TXD, GPIO_PULL_NONE);
    pins[n] = HW_PIN_RXD;
    pulls[n++] = hw_gpio_uart_pull(HW_PINCFG_RXD, GPIO_PULL_UP);

    /* Pulls first, then the functions: no pin floats as an ALT3 input */
    hw_gpio_set_pulls(pins, pulls, n);

    for (i = 0; i < n; i++)
        hw_gpio_set_function(pins[i], GPIO_FSEL_ALT3);
}

void hw_gpio_isolate_tx(BOOL isolate)
{
    if (isolate)
    {
        /* Idle (mark) level on TXD and RTS deasserted, as plain outputs: the
           loopback test then reaches nothing on the board */
        hw_gpio_write(HW_PIN_TXD, TRUE);
        hw_gpio_set_function(HW_PIN_TXD, GPIO_FSEL_OUTPUT);

        if (hw.plat.flow_wired && hw.flow_active)
        {
            hw_gpio_write(HW_PIN_RTS, TRUE);
            hw_gpio_set_function(HW_PIN_RTS, GPIO_FSEL_OUTPUT);
        }
    }
    else
    {
        hw_gpio_set_function(HW_PIN_TXD, GPIO_FSEL_ALT3);

        if (hw.plat.flow_wired && hw.flow_active)
            hw_gpio_set_function(HW_PIN_RTS, GPIO_FSEL_ALT3);
    }
}
