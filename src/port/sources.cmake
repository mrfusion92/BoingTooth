# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# Package P2 (BTstack port): our sources and the whole BTstack build list.
#
#   PORT_SOURCES          port_*.c of src/port (part of boingtooth.device)
#   BTSTACK_SOURCES       every BTstack file of the features in btstack_config.h
#                         (static library "btstack")
#   BTSTACK_INCLUDE_DIRS  include directories for those files (src/port first,
#                         so that BTstack finds our btstack_config.h)
#   BTSTACK_DEFINES       compile definitions for the BTstack library
#   BTSTACK_PATCHED_FILES files of BTstack_SOURCES that a patch of
#                         patches/btstack/ changes, relative to
#                         third_party/btstack; the top-level CMakeLists
#                         substitutes a patched copy from the build tree
#
# Nothing under third_party/btstack is modified. Not compiled: platform/**,
# port/**, att_db_util.c (needs HAVE_MALLOC), run_loop_base stub, codecs (they
# belong to boingtooth.audio, ahi/sources.cmake), mesh, le-audio, goep/obex.

set(BT_PORT_DIR "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(BT_BTSTACK_DIR "${CMAKE_CURRENT_LIST_DIR}/../../third_party/btstack" ABSOLUTE)

set(PORT_SOURCES
    ${BT_PORT_DIR}/port_main.c
    ${BT_PORT_DIR}/port_runloop.c
    ${BT_PORT_DIR}/port_uart.c
    ${BT_PORT_DIR}/port_control.c
    ${BT_PORT_DIR}/port_chipset.c
    ${BT_PORT_DIR}/port_supervisor.c
    ${BT_PORT_DIR}/port_tlv.c
    ${BT_PORT_DIR}/port_dump.c
)

set(BTSTACK_SOURCES
    # core
    ${BT_BTSTACK_DIR}/src/ad_parser.c
    ${BT_BTSTACK_DIR}/src/btstack_crypto.c
    ${BT_BTSTACK_DIR}/src/btstack_linked_list.c
    ${BT_BTSTACK_DIR}/src/btstack_memory.c
    ${BT_BTSTACK_DIR}/src/btstack_memory_pool.c
    ${BT_BTSTACK_DIR}/src/btstack_run_loop.c
    ${BT_BTSTACK_DIR}/src/btstack_tlv.c
    ${BT_BTSTACK_DIR}/src/btstack_util.c
    ${BT_BTSTACK_DIR}/src/btstack_ltv_builder.c
    ${BT_BTSTACK_DIR}/src/btstack_ring_buffer.c
    # HCI, L2CAP, transport
    ${BT_BTSTACK_DIR}/src/hci.c
    ${BT_BTSTACK_DIR}/src/hci_cmd.c
    ${BT_BTSTACK_DIR}/src/hci_dump.c
    ${BT_BTSTACK_DIR}/src/hci_event.c
    ${BT_BTSTACK_DIR}/src/hci_event_builder.c
    ${BT_BTSTACK_DIR}/src/hci_transport_h4.c
    ${BT_BTSTACK_DIR}/src/l2cap.c
    ${BT_BTSTACK_DIR}/src/l2cap_signaling.c
    # Broadcom chipset
    ${BT_BTSTACK_DIR}/chipset/bcm/btstack_chipset_bcm.c
    # LE secure connections (software P-256)
    ${BT_BTSTACK_DIR}/3rd-party/micro-ecc/uECC.c
    # LE: ATT, GATT client, SM, device DB
    ${BT_BTSTACK_DIR}/src/ble/att_db.c
    ${BT_BTSTACK_DIR}/src/ble/att_dispatch.c
    ${BT_BTSTACK_DIR}/src/ble/att_server.c
    ${BT_BTSTACK_DIR}/src/ble/gatt_client.c
    ${BT_BTSTACK_DIR}/src/ble/gatt_service_client.c
    ${BT_BTSTACK_DIR}/src/ble/le_device_db_tlv.c
    ${BT_BTSTACK_DIR}/src/ble/sm.c
    # LE services: HID over GATT host, Device Information client
    ${BT_BTSTACK_DIR}/src/ble/gatt-service/hids_host.c
    ${BT_BTSTACK_DIR}/src/ble/gatt-service/device_information_service_client.c
    # HID
    ${BT_BTSTACK_DIR}/src/btstack_hid.c
    ${BT_BTSTACK_DIR}/src/btstack_hid_parser.c
    ${BT_BTSTACK_DIR}/src/classic/hid_host.c
    # classic core
    ${BT_BTSTACK_DIR}/src/classic/btstack_link_key_db_tlv.c
    ${BT_BTSTACK_DIR}/src/classic/sdp_client.c
    ${BT_BTSTACK_DIR}/src/classic/sdp_client_rfcomm.c
    ${BT_BTSTACK_DIR}/src/classic/sdp_server.c
    ${BT_BTSTACK_DIR}/src/classic/sdp_util.c
    ${BT_BTSTACK_DIR}/src/classic/rfcomm.c
    # serial
    ${BT_BTSTACK_DIR}/src/classic/spp_server.c
    # audio: A2DP source, AVDTP, AVRCP controller + target, HFP AG
    ${BT_BTSTACK_DIR}/src/classic/a2dp.c
    ${BT_BTSTACK_DIR}/src/classic/a2dp_source.c
    ${BT_BTSTACK_DIR}/src/classic/avdtp.c
    ${BT_BTSTACK_DIR}/src/classic/avdtp_acceptor.c
    ${BT_BTSTACK_DIR}/src/classic/avdtp_initiator.c
    ${BT_BTSTACK_DIR}/src/classic/avdtp_source.c
    ${BT_BTSTACK_DIR}/src/classic/avdtp_util.c
    ${BT_BTSTACK_DIR}/src/classic/avrcp.c
    ${BT_BTSTACK_DIR}/src/classic/avrcp_controller.c
    ${BT_BTSTACK_DIR}/src/classic/avrcp_target.c
    ${BT_BTSTACK_DIR}/src/classic/hfp.c
    ${BT_BTSTACK_DIR}/src/classic/hfp_ag.c
    ${BT_BTSTACK_DIR}/src/classic/hfp_gsm_model.c
)

# STUDY D17: patches/btstack/0001-avdtp-acceptor-big-endian-offset.patch,
# 0002-hid-host-disconnect-during-sdp-query.patch
set(BTSTACK_PATCHED_FILES
    src/classic/avdtp_acceptor.c
    src/classic/hid_host.c
)

set(BTSTACK_INCLUDE_DIRS
    ${BT_PORT_DIR}
    ${BT_BTSTACK_DIR}/src
    ${BT_BTSTACK_DIR}/src/ble
    ${BT_BTSTACK_DIR}/src/classic
    ${BT_BTSTACK_DIR}/src/ble/gatt-service
    ${BT_BTSTACK_DIR}/chipset/bcm
    ${BT_BTSTACK_DIR}/3rd-party/micro-ecc
    ${BT_BTSTACK_DIR}/platform/embedded
)

# No byte-order define here: only the bluedroid decoder needs one
# (AHI_DEFINES in ahi/sources.cmake).
set(BTSTACK_DEFINES "")
