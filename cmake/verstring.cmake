# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# Derived from the verstring.cmake of Emu68-tools (Michal Schulz, MPL-2.0).
#
# bt_verstring(<PREFIX> <NAME>) sets <PREFIX>_DEFINES to the compile
# definitions that give a binary its version resources:
#   VERSION_STRING   "$VER: NAME 1.0 (dd.mm.yyyy) git:<hash>[,dirty]"
#   DEVICE_IDSTRING  "NAME 1.0 (dd.mm.yyyy)\r\n"
#   BT_VERSION, BT_REVISION, BT_DATE
# The version is PROJECT_VERSION_MAJOR.PROJECT_VERSION_MINOR.

find_package(Git QUIET)

function(bt_verstring PREFIX NAME)
    string(TIMESTAMP bt_date "%d.%m.%Y")
    set(bt_git "")
    if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
        execute_process(COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
                        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                        OUTPUT_VARIABLE bt_hash
                        OUTPUT_STRIP_TRAILING_WHITESPACE
                        ERROR_QUIET)
        execute_process(COMMAND ${GIT_EXECUTABLE} status --porcelain --untracked-files=no
                        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
                        OUTPUT_VARIABLE bt_status
                        OUTPUT_STRIP_TRAILING_WHITESPACE
                        ERROR_QUIET)
        if(bt_hash)
            set(bt_git " git:${bt_hash}")
            if(bt_status)
                set(bt_git "${bt_git},dirty")
            endif()
        endif()
    endif()
    set(bt_ver "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
    set(${PREFIX}_DEFINES
        "VERSION_STRING=\"$VER: ${NAME} ${bt_ver} (${bt_date})${bt_git}\""
        "DEVICE_IDSTRING=\"${NAME} ${bt_ver} (${bt_date})\\r\\n\""
        "BT_VERSION=${PROJECT_VERSION_MAJOR}"
        "BT_REVISION=${PROJECT_VERSION_MINOR}"
        "BT_DATE=\"${bt_date}\""
        PARENT_SCOPE)
endfunction()
