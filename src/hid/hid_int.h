/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_HID_INT_H
#define BT_HID_INT_H

#include <exec/types.h>
#include <devices/boingtooth.h>

#include "bluetooth.h"                   /* BTstack: bd_addr_t, hci_con_handle_t */
#include "btstack_hid.h"                 /* HID_REPORT_ID_UNDEFINED, protocol modes */
#include "btstack_run_loop.h"

#include "common/compiler.h"
#include "common/errors.h"
#include "common/log.h"
#include "core/core.h"                  /* struct CoreProfile, core_device_*(), core_profile_state() */

/*
 * Private to src/hid/: types and prototypes shared by hid_main.c,
 * hid_classic.c, hid_le.c, hid_desc.c, hid_report.c, hid_quirks.c,
 * hid_cache.c and hid_out.c. The public interface of the package is hid.h.
 */

#define HID_MAX_DEVS        7
#define HID_MAX_RID         16           /* report IDs tracked per descriptor */
#define HID_MAX_SERVICES    3            /* = BTstack MAX_NUM_HID_SERVICES    */
#define HID_OUT_MAX         80           /* largest output report (DS4: 77 + ID) */
#define HID_CLASSIC_DESC_STORAGE  (7 * 1024)
#define HID_LE_DESC_STORAGE       (4 * 1024)

#define HIDC_DESC_MAX       1024         /* longer descriptors are not kept    */
#define HIDC_REC_MAX        (14 + HIDC_DESC_MAX + 4)   /* < TLV_MAX_VALUE of P2 */
#define HIDC_VERSION        1

#define HID_OP_WATCHDOG_MS  1000         /* control-channel request watchdog   */
#define HID_OUT_PACE_MS     20           /* minimum gap between two outputs    */

enum HidTransport { HID_TR_CLASSIC = 1, HID_TR_LE = 2 };

/* Our state, on top of hid_host's / hids_host's own. */
enum HidState {
    HDS_FREE = 0,
    HDS_CONNECTING,      /* classic outgoing: hid_host_connect() issued      */
    HDS_INCOMING,        /* classic incoming: accepted, wait for OPENED      */
    HDS_W4_DESCRIPTOR,   /* classic: opened, waiting for DESCRIPTOR_AVAILABLE */
    HDS_W4_BOOT,         /* classic: SET_PROTOCOL(boot) sent                 */
    HDS_LE_DIS,          /* LE: Device Information query running             */
    HDS_LE_HIDS,         /* LE: hids_host_connect() issued                   */
    HDS_IDENTIFY,        /* classic: SDP Device ID query queued/running      */
    HDS_SETUP,           /* quirk setup (DS4 feature read, first output)     */
    HDS_READY,           /* reports are delivered to inp_ / pad_             */
    HDS_CLOSING          /* disconnect requested, waiting for the close event */
};

/* Bit mask: one device can be several. */
enum HidKind {
    HIDK_KEYBOARD = 0x01,
    HIDK_MOUSE    = 0x02,
    HIDK_PAD      = 0x04,
    HIDK_CONSUMER = 0x08
};

/* Indices into HidCaps.axis[]. */
enum HidAxis {
    HAX_X, HAX_Y, HAX_Z, HAX_RX, HAX_RY, HAX_RZ, HAX_BRAKE, HAX_ACCEL,
    HAX_HAT, HAX_WHEEL, HAX_PAN, HAX_COUNT
};

struct HidRange {
    LONG  min, max;
    UBYTE valid;
    UBYTE relative;
    UBYTE size;                          /* field size in bits               */
    UBYTE pad;
};

