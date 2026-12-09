# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P5 - btserial.device. ser_dev.c must stay first: its top-level code is the
# first thing in the file (the ROMTag guard that makes a run of the file exit).
set(BTSERIAL_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/ser_dev.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_unit.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_io.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_link.c
    ${CMAKE_CURRENT_LIST_DIR}/ser_conf.c
    ${CMAKE_CURRENT_LIST_DIR}/../src/serial/ser_ring.c
)
