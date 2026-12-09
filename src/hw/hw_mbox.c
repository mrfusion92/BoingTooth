/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * Firmware property tags over mailbox.resource. Everything goes through
 * MB_RawCommand() so that the status word of each tag can be checked:
 * MB_SetGPIOState() adds 128 itself and returns only the state echo.
 * MB_RawCommand() takes a semaphore: task context only.
 */

#define __NOLIBBASE__
#include <proto/exec.h>
#include <proto/mailbox.h>

#include "hw_private.h"

static APTR MailboxBase;

#define MB_MAX_VALUES   6
#define MB_BUF_WORDS    (6 + MB_MAX_VALUES)

/* One tag. val[0 .. n_in-1] are the request words; n_buf is the size of the
   value buffer in words (at least n_in); on success val[0 .. n_buf-1] hold the
   response. Host byte order in and out: mailbox.resource converts. */
static BOOL hw_mbox_tag(ULONG tag, ULONG *val, UWORD n_in, UWORD n_buf)
{
    ULONG buf[MB_BUF_WORDS];
    UWORD i;

    if (MailboxBase == NULL || n_buf > MB_MAX_VALUES || n_in > n_buf)
        return FALSE;

    buf[0] = (ULONG)(6 + n_buf) * 4UL;      /* buffer size: header, tag, values, end tag */
    buf[1] = MB_REQUEST;
    buf[2] = tag;
    buf[3] = (ULONG)n_buf * 4UL;            /* value buffer size */
    buf[4] = 0;                             /* request: no data */
    for (i = 0; i < n_buf; i++)
        buf[5 + i] = (i < n_in) ? val[i] : 0;
    buf[5 + n_buf] = 0;                     /* end tag */

    MB_RawCommand(buf);

    if (buf[0] == MB_ERROR_PARSE || buf[1] != MB_RESPONSE_OK || !(buf[4] & MB_TAG_RESPONSE))
        return FALSE;

    for (i = 0; i < n_buf; i++)
        val[i] = buf[5 + i];

    return TRUE;
}

BOOL hw_mbox_open(void)
{
    if (hw.mb_base == NULL)
        hw.mb_base = OpenResource((CONST_STRPTR)"mailbox.resource");

    MailboxBase = hw.mb_base;
    return MailboxBase != NULL;
}

void hw_mbox_close(void)
{
    /* Resources are not closed */
    MailboxBase = NULL;
    hw.mb_base = NULL;
}

BOOL hw_mbox_get_revision(ULONG *rev)
{
    ULONG v[1] = { 0 };

    if (!hw_mbox_tag(MBTAG_GET_BOARD_REVISION, v, 0, 1))
        return FALSE;

    *rev = v[0];
    return TRUE;
}

BOOL hw_mbox_get_mac(UBYTE mac[6])
{
    ULONG v[2] = { 0, 0 };

    if (!hw_mbox_tag(MBTAG_GET_BOARD_MAC, v, 0, 2))
        return FALSE;

    /* Six bytes in network order, packed into two little endian words */
    mac[0] = (UBYTE)(v[0]);
    mac[1] = (UBYTE)(v[0] >> 8);
    mac[2] = (UBYTE)(v[0] >> 16);
    mac[3] = (UBYTE)(v[0] >> 24);
    mac[4] = (UBYTE)(v[1]);
    mac[5] = (UBYTE)(v[1] >> 8);
    return TRUE;
}

BOOL hw_mbox_get_serial(ULONG *hi, ULONG *lo)
{
    ULONG v[2] = { 0, 0 };

    if (!hw_mbox_tag(MBTAG_GET_BOARD_SERIAL, v, 0, 2))
        return FALSE;

    *lo = v[0];
    *hi = v[1];
    return TRUE;
}

BOOL hw_mbox_get_clock_state(ULONG id, ULONG *state)
{
    ULONG v[2];

    v[0] = id;
    v[1] = 0;
    if (!hw_mbox_tag(MBTAG_GET_CLOCK_STATE, v, 1, 2))
        return FALSE;

    *state = v[1];
    return TRUE;
}

BOOL hw_mbox_set_clock_state(ULONG id, ULONG on)
{
    ULONG v[2];

    v[0] = id;
    v[1] = on ? MB_CLOCK_STATE_ON : 0;
    if (!hw_mbox_tag(MBTAG_SET_CLOCK_STATE, v, 2, 2))
        return FALSE;

    return (v[1] & MB_CLOCK_STATE_MISSING) == 0;
}

BOOL hw_mbox_get_clock_rate(ULONG id, ULONG *hz)
{
    ULONG v[2];

    v[0] = id;
    v[1] = 0;
    if (!hw_mbox_tag(MBTAG_GET_CLOCK_RATE, v, 1, 2))
        return FALSE;

    *hz = v[1];
    return TRUE;
}

BOOL hw_mbox_set_clock_rate(ULONG id, ULONG hz, ULONG *actual)
{
    ULONG v[3];

    v[0] = id;
    v[1] = hz;
    v[2] = 0;                               /* skip_turbo: 0 */
    if (!hw_mbox_tag(MBTAG_SET_CLOCK_RATE, v, 3, 3))
        return FALSE;

    if (actual != NULL)
        *actual = v[1];
    return TRUE;
}

BOOL hw_mbox_get_dma_channels(ULONG *mask)
{
    ULONG v[1] = { 0 };

    if (!hw_mbox_tag(MBTAG_GET_DMA_CHANNELS, v, 0, 1))
        return FALSE;

    *mask = v[0];
    return TRUE;
}

/* ---- GPIO expander (pin = 128 + offset). The first value word of every
   answer is the firmware status, 0 = OK. ---- */

BOOL hw_mbox_exp_get(UBYTE pin, ULONG *state)
{
    ULONG v[2];

    v[0] = MB_EXPANDER_BASE + pin;
    v[1] = 0;
    if (!hw_mbox_tag(MBTAG_GET_GPIO_STATE, v, 1, 2))
        return FALSE;

    if (v[0] != 0)
        return FALSE;

    *state = v[1] & 1UL;
    return TRUE;
}

/* The pin is configured as an input: make it an output with the polarity it
   has and the wanted state, as Linux does for direction_output. */
static BOOL hw_mbox_exp_set_output(UBYTE pin, ULONG state)
{
    ULONG g[5];
    ULONG s[6];

    g[0] = MB_EXPANDER_BASE + pin;
    g[1] = g[2] = g[3] = g[4] = 0;
    if (!hw_mbox_tag(MBTAG_GET_GPIO_CONFIG, g, 1, 5) || g[0] != 0)
        return FALSE;

    s[0] = MB_EXPANDER_BASE + pin;
    s[1] = MB_GPIO_DIR_OUTPUT;
    s[2] = g[2];                            /* polarity as it is */
    s[3] = 0;                               /* no termination */
    s[4] = 0;
    s[5] = state ? 1UL : 0UL;
    if (!hw_mbox_tag(MBTAG_SET_GPIO_CONFIG, s, 6, 6))
        return FALSE;

    return s[0] == 0;
}

BOOL hw_mbox_exp_set(UBYTE pin, ULONG state)
{
    ULONG v[2];
    ULONG back;

    v[0] = MB_EXPANDER_BASE + pin;
    v[1] = state ? 1UL : 0UL;
    if (hw_mbox_tag(MBTAG_SET_GPIO_STATE, v, 2, 2) && v[0] == 0)
        return TRUE;

    if (!hw_mbox_exp_set_output(pin, state))
        return FALSE;

    /* Read back: the line must show what was asked */
    return hw_mbox_exp_get(pin, &back) && back == (state ? 1UL : 0UL);
}