/* Result of hid_desc_analyse(), one per descriptor (per HID service on LE). */
struct HidCaps {
    UBYTE  kinds;                        /* HIDK_*                           */
    UBYTE  uses_ids;                     /* descriptor declares report IDs   */
    UBYTE  n_rid;
    UBYTE  rid[HID_MAX_RID];             /* report ID                        */
    UBYTE  rid_kind[HID_MAX_RID];        /* HIDK_* of the owning application collection */
    UBYTE  nokey_kind;                   /* kind when uses_ids == 0          */
    UBYTE  n_buttons;                    /* highest Button usage in a pad collection */
    struct HidRange axis[HAX_COUNT];
    UBYTE  led_valid;                    /* Caps Lock LED found in an output report */
    UBYTE  led_bit;                      /* bit position inside the report (after the ID) */
    UWORD  led_rid;                      /* report ID or HID_REPORT_ID_UNDEFINED */
    UWORD  led_len;                      /* output report length, bytes, no ID */
    UBYTE  has_zrz;                      /* pad has Z and Rz (right stick)   */
    UBYTE  pad2;
};

enum HidOp { HOP_IDLE = 0, HOP_CTRL };   /* control-channel request in flight (classic) */

#define HOUT_LED   0x01                  /* HidDev.out_dirty bits            */
#define HOUT_DS4   0x02

enum HidQuirk  { HQ_NONE = 0, HQ_DS4, HQ_NINTENDO, HQ_XBOX_BLE, HQ_8BITDO };

/* Button usage -> BTPAD_B_* tables, equal to BTPADL_* - 1. */
enum PadLayout { PL_ANDROID = 0, PL_SEQUENTIAL, PL_DS };

struct HidQuirkEntry {
    UWORD vid, pid;                      /* pid 0xFFFF = any                 */
    UBYTE quirk;                         /* enum HidQuirk                    */
    UBYTE layout;                        /* enum PadLayout                   */
};

/* Gamepad values kept between reports: a report only updates the fields it
   carries, the others (axes in one report ID, buttons in another) stay. */
struct HidPadState {
    ULONG buttons;                       /* button page and D-pad usages, no derived L2/R2/hat */
    LONG  val[HAX_COUNT];
    UBYTE have[HAX_COUNT];
};

struct HidDev {
    UBYTE  state;                        /* enum HidState                    */
    UBYTE  transport;                    /* enum HidTransport                */
    UBYTE  index;                        /* 0..HID_MAX_DEVS-1, stable while connected */
    UBYTE  incoming;
    bd_addr_t addr;
    UBYTE  addr_type;                    /* BTstack bd_addr_type_t (BD_ADDR_TYPE_ACL for classic), as core.h wants */
    UBYTE  protocol;                     /* hid_protocol_mode_t in use       */
    hci_con_handle_t con_handle;
    UWORD  cid;                          /* hid_cid or hids_cid              */
    UWORD  vid, pid, version;            /* 0 if unknown                     */
    UBYTE  id_known;                     /* VID/PID known (cached or queried) */
    UBYTE  no_id;                        /* the device answered: it has no usable VID/PID */
    UBYTE  desc_own;                     /* classic: reports are decoded with the stored descriptor */
    UBYTE  sdp_wait;                     /* classic: in use while hid_host still runs its SDP query */
    UWORD  known_len;                    /* classic: length of the stored descriptor, 0 none */
    UBYTE  quirk;                        /* enum HidQuirk                    */
    UBYTE  layout;                       /* enum PadLayout                   */
    UBYTE  n_services;                   /* LE: HID services, classic: 1     */
    struct HidCaps caps[HID_MAX_SERVICES];
    UBYTE  kinds;                        /* OR of caps[].kinds               */

    /* per-device settings, from BTDeviceConfig (hid_dev_load_config) */
    UWORD  dflags;                       /* BTDCF_*                          */
    BYTE   cfg_pad_slot;                 /* dc_PadSlot                       */
    UBYTE  cfg_pad_layout;               /* dc_PadLayout (BTPADL_*)          */
    UWORD  cfg_mouse_speed;              /* dc_MouseSpeed                    */

