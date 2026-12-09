# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P6 - audio: sources of the audio part of boingtooth.device.
set(AUD_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/aud_main.c
    ${CMAKE_CURRENT_LIST_DIR}/aud_a2dp.c
    ${CMAKE_CURRENT_LIST_DIR}/aud_avrcp.c
    ${CMAKE_CURRENT_LIST_DIR}/aud_hfp.c
    ${CMAKE_CURRENT_LIST_DIR}/aud_stream.c
)
