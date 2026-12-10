# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# C:BTObex (P8, docs/design/P8-obex.md section 13).

set(BTSTACK_DIR ${CMAKE_CURRENT_LIST_DIR}/../third_party/btstack)

set(OBX_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/obx_main.c  ${CMAKE_CURRENT_LIST_DIR}/obx_dev.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_loop.c  ${CMAKE_CURRENT_LIST_DIR}/obx_session.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_opp.c   ${CMAKE_CURRENT_LIST_DIR}/obx_names.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_fs.c    ${CMAKE_CURRENT_LIST_DIR}/obx_ui.c
    ${CMAKE_CURRENT_LIST_DIR}/obx_wb.c    ${CMAKE_CURRENT_LIST_DIR}/../tools/obxprefs.c)
set(OBX_BTSTACK_SOURCES               # compiled, never modified
    ${BTSTACK_DIR}/src/classic/obex_parser.c
    ${BTSTACK_DIR}/src/classic/obex_message_builder.c
    ${BTSTACK_DIR}/src/btstack_util.c)
set(OBX_INCLUDE_DIRS                  # obex/ first: its btstack_config.h wins
    ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_CURRENT_LIST_DIR}/../tools
    ${CMAKE_CURRENT_LIST_DIR}/../src/common ${CMAKE_CURRENT_LIST_DIR}/../include
    ${BTSTACK_DIR}/src)
