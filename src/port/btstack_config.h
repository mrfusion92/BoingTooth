/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

/*
 * BTstack configuration for BoingTooth (package P2).
 *
 * Enables exactly the features of STUDY D1: classic HID host, BLE HID (HIDS
 * client), RFCOMM/SPP, A2DP source + AVRCP target (+ controller for absolute
 * volume), HFP AG with mSBC and CVSD, SM, GATT client, Broadcom chipset.
 *
 * Used by boingtooth.device and, through ahi/btstack_config.h (P6), by
 * boingtooth.audio. It must stay includable on its own: no includes, no
 * port-private names, no audio-build switch.
 *
 * Changing a size or a feature here changes the layout of records stored in
 * the TLV (link keys, LE bonds): never change it without a deliberate
 * migration.
 *
 * Deliberately NOT defined (do not add):
 *   HAVE_MALLOC                          static pools only (btstack_memory.c)
 *   ENABLE_ATT_DELAYED_RESPONSE          att_server_init(db, NULL, NULL) is safe
 *                                        only without it (INTEGRATION V-3)
 *   ENABLE_LE_PERIPHERAL                 BoingTooth is always LE central
 *   ENABLE_SOFTWARE_AES128               the controller does AES (LE Encrypt)
 *   ENABLE_SCO_OVER_PCM, ENABLE_BCM_PCM_WBS, HAVE_SCO_TRANSPORT
 *                                        SCO travels over HCI (the routes
 *                                        exclude each other)
 *   ENABLE_A2DP_EXPLICIT_CONFIG, ENABLE_AVDTP_ACCEPTOR_EXPLICIT_START_STREAM_CONFIRMATION,
 *   ENABLE_AVRCP_COVER_ART               P6 does not use them
 *   ENABLE_EXPLICIT_LINK_KEY_REPLY       P3 does not use it
 *   ENABLE_LOG_DEBUG, ENABLE_PRINTF_*, ENABLE_TESTING_SUPPORT
 *                                        keep printf out of the device
 *   ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL, ENABLE_EHCILL
 *                                        UART RTS/CTS is the back-pressure
 */

/* ---- Port features ---------------------------------------------------- */

#define HAVE_EMBEDDED_TIME_MS               /* btstack_run_loop_get_time_ms() */
#define ENABLE_BTSTACK_ASSERT               /* btstack_assert() -> btstack_assert_failed() (port_main.c) */
#define ENABLE_LOG_ERROR
#define ENABLE_LOG_INFO

/* ---- Transports and roles --------------------------------------------- */

#define ENABLE_CLASSIC
#define ENABLE_BLE
#define ENABLE_LE_CENTRAL
#define ENABLE_SCO_OVER_HCI                 /* hci.c itself sends 0xFC1C (route SCO over HCI) to Broadcom */
#define ENABLE_HFP_WIDE_BAND_SPEECH         /* mSBC besides CVSD */

/* ---- Security --------------------------------------------------------- */

#define ENABLE_LE_SECURE_CONNECTIONS
#define ENABLE_MICRO_ECC_FOR_LE_SECURE_CONNECTIONS  /* software P-256: the Pi chips are 4.1 */
#define ENABLE_LE_PRIVACY_ADDRESS_RESOLUTION
#define ENABLE_LE_PROACTIVE_AUTHENTICATION
#define ENABLE_GATT_CLIENT_PAIRING
#define ENABLE_LE_DATA_LENGTH_EXTENSION

/* ---- Explicit control requested by P3 --------------------------------- */

#define ENABLE_EXPLICIT_IO_CAPABILITIES_REPLY
#define ENABLE_EXPLICIT_CONNECTABLE_MODE_CONTROL
#define ENABLE_EXPLICIT_DEDICATED_BONDING_DISCONNECT

/* ---- Buffers ---------------------------------------------------------- */

#define HCI_ACL_PAYLOAD_SIZE                    1021    /* BCM43xx ACL buffer; >= 258 for chipset_bcm, >= 69 for SM */

/* HCI_Reset is resent after this long without Command Complete (BTstack: 200).
   A BCM4345C0 restarted behind our back (3A+: WiFiPi.device pulses BT_WL_ON)
   answers resets that come every 200 ms with Hardware Error 0x00 only; one
   reset with a 1 s wait brings it up. */
#define HCI_RESET_RESEND_TIMEOUT_MS             1000

/* ---- Static memory pools: 7 simultaneous devices ---------------------- */

#define MAX_NR_HCI_CONNECTIONS                  10      /* 7 ACL + 1 SCO + 2 transient */
#define MAX_NR_L2CAP_SERVICES                   8       /* SDP, HID ctrl/intr, AVDTP, AVCTP, RFCOMM + 2 */
#define MAX_NR_L2CAP_CHANNELS                   24
#define MAX_NR_RFCOMM_MULTIPLEXERS              7
#define MAX_NR_RFCOMM_SERVICES                  4
#define MAX_NR_RFCOMM_CHANNELS                  10      /* >= 8 serial + 1 HFP */
#define MAX_NR_HID_HOST_CONNECTIONS             7
#define MAX_NR_HIDS_HOSTS                       7
#define MAX_NR_GATT_CLIENTS                     7
#define MAX_NR_SM_LOOKUP_ENTRIES                7
#define MAX_NR_WHITELIST_ENTRIES                16
#define MAX_NR_SERVICE_RECORD_ITEMS             8
#define MAX_NR_AVDTP_CONNECTIONS                1
#define MAX_NR_AVDTP_STREAM_ENDPOINTS           1
#define MAX_NR_AVRCP_CONNECTIONS                2       /* controller + target object per remote */
#define MAX_NR_AVRCP_BROWSING_CONNECTIONS       0
#define MAX_NR_HFP_CONNECTIONS                  1
#define MAX_NR_BNEP_SERVICES                    0
#define MAX_NR_BNEP_CHANNELS                    0
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 0     /* link keys live in the TLV */
#define MAX_NR_BATTERY_SERVICE_CLIENTS          0
#define MAX_NR_GOEP_SERVER_SERVICES             0
#define MAX_NR_GOEP_SERVER_CONNECTIONS          0
#define MAX_NR_HCI_ISO_STREAMS                  0
#define MAX_NR_PERIODIC_ADVERTISER_LIST_ENTRIES 0

/* ---- Persistent storage (TLV) ----------------------------------------- */

#define NVM_NUM_LINK_KEYS                       16
#define NVM_NUM_DEVICE_DB_ENTRIES               16

#endif /* BTSTACK_CONFIG_H */