    BYTE   pad_slot;                     /* -1 or 0..BTPAD_SLOTS-1           */
    BYTE   kbd_slot;                     /* -1 or inp_ keyboard slot         */
    BYTE   mouse_slot;                   /* -1 or inp_ mouse slot            */
    UBYTE  consumer_n;                   /* entries used in consumer_down[]  */
    UWORD  consumer_down[8];             /* consumer usages currently down   */
    UBYTE  mouse_btn;                    /* mouse buttons down, INP_BTN_*, across report IDs */
    struct HidPadState pad_st;
    /* Keys down by usage -> owner token (1 + service * HID_MAX_RID + index of
       the report ID), 0 = up. Used only when keys can come from several
       report IDs, so one report does not release another one's keys. */
    UBYTE  kbd_owner[256];

    /* output path (hid_out.c) */
    UBYTE  op;                           /* enum HidOp                       */
    UBYTE  out_dirty;                    /* HOUT_* waiting to be sent        */
    UBYTE  out_busy;                     /* LE: write in flight              */
    UBYTE  out_tries;                    /* retries of the current output    */
    UBYTE  out_buf[HID_OUT_MAX];         /* stays valid while hid_host/hids_host may read it */
    btstack_timer_source_t out_timer;    /* pacing                           */
    btstack_timer_source_t op_timer;     /* setup / control request watchdog */
    ULONG  connect_time;                 /* btstack_run_loop_get_time_ms() at READY */

    /* DualShock 4 */
    UBYTE  ds4_mode11;                   /* 0x11 reports seen                */
    UBYTE  ds4_battery;                  /* 0..100, 0xFF unknown             */
    UBYTE  last_battery;                 /* last value reported, 0xFF none   */
    UBYTE  pad3;
};

extern struct HidDev hid_devs[HID_MAX_DEVS];
extern const struct CoreProfile hid_profile;    /* "HID"  (classic) */
extern const struct CoreProfile hogp_profile;   /* "HOGP" (LE)      */

/* Per-device settings kept through core_device_set_setting(), key CORE_4CC. */
#define HID_SET_HVID   CORE_4CC('H', 'V', 'I', 'D')   /* vendor << 16 | product */
#define HID_SET_HVER   CORE_4CC('H', 'V', 'E', 'R')   /* version                */
#define HID_SET_HINC   CORE_4CC('H', 'I', 'N', 'C')   /* 1: the device connects to us itself */

/*
 * Descriptor data is never cached as a pointer: BTstack compacts its
 * descriptor storage when a connection goes away, so the pointer is fetched
 * again (hid_descriptor_storage_get_descriptor_data(),
 * hids_host_descriptor_storage_get_descriptor_data()) every time.
 */

/* ---- hid_main.c --------------------------------------------------------- */

struct HidDev *hid_dev_alloc(const bd_addr_t addr, UBYTE addr_type, UBYTE transport);
struct HidDev *hid_dev_by_cid(UBYTE transport, UWORD cid);
struct HidDev *hid_dev_by_addr(const bd_addr_t addr);
struct HidDev *hid_dev_by_handle(hci_con_handle_t h);

/* Reads BTDeviceConfig through core_device_get_config() into dflags and the
   cfg_* fields; applies them to the open inp_/pad_ slots when connected. */
void  hid_dev_load_config(struct HidDev *d);

/* Releases keys and slots, cancels outputs, stops timers, reports the end to
   P3 (core_profile_state: DOWN if it was READY, else the failed connect with
   reason), frees the entry. */
void  hid_dev_free(struct HidDev *d, BTErr reason);

/* Opens the inp_ / pad_ slots for d->kinds, state HDS_READY, reports UP to
   P3, stores the identity (settings 'HVID' / 'HVER') and the descriptor
   (hid_cache.c), starts the LED output. */
void  hid_dev_ready(struct HidDev *d);

/* Logs and posts BTEV_ERROR with dev_post_error(BTMOD_HID, ...). */
void  hid_error(const struct HidDev *d, BTErr err, const char *text);

