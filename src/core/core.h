/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BT_CORE_CORE_H
#define BT_CORE_CORE_H

#include <exec/types.h>
#include <devices/boingtooth.h>

#include "bluetooth.h"              /* BTstack: bd_addr_t, bd_addr_type_t, hci_con_handle_t */
#include "common/errors.h"          /* BTErr, BT_OK, BTERR_* */
#include "device/dispatch.h"        /* struct DevHandler, struct IOBTReq, DEV_HELD */

/*
 * Stack core (P3, prefix core_): GAP, pairing, device records, links and the
 * profile registry. This is the interface used by P7 (device), P4 (hid), P5
 * (serial) and P6 (audio). Everything declared here runs on the BT task,
 * except core_get_info(), which may be called from any task.
 *
 * Conventions:
 *  - Addresses are BTstack bd_addr_t (6 bytes, most significant byte first,
 *    the order of the public header). The address type is always a BTstack
 *    bd_addr_type_t: BD_ADDR_TYPE_ACL for classic, BD_ADDR_TYPE_LE_PUBLIC or
 *    BD_ADDR_TYPE_LE_RANDOM for LE. (Public structures and requests use
 *    BTADDR_*; P3 converts at the edge, see core_addr_api_type() in
 *    core_int.h.)
 *  - Errors are BTErr (BT_OK, BTERR_*). Strings in this header are
 *    ISO-8859-1; only P3 converts to and from UTF-8 (records, BTstack).
 *  - Handlers in core_dev_handlers[] (dispatch.h tables, INQUIRY,
 *    CANCELINQUIRY, PAIR, UNPAIR, LISTPAIRED, CONNECT, DISCONNECT,
 *    SETDEVICECONFIG, PAIRREPLY) return BT_OK, a negative BTERR_* or
 *    DEV_HELD; every entry that can hold names core_cmd_abort() as dh_Abort.
 *    POWER, SETNAME, SETSCAN and GETINFO belong to P7 and call the
 *    functions below.
 */

/* ---- limits ------------------------------------------------------------ */

#define CORE_MAX_LINKS       BT_MAX_CONNECTIONS /* 7 ACL links, classic + LE together (D14) */
#define CORE_MAX_DEVICES     16     /* paired devices = NVM_NUM_LINK_KEYS = NVM_NUM_DEVICE_DB_ENTRIES (P2): no silent key eviction */
#define CORE_MAX_PROFILES    8      /* hid, hogp, spp, a2dp, avrcp, hfp, opp + 1 spare */
#define CORE_MAX_SETTINGS    12     /* per-device key/value settings */
#define CORE_MAX_SDP_RECORDS 4      /* local SDP records of one profile (P6 registers 3) */
#define CORE_NAME_LEN        BT_NAME_LEN   /* bytes incl. NUL (UTF-8 inside P3, Latin-1 in public data) */
#define CORE_ALIAS_LEN       48     /* UTF-8 bytes incl. NUL; the public alias (BTDeviceConfig.dc_Alias) is 24 Latin-1 bytes */

/* ---- transports (CoreProfile.transport, device records) ---------------- */

#define CORE_TRANSPORT_CLASSIC  0x01
#define CORE_TRANSPORT_LE       0x02

/* ---- RFCOMM server channels (shared by P3's SDP records, P5 and P6) ---- */

#define CORE_RFCOMM_CHANNEL_SPP     1   /* P5: serial port profile server */
#define CORE_RFCOMM_CHANNEL_HFP_AG  2   /* P6: hands-free audio gateway   */
#define CORE_RFCOMM_CHANNEL_OPP     3   /* P5: OBEX Object Push server    */
                                        /* 4 reserved (OBEX File Transfer) */

/* ---- CoreProfile.flags ------------------------------------------------- */

#define CORE_PROF_F_HOST_RECONNECT      0x0001  /* the core pages the device at power-on and after a link loss */
#define CORE_PROF_F_CONNECT_ON_INCOMING 0x0002  /* connect it when the device pages us and did not open it itself */
#define CORE_PROF_F_DEVICE_SNIFF        0x0004  /* the device manages sniff mode (HID): the core only asks for a short interval while another link carries audio */

/* ---- flags passed to CoreProfile.connect (connf) ----------------------- */

#define CORE_CONNF_USER       0x0001    /* BTCMD_CONNECT */
#define CORE_CONNF_RECONNECT  0x0002    /* power-on or link-loss reconnect */
#define CORE_CONNF_PAIRED     0x0004    /* right after pairing */
#define CORE_CONNF_INCOMING   0x0008    /* the device paged us */
#define CORE_CONNF_LINK_UP    0x0010    /* ACL already up (always set for LE; get the handle with core_link_handle()) */

