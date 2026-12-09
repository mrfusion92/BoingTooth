# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P7 - device shell. start.c must be linked first and end.c last, so they are
# kept apart from DEV_SOURCES (the top-level CMakeLists orders them).
set(DEV_START_SOURCE ${CMAKE_CURRENT_LIST_DIR}/start.c)
set(DEV_END_SOURCE   ${CMAKE_CURRENT_LIST_DIR}/end.c)
set(DEV_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/device.c
    ${CMAKE_CURRENT_LIST_DIR}/dispatch.c
    ${CMAKE_CURRENT_LIST_DIR}/events.c
    ${CMAKE_CURRENT_LIST_DIR}/task.c
    ${CMAKE_CURRENT_LIST_DIR}/ctrl.c
    ${CMAKE_CURRENT_LIST_DIR}/info.c
    ${CMAKE_CURRENT_LIST_DIR}/cfg.c
    ${CMAKE_CURRENT_LIST_DIR}/abi_check.c
)
# Shared code that needs BTstack or device headers.
set(COMMON_DEVICE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/../common/log.c
    ${CMAKE_CURRENT_LIST_DIR}/../common/errors.c
)