/* BTEV_BATTERY (BTBATT_HID) and core_device_set_battery() when it changed. */
void  hid_battery(struct HidDev *d, UBYTE percent);

/* ---- hid_cache.c -------------------------------------------------------- */

#define HIDC_F_NO_ID   0x01              /* the device has no usable Device ID */

struct HidCacheRec {
    bd_addr_t    addr;
    UBYTE        addr_type;
    UBYTE        flags;                  /* HIDC_F_*                         */
    UWORD        desc_len;               /* 0 = no descriptor kept           */
    const UBYTE *desc;                   /* after load/decode: inside the buffer read */
};

/* The stored form. encode returns the length, 0 if it does not fit. decode
   returns FALSE for a damaged record, a wrong length or another version. */
UWORD hid_cache_encode(UBYTE *buf, UWORD size, const struct HidCacheRec *r);
BOOL  hid_cache_decode(const UBYTE *buf, ULONG len, struct HidCacheRec *r);

/* Record of a device; r->desc is valid until the next hid_cache_*() call. */
BOOL  hid_cache_load(const bd_addr_t addr, UBYTE addr_type, struct HidCacheRec *r);
void  hid_cache_store(const struct HidCacheRec *rec);   /* writes only what changed */
void  hid_cache_forget(const bd_addr_t addr);

/* ---- hid_classic.c ------------------------------------------------------ */

/* Copy of the stored descriptor, one per entry of hid_devs[] (known_len). */
extern UBYTE hid_cl_known[HID_MAX_DEVS][HIDC_DESC_MAX];

void  hid_cl_init(void);
void  hid_cl_deinit(void);
BTErr hid_cl_connect(const bd_addr_t addr);
void  hid_cl_disconnect(struct HidDev *d);
void  hid_cl_unplug(struct HidDev *d);   /* virtual cable unplug, then disconnect */

/* ---- hid_le.c ----------------------------------------------------------- */

void  hid_le_init(void);
void  hid_le_deinit(void);
BTErr hid_le_attach(const bd_addr_t addr, UBYTE addr_type, hci_con_handle_t h);
void  hid_le_disconnect(struct HidDev *d);

/* ---- hid_desc.c --------------------------------------------------------- */

/* BTERR_UNSUPPORTED if the descriptor is invalid or has no usable collection. */
BTErr hid_desc_analyse(const UBYTE *desc, UWORD len, struct HidCaps *caps);
UBYTE hid_desc_kind_for_report(const struct HidCaps *caps, UWORD report_id);

/* ---- hid_report.c ------------------------------------------------------- */

/* rep is in "descriptor form": the first byte is the report ID when the
   descriptor uses IDs. */
void  hid_report_input(struct HidDev *d, UBYTE service, const UBYTE *rep, UWORD len);
void  hid_report_release_all(struct HidDev *d);

/* ---- hid_quirks.c ------------------------------------------------------- */

void  hid_quirk_identify(struct HidDev *d);
void  hid_quirk_setup(struct HidDev *d);
BOOL  hid_quirk_input(struct HidDev *d, const UBYTE *rep, UWORD len);   /* TRUE = consumed */
void  hid_quirk_late_setup(struct HidDev *d);   /* the part of the setup that needs the control channel */
void  hid_quirk_get_report_done(struct HidDev *d, UBYTE status);
UWORD hid_quirk_build_output(struct HidDev *d, UBYTE *buf, UWORD *report_id);
ULONG hid_quirk_map_button(const struct HidDev *d, UWORD button);   /* -> BTPAD_B_*, 0 none */

/* ---- hid_out.c ---------------------------------------------------------- */

void  hid_out_request(struct HidDev *d, UBYTE what);   /* HOUT_* */
void  hid_out_le_written(struct HidDev *d);
void  hid_out_cancel(struct HidDev *d);
void  hid_out_caps_changed(BOOL on);     /* inp_set_caps_callback() target   */

#endif /* BT_HID_INT_H */