/* ---- profile connection states (core_profile_state) -------------------- */

#define CORE_PSTATE_DISCONNECTED  0     /* BTEV_PROFILE_DOWN, be_Status 0 */
#define CORE_PSTATE_CONNECTING    1     /* no event */
#define CORE_PSTATE_CONNECTED     2     /* BTEV_PROFILE_UP */
#define CORE_PSTATE_FAILED        3     /* BTEV_PROFILE_DOWN with be_Status = err */

/* ---- link power-mode demand (core_link_power_mode) --------------------- */

#define CORE_LPM_IDLE    0              /* sniff allowed after 5 s */
#define CORE_LPM_ACTIVE  1              /* A2DP streaming, SCO, RFCOMM data: leave and avoid sniff */

/* ---- power states (CoreInfo.power) ------------------------------------- */

#define CORE_PWR_OFF         0
#define CORE_PWR_STARTING    1
#define CORE_PWR_ON          2
#define CORE_PWR_STOPPING    3
#define CORE_PWR_RECOVERING  4
#define CORE_PWR_FAILED      5

/* ---- per-device setting keys owned by P3 (4CC, big-endian ULONG) -------- */
/* P3 stores the fields of struct BTDeviceConfig as these settings; the alias
   lives in the record. Keys of other packages ('HVID', 'HVER' by P4) are
   opaque to P3. All keys must be four printable characters. */

#define CORE_4CC(a, b, c, d) \
    (((ULONG)(UBYTE)(a) << 24) | ((ULONG)(UBYTE)(b) << 16) | \
     ((ULONG)(UBYTE)(c) << 8)  |  (ULONG)(UBYTE)(d))

#define CORE_SET_DCFL  CORE_4CC('D', 'C', 'F', 'L')   /* dc_Flags (BTDCF_*, minus TRUSTED/AUTOCONNECT, which map to the record) */
#define CORE_SET_DCPS  CORE_4CC('D', 'C', 'P', 'S')   /* dc_PadSlot */
#define CORE_SET_DCPM  CORE_4CC('D', 'C', 'P', 'M')   /* dc_PadLayout */
#define CORE_SET_DCMS  CORE_4CC('D', 'C', 'M', 'S')   /* dc_MouseSpeed */

/* ---- profile registration ---------------------------------------------- */

struct CoreProfile {
    const char  *name;            /* token for the device file and logs, <= 7 chars, e.g. "HID" */
    ULONG        mask;            /* exactly one BTPROF_* bit */
    UWORD        flags;           /* CORE_PROF_F_* */
    UBYTE        transport;       /* CORE_TRANSPORT_CLASSIC or CORE_TRANSPORT_LE */
    UBYTE        priority;        /* connect order within one device, lower first */
    ULONG        cod_service;     /* class-of-device service bits (13..23) added while the profile is enabled */
    UWORD        sdp_record_size; /* bytes of ONE local SDP record, 0 = no record */
    UBYTE        sdp_records;     /* number of local SDP records, 0..CORE_MAX_SDP_RECORDS (0 with sdp_record_size 0) */
    UBYTE        reserved;        /* 0 */
    const UWORD *remote_uuids;    /* 0-terminated UUID16 list meaning "the device supports this profile"
                                     (classic: SDP service classes and EIR; LE: AD service UUIDs) */

    /* Writes SDP record 'index' (0, 1, ...) with service record handle
       'record_handle' into buf (size bytes, >= sdp_record_size) and returns
       its length. May be NULL when sdp_record_size is 0. Called by
       core_register_profile() / core_profile_enable() on the BT task. */
    UWORD (*create_sdp_record)(UBYTE *buf, UWORD size, UBYTE index, ULONG record_handle);

    /* Starts connecting the profile to the device and returns at once;
       reports the outcome with core_profile_state(). BTERR_UNSUPPORTED means
       "not attempted" (e.g. a HID device that reconnects itself, or SPP,
       which is passive): not an error, not retried. */
    BTErr (*connect)(const bd_addr_t addr, UBYTE addr_type, ULONG connf);

    /* Starts closing the profile; reports with core_profile_state(). */
    void  (*disconnect)(const bd_addr_t addr, UBYTE addr_type);

    /* Called before the bond is dropped (virtual-cable unplug, ...). May be NULL. */
    void  (*unpairing)(const bd_addr_t addr, UBYTE addr_type);

    /* The device record has been removed: drop per-device caches. May be NULL. */
    void  (*device_removed)(const bd_addr_t addr, UBYTE addr_type);

