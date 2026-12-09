/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_HID_H
#define BT_HID_H

#include <exec/types.h>

#include "common/errors.h"
#include "device/dispatch.h"

/*
 * P4 - HID and input. Package interface used by boingtooth.device (P7).
 *
 * Bluetooth HID devices (classic HID host and HID over GATT) become AmigaOS
 * input: keyboards and mice are injected into input.device, gamepads are
 * published as BoingTooth pad slots (BTCMD_PADREAD) and, if enabled, served
 * through a lowlevel.library ReadJoyPort() patch.
 *
 * Everything runs on the BT task, except the two quick-safe paths documented
 * in pad.h (the PADREAD handler and the ReadJoyPort patch).
 *
 * Command table: hid_dev_handlers[] is declared in device/dispatch.h. It
 * holds BTCMD_PADREAD (DHF_QUICK) and BTCMD_PADPATCH, and ends with { 0 }.
 */

/*
 * Opens input.device and timer.device, clears the pad slots, initialises
 * BTstack's hid_host, hids_host and the Device Information client, and
 * registers the "HID" (BTPROFB_HID) and "HOGP" (BTPROFB_HOGP) profiles with
 * P3. P7 calls it once, after core_init(). Fails with BTERR_OPENFAIL if
 * input.device cannot be opened (HID without injection is useless); a missing
 * lowlevel.library only disables the ReadJoyPort patch.
 */
BTErr hid_init(void);

/*
 * Releases every pressed key and button, disconnects the HID links without
 * waiting for their close events, removes the ReadJoyPort patch (or leaves it
 * as a pass-through, see hid_can_unload()) and closes input.device.
 */
void  hid_shutdown(void);

/*
 * Re-reads cfg_get() and applies it: bc_RebootKeys, bc_MouseSpeed,
 * bc_KeyRepeat, bc_PadPatch, bc_PadSlotPort[], bc_PadPortMode[]. Per-device
 * settings (BTDeviceConfig) of connected devices are re-read too.
 */
void  hid_config_changed(void);

/*
 * FALSE while the ReadJoyPort patch cannot be taken out of lowlevel.library's
 * vector (somebody patched on top of it): the patch code lives in the
 * device's segment, so P7 must refuse to expunge the device.
 */
BOOL  hid_can_unload(void);

#endif /* BT_HID_H */
