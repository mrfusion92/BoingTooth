# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P4 - HID host: sources of the HID part of boingtooth.device.
# BTstack's hid_host, hids_host, device_information_service_client and the
# HID parser are listed in src/port/sources.cmake (BTSTACK_SOURCES).
set(HID_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/hid_main.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_classic.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_le.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_desc.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_report.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_quirks.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_cache.c
    ${CMAKE_CURRENT_LIST_DIR}/hid_out.c
)
