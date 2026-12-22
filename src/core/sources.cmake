# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P3 - stack core: sources of the core part of boingtooth.device.
set(CORE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/core_init.c
    ${CMAKE_CURRENT_LIST_DIR}/core_disc.c
    ${CMAKE_CURRENT_LIST_DIR}/core_devdb.c
    ${CMAKE_CURRENT_LIST_DIR}/core_store.c
    ${CMAKE_CURRENT_LIST_DIR}/core_pair.c
    ${CMAKE_CURRENT_LIST_DIR}/core_conn.c
    ${CMAKE_CURRENT_LIST_DIR}/core_signal.c
    ${CMAKE_CURRENT_LIST_DIR}/core_prof.c
    ${CMAKE_CURRENT_LIST_DIR}/core_cmd.c
    ${CMAKE_CURRENT_LIST_DIR}/core_util.c
)
