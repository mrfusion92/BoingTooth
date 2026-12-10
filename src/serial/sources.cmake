# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P5 - serial: RFCOMM/SPP part of boingtooth.device.
set(SER_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/ser_channel.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_spp.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_obex.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_cmd.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_ring.c
)
