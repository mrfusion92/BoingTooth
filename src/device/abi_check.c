/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */
/* Compile-time checks of the public structure sizes and field offsets. */

#include <stddef.h>

#include "common/compiler.h"
#include <devices/boingtooth.h>

STATIC_ASSERT(sizeof(struct IOBTReq) == 96, iobtreq_size);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Addr) == 48, iobt_addr);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Handle) == 56, iobt_handle);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Arg1) == 60, iobt_arg1);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Arg2) == 64, iobt_arg2);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_EventMask) == 68, iobt_evmask);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_BTError) == 72, iobt_bterr);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Private) == 76, iobt_private);
STATIC_ASSERT(offsetof(struct IOBTReq, iobt_Internal) == 80, iobt_internal);

STATIC_ASSERT(sizeof(struct BTEvent) == 96, btevent_size);
STATIC_ASSERT(offsetof(struct BTEvent, be_U) == 28, btevent_union);

STATIC_ASSERT(sizeof(struct BTInfo) == 256, btinfo_size);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Addr) == 20, bi_addr);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Irq) == 32, bi_irq);
STATIC_ASSERT(offsetof(struct BTInfo, bi_PeriphBase) == 44, bi_periph);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Paired) == 52, bi_paired);
STATIC_ASSERT(offsetof(struct BTInfo, bi_ModulesUp) == 56, bi_modup);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Model) == 96, bi_model);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Firmware) == 144, bi_firmware);
STATIC_ASSERT(offsetof(struct BTInfo, bi_Name) == 176, bi_name);

STATIC_ASSERT(sizeof(struct BTConfig) == 256, btconfig_size);
STATIC_ASSERT(offsetof(struct BTConfig, bc_Name) == 4, bc_name);
STATIC_ASSERT(offsetof(struct BTConfig, bc_ScanMode) == 68, bc_scan);
STATIC_ASSERT(offsetof(struct BTConfig, bc_Baud) == 84, bc_baud);
STATIC_ASSERT(offsetof(struct BTConfig, bc_SnoopFile) == 88, bc_snoopfile);
STATIC_ASSERT(offsetof(struct BTConfig, bc_PadSlotPort) == 196, bc_padslot);
STATIC_ASSERT(offsetof(struct BTConfig, bc_KeyRepeat) == 204, bc_keyrepeat);
STATIC_ASSERT(offsetof(struct BTConfig, bc_Reserved) == 208, bc_reserved);

STATIC_ASSERT(sizeof(struct BTDeviceConfig) == 32, btdevcfg_size);
STATIC_ASSERT(sizeof(struct BTDeviceInfo) == 128, btdevinfo_size);
STATIC_ASSERT(offsetof(struct BTDeviceInfo, bd_Name) == 28, bd_name);
STATIC_ASSERT(offsetof(struct BTDeviceInfo, bd_Config) == 92, bd_config);
STATIC_ASSERT(offsetof(struct BTDeviceInfo, bd_Signal) == 124, bd_signal);
STATIC_ASSERT(sizeof(struct BTPadState) == 80, btpad_size);
STATIC_ASSERT(offsetof(struct BTPadState, ps_Name) == 40, ps_name);
STATIC_ASSERT(sizeof(struct BTPadPatch) == 16, btpatch_size);
STATIC_ASSERT(sizeof(struct BTRfcOpen) == 72, btrfcopen_size);
STATIC_ASSERT(sizeof(struct BTRfcPortCfg) == 8, btrfcport_size);
STATIC_ASSERT(sizeof(struct BTRfcParams) == 52, btrfcparams_size);
STATIC_ASSERT(sizeof(struct BTStreamParams) == 40, btstream_size);
STATIC_ASSERT(sizeof(struct BTAudioChunk) == BTCHUNK_HDRSIZE, btchunk_size);
STATIC_ASSERT(sizeof(struct BTStreamCtrl) == 8, btsctl_size);

STATIC_ASSERT(BTCMD_LAST == 63, btcmd_last);
STATIC_ASSERT(BTCMD_GETINFO == 9, btcmd_getinfo);
STATIC_ASSERT(BTCMD_STREAMCLOSE == 60, btcmd_streamclose);
STATIC_ASSERT(BTCMD_VOLUME == 61, btcmd_volume);
