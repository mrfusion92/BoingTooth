# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# BTstack is never modified. The files that a patch of patches/btstack/
# changes are copied into the build tree, patched there, and the copies are
# compiled in place of the originals.
#
#   bt_patch_btstack(<sources-var> <patched-files> <btstack-dir> <patch-dir> <out-dir>)
#
# <sources-var>   list of BTstack sources (absolute paths); the entries listed
#                 in <patched-files> are replaced by the patched copies
# <patched-files> files (absolute, or relative to <btstack-dir>) that patches change
# Every *.patch of <patch-dir> is applied in sorted order with patch -p1 inside
# <out-dir>; a patch that does not apply, or touches a file that is not listed
# in <patched-files>, stops the configuration.
# The extra variable BT_PATCHED_INCLUDE_DIRS gets the directories of the
# original files: patched copies find their local headers there.

function(bt_patch_btstack SOURCES_VAR PATCHED_FILES BTSTACK_DIR PATCH_DIR OUT_DIR)
    file(GLOB bt_patches "${PATCH_DIR}/*.patch")
    list(SORT bt_patches)
    set(bt_patched_abs "")
    foreach(f IN LISTS PATCHED_FILES)
        if(IS_ABSOLUTE "${f}")
            set(abs "${f}")
        else()
            set(abs "${BTSTACK_DIR}/${f}")
        endif()
        get_filename_component(abs "${abs}" ABSOLUTE)
        list(APPEND bt_patched_abs "${abs}")
    endforeach()

    # re-run cmake when a patch or an original changes
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${bt_patches} ${bt_patched_abs})

    if(NOT bt_patched_abs AND NOT bt_patches)
        return()
    endif()
    if(bt_patches AND NOT bt_patched_abs)
        message(FATAL_ERROR "patches/btstack has patches but BTSTACK_PATCHED_FILES is empty")
    endif()

    find_program(BT_PATCH_EXECUTABLE patch)
    if(NOT BT_PATCH_EXECUTABLE)
        message(FATAL_ERROR "the 'patch' program is needed to apply patches/btstack")
    endif()

    file(REMOVE_RECURSE "${OUT_DIR}")
    file(MAKE_DIRECTORY "${OUT_DIR}")
    set(bt_inc "")
    set(bt_new_sources "")
    foreach(abs IN LISTS bt_patched_abs)
        file(RELATIVE_PATH rel "${BTSTACK_DIR}" "${abs}")
        get_filename_component(reldir "${rel}" DIRECTORY)
        get_filename_component(origdir "${abs}" DIRECTORY)
        # copy with LF line endings: a checkout with core.autocrlf has CRLF, the patches have LF
        file(READ "${abs}" bt_text)
        string(REPLACE "\r\n" "\n" bt_text "${bt_text}")
        file(WRITE "${OUT_DIR}/${rel}" "${bt_text}")
        list(APPEND bt_inc "${origdir}")
        list(APPEND bt_new_sources "${OUT_DIR}/${rel}")
    endforeach()

    foreach(p IN LISTS bt_patches)
        get_filename_component(pname "${p}" NAME)
        execute_process(COMMAND ${BT_PATCH_EXECUTABLE} -p1 -N --no-backup-if-mismatch -i "${p}"
                        WORKING_DIRECTORY "${OUT_DIR}"
                        RESULT_VARIABLE rc
                        OUTPUT_VARIABLE out
                        ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "BTstack patch ${pname} does not apply:\n${out}\n${err}")
        endif()
        message(STATUS "BTstack patch applied: ${pname}")
    endforeach()

    # substitute the copies in the source list
    set(bt_result "")
    foreach(s IN LISTS ${SOURCES_VAR})
        get_filename_component(sabs "${s}" ABSOLUTE)
        list(FIND bt_patched_abs "${sabs}" idx)
        if(idx GREATER -1)
            list(GET bt_new_sources ${idx} repl)
            list(APPEND bt_result "${repl}")
        else()
            list(APPEND bt_result "${s}")
        endif()
    endforeach()
    foreach(abs IN LISTS bt_patched_abs)
        list(FIND ${SOURCES_VAR} "${abs}" idx)
        if(idx EQUAL -1)
            message(FATAL_ERROR "BTSTACK_PATCHED_FILES lists ${abs}, which is not in BTSTACK_SOURCES")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES bt_inc)
    set(${SOURCES_VAR} "${bt_result}" PARENT_SCOPE)
    set(BT_PATCHED_INCLUDE_DIRS "${bt_inc}" PARENT_SCOPE)
endfunction()