    /* Controller powered on (TRUE, after HCI_STATE_WORKING) or off (FALSE,
       before power-off). May be NULL. */
    void  (*power)(BOOL on);
};

/* Registers a profile (call from the package's init; later calls also work).
   Validates it (one mask bit, unique name and mask, name <= 7 chars,
   connect/disconnect non-NULL, SDP fields consistent), registers its SDP
   records and updates the class of device. BTERR_LIMIT if the profile table
   or the SDP pool is full, BTERR_BADPARAM for an invalid struct,
   BTERR_INUSE for a duplicate. The struct must stay valid forever. */
BTErr core_register_profile(const struct CoreProfile *profile);

/* Registers (on = TRUE) or unregisters (FALSE) the profile's SDP records and
   its class-of-device bits at run time (P5: bc_SerialService). A profile is
   enabled after core_register_profile(). BTERR_NOTFOUND if not registered. */
BTErr core_profile_enable(const struct CoreProfile *profile, BOOL on);

/* Profile -> core reports. Every state change must be reported, including
   incoming connections the profile accepted by itself. CONNECTED/DISCONNECTED/
   FAILED become BTEV_PROFILE_UP / BTEV_PROFILE_DOWN; err is the failure cause
   for FAILED (and may be set for DISCONNECTED). */
void core_profile_state(const struct CoreProfile *profile, const bd_addr_t addr,
                        UBYTE addr_type, UBYTE state, BTErr err);

/* Demand of a profile on the ACL link 'handle': CORE_LPM_ACTIVE keeps/gets the
   link out of sniff mode; CORE_LPM_IDLE lets the core sniff it again after 5 s
   when no other profile demands activity (CORE_PROF_F_DEVICE_SNIFF links get
   a short sniff interval while another link is active). P6 calls it for A2DP streaming and SCO. */
void core_link_power_mode(const struct CoreProfile *profile, hci_con_handle_t handle, UBYTE mode);

/* TRUE if an incoming connection of this profile from the device may be
   accepted: the device is paired and trusted, or a connect for this profile is
   pending. For a paired but untrusted device inside the BTSCAN_VISIBLE window
   the core additionally posts BTEV_PAIR_REQUEST with BTPAIRM_AUTHORIZE (accept
   = trusted); the call itself still returns FALSE, the remote retries. */
BOOL core_profile_accept(const struct CoreProfile *profile, const bd_addr_t addr, UBYTE addr_type);

/* ---- package entry points (DESIGN 6.5; the module table of P7) ---------- */

/* BT task, after port_init(): configures BTstack's shared layers (L2CAP, SDP,
   SM, RFCOMM, GATT client, ATT server database, key DBs on P2's TLV, GAP
   defaults, fault handler) and REQUESTS power-on;
   power-on completes in the run loop after every package has initialised.
   BTERR_NOTREADY if P2 set no TLV. The records are loaded by
   core_load_records(). */
BTErr core_init(void);

/* BT task, once after all packages have initialised (their profiles are
   registered, the TLV is open) and before the first request is served: loads
   the device records. Does nothing if core_init() did not succeed, and once
   per boot (the records stay in memory across STOP and START). */
void  core_load_records(void);

/* BT task, before port_stop(): completes every pending request with
   BTERR_ABORTED, stops discovery/pairing/jobs, flushes the device file and
   starts HCI power-off (safe after a failed init; idempotent). */
void  core_shutdown(void);

/* pkg_config_changed(): re-reads cfg_get() (name, scan mode, visible timeout,
   auto-reconnect, pairing mode, legacy PIN) and applies what changed. */
void  core_config_changed(void);

/* pkg_opener_gone(): an opener closed. Drops pairing/inquiry/connect state it
   started and, if it was the last pairing agent (BTEVM_PAIRING), answers a
   waiting pairing request negatively. */
void  core_opener_gone(APTR opener);

/* dh_Abort of every core_dev_handlers[] entry that can return DEV_HELD:
   INQUIRY -> stops the search; PAIR -> aborts the session; CONNECT ->
   cancels the job (profiles already connected stay); UNPAIR/DISCONNECT ->
   cannot be aborted, completes normally. Ends in dev_reply(). */
void  core_cmd_abort(struct IOBTReq *io);

/* ---- controller functions called by P7's handlers ---------------------- */

/* BTCMD_POWER. Starts the transition and returns at once; the outcome is
   visible through the BTstack HCI state (P7 waits) and BTEV_STATE.
   Calls port_clear_failure() first when powering on. BTERR_BUSY while a
   transition is running. */
BTErr core_power(BOOL on);

