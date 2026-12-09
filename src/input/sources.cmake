# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P4 - input injection (keyboard, mouse) and gamepad slots.
set(INPUT_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/inp_inject.c
    ${CMAKE_CURRENT_LIST_DIR}/inp_keytable.c
    ${CMAKE_CURRENT_LIST_DIR}/inp_keyboard.c
    ${CMAKE_CURRENT_LIST_DIR}/inp_mouse.c
    ${CMAKE_CURRENT_LIST_DIR}/pad_state.c
    ${CMAKE_CURRENT_LIST_DIR}/pad_jport.c
)
