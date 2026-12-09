/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Font-sensitive sizes for the preferences windows. */

#include <exec/types.h>
#include <graphics/gfxbase.h>
#include <graphics/text.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/graphics.h>

#include "prefs.h"

struct Layout lay;

extern struct GfxBase *GfxBase;

void lay_init(struct Screen *screen)
{
    struct TextFont *fixed = GfxBase->DefaultFont;
    struct RastPort *rp = &screen->RastPort;

    lay.lay_FontW = rp->TxWidth ? rp->TxWidth : 8;
    lay.lay_FontH = rp->TxHeight ? rp->TxHeight : 8;
    lay.lay_FixedW = fixed ? fixed->tf_XSize : 8;
    lay.lay_FixedH = fixed ? fixed->tf_YSize : 8;
    lay.lay_BarH = (UWORD)(screen->WBorTop + screen->Font->ta_YSize + 1);
    lay.lay_BorderL = screen->WBorLeft;
    lay.lay_BorderR = screen->WBorRight;
    lay.lay_BorderB = screen->WBorBottom;
    lay.lay_GapX = lay.lay_FontW;
    lay.lay_GapY = (UWORD)(lay.lay_FontH / 2 + 2);
    lay.lay_ButtonH = (UWORD)(lay.lay_FontH + 6);
}

UWORD lay_x(UWORD cols)  { return (UWORD)(cols * lay.lay_FontW); }
UWORD lay_y(UWORD rows)  { return (UWORD)(rows * lay.lay_FontH); }
UWORD lay_fx(UWORD cols) { return (UWORD)(cols * lay.lay_FixedW); }
UWORD lay_fy(UWORD rows) { return (UWORD)(rows * lay.lay_FixedH); }

UWORD lay_text_w(CONST_STRPTR label)
{
    UWORD n = 0;

    while (label[n])
        n++;
    if (prefs.ps_Screen)
        return (UWORD)TextLength(&prefs.ps_Screen->RastPort, (STRPTR)label, n);
    return (UWORD)(n * lay.lay_FontW);
}

UWORD lay_button_w(CONST_STRPTR label)
{
    return (UWORD)(lay_text_w(label) + 2 * lay.lay_FontW + 4);
}
