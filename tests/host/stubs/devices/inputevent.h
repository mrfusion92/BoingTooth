/* The input.device constants src/input/inp_keyboard.c uses (AmigaOS values). */
#ifndef HOST_INPUTEVENT_H
#define HOST_INPUTEVENT_H
#include "amiga_host.h"
#define IECLASS_RAWKEY           0x01
#define IECODE_UP_PREFIX         0x80
#define IEQUALIFIER_LSHIFT       0x0001
#define IEQUALIFIER_RSHIFT       0x0002
#define IEQUALIFIER_CAPSLOCK     0x0004
#define IEQUALIFIER_CONTROL      0x0008
#define IEQUALIFIER_LALT         0x0010
#define IEQUALIFIER_RALT         0x0020
#define IEQUALIFIER_LCOMMAND     0x0040
#define IEQUALIFIER_RCOMMAND     0x0080
#define IEQUALIFIER_NUMERICPAD   0x0100
#define IEQUALIFIER_REPEAT       0x0200
#endif