/* BTCMD_SETNAME: run time only (the config persists the name at start).
   latin1 is 1..63 chars after conversion, else BTERR_BADPARAM. */
BTErr core_set_name(CONST_STRPTR latin1);

/* BTCMD_SETSCAN: mode BTSCAN_OFF / CONNECTABLE / VISIBLE. For BTSCAN_VISIBLE
   timeout_s is the window length (0 = no limit, clamped to 3600); when it
   expires the mode drops to BTSCAN_CONNECTABLE. Applied at ON when set while
   off. BTERR_BADPARAM for a bad mode. */
BTErr core_set_scan(UBYTE mode, ULONG timeout_s);

/* ---- info snapshot (any context) --------------------------------------- */

struct CoreInfo {                 /* P7's info.c copies the fields it needs into BTInfo */
    UBYTE     power;              /* CORE_PWR_* */
    UBYTE     scan_mode;          /* BTSCAN_* in force (BTSCAN_OFF while powered off) */
    UBYTE     num_links;          /* open ACL / LE links (BTInfo.bi_Connections) */
    UBYTE     num_paired;         /* device records (BTInfo.bi_Paired) */
    UBYTE     discovering;        /* inquiry / scan running */
    UBYTE     pairing;            /* a pairing session is active */
    UBYTE     pad[2];
    BTErr     last_error;         /* BTErr of the last power / hardware failure, 0 = none */
    bd_addr_t local_addr;         /* controller address, zero until known */
    UBYTE     pad2[2];
    char      local_name[CORE_NAME_LEN];   /* Latin-1 */
};

/* Any task: Forbid() copy of the last snapshot (the BT task keeps two
   buffers and flips them under Forbid()). */
void  core_get_info(struct CoreInfo *out);

/* ---- queries and per-device data (P4/P5/P6, BT task) ------------------- */

BOOL             core_is_powered(void);               /* power == CORE_PWR_ON */

/* Handle of the ACL / LE link, HCI_CON_HANDLE_INVALID if none. */
hci_con_handle_t core_link_handle(const bd_addr_t addr, UBYTE addr_type);

/* Device record exists with a bond (link key or LE bond). */
BOOL             core_device_is_paired(const bd_addr_t addr, UBYTE addr_type);

/* Per-device settings (key: four printable characters, CORE_4CC). The value
   is persisted with the record; set posts BTEV_DEVICE_CHANGED (BTDEVCH_UPDATED).
   get returns 'def' when the record or key is missing. set: BTERR_NOTFOUND
   (no record), BTERR_LIMIT (more than CORE_MAX_SETTINGS). */
LONG             core_device_get_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG def);
BTErr            core_device_set_setting(const bd_addr_t addr, UBYTE addr_type, ULONG key, LONG value);

/* BTDeviceConfig of the record (flags, pad slot/layout, mouse speed, alias),
   Latin-1. BTERR_NOTFOUND if there is no record. */
BTErr            core_device_get_config(const bd_addr_t addr, UBYTE addr_type, struct BTDeviceConfig *out);

/* Alias (else remote name) of the record as Latin-1 into latin1[len]; FALSE
   if there is no record or no name (latin1 is then ""). */
BOOL             core_device_get_name(const bd_addr_t addr, UBYTE addr_type, char *latin1, ULONG len);

/* Adds BTPROF_* bits the profile learnt (e.g. P4 after HOGP discovery). */
void             core_device_add_profiles(const bd_addr_t addr, UBYTE addr_type, ULONG mask);

/* Battery percentage (0..100, 0xFF unknown) shown in BTDeviceInfo.bd_Battery;
   RAM only. */
void             core_device_set_battery(const bd_addr_t addr, UBYTE addr_type, UBYTE percent);

/* Forgets the device as BTCMD_UNPAIR does: profiles' unpairing/disconnect,
   keys from both DBs, record, BTEV_DEVICE_CHANGED (BTDEVCH_REMOVED). Returns
   at once; completes asynchronously (a link may have to drop first). Callable
   from a BTstack callback (HID virtual-cable unplug). */
BTErr            core_device_unpair(const bd_addr_t addr, UBYTE addr_type);

/* Default audio device for kind BTSTREAM_A2DP or BTSTREAM_HFP: the record
   flagged BTDCF_AUDIO_DEFAULT that has the sink / hands-free profile bit,
   else the most recently connected paired device that has it. BTERR_NOTFOUND
   if none. (P6's aud_resolve_device steps 2 and 3.) */
BTErr            core_find_audio_device(UBYTE kind, bd_addr_t out);

#endif /* BT_CORE_CORE_H */
