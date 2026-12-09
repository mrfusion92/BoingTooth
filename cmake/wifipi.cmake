# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# WiFiPi.device (Michal Schulz, MPL 2.0), pinned in third_party/WiFiPi.device,
# built with the patches of patches/wifipi/ (the 3A+ shares BT_WL_ON between
# Wi-Fi and Bluetooth). Like BTstack it is never modified in place: its src/
# and include/ are copied into the build tree with LF line endings, every
# *.patch is applied there in sorted order (patch -p1), and the copy is built
# with the flags of WiFiPi's own CMakeLists.txt.
#
#   bt_wifipi(<wifipi-dir> <patch-dir> <out-dir>)
# creates the target wifipi.device (not built when <wifipi-dir> is missing).

function(bt_wifipi WP_DIR PATCH_DIR OUT_DIR)
    if(NOT EXISTS "${WP_DIR}/src/init.c")
        message(WARNING "third_party/WiFiPi.device missing: the patched wifipi.device is not built")
        return()
    endif()
    file(GLOB wp_patches "${PATCH_DIR}/*.patch")
    list(SORT wp_patches)
    file(GLOB_RECURSE wp_files RELATIVE "${WP_DIR}" "${WP_DIR}/src/*" "${WP_DIR}/include/*")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${wp_patches})

    file(REMOVE_RECURSE "${OUT_DIR}")
    foreach(rel IN LISTS wp_files)
        file(READ "${WP_DIR}/${rel}" wp_text)
        string(REPLACE "\r\n" "\n" wp_text "${wp_text}")
        file(WRITE "${OUT_DIR}/${rel}" "${wp_text}")
    endforeach()

    find_program(BT_PATCH_EXECUTABLE patch)
    if(wp_patches AND NOT BT_PATCH_EXECUTABLE)
        message(FATAL_ERROR "the 'patch' program is needed to apply patches/wifipi")
    endif()
    foreach(p IN LISTS wp_patches)
        get_filename_component(pname "${p}" NAME)
        execute_process(COMMAND ${BT_PATCH_EXECUTABLE} -p1 -N --no-backup-if-mismatch -i "${p}"
                        WORKING_DIRECTORY "${OUT_DIR}"
                        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
        if(NOT rc EQUAL 0)
            message(FATAL_ERROR "WiFiPi patch ${pname} does not apply:\n${out}\n${err}")
        endif()
        message(STATUS "WiFiPi patch applied: ${pname}")
    endforeach()

    execute_process(COMMAND git -c safe.directory=* rev-parse --short HEAD WORKING_DIRECTORY "${WP_DIR}"
                    OUTPUT_VARIABLE wp_hash OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    string(TIMESTAMP wp_date "(%d.%m.%Y)")

    set(s ${OUT_DIR}/src)
    add_executable(wifipi.device ${s}/start.c ${s}/device.c ${s}/init.c ${s}/mbox.c ${s}/sdio.c
                   ${s}/end.c ${s}/wifipi.c ${s}/packet.c ${s}/d11.c ${s}/unit.c ${s}/findtoken.c)
    target_include_directories(wifipi.device PRIVATE ${OUT_DIR}/include)
    # upstream flags; -w: upstream code, its warnings are not ours to fix. Our gcc turns
    # WiFiPi's own int_strlen() loop into a strlen() call that -nostdlib cannot link.
    target_compile_options(wifipi.device PRIVATE -Os -m68040 -fomit-frame-pointer -w
                           -fno-tree-loop-distribute-patterns)
    target_compile_definitions(wifipi.device PRIVATE
        VERSION_STRING="$VER: WiFiPi 0.4 ${wp_date} git:${wp_hash}+BoingTooth")
    target_link_options(wifipi.device PRIVATE -s -ffreestanding -nostdlib -nostartfiles -Wl,-e,__start)
    target_link_libraries(wifipi.device bt_devicetree_headers amiga)
    if(TARGET bt_devicetree_headers_gen)
        add_dependencies(wifipi.device bt_devicetree_headers_gen)
    endif()
    set_target_properties(wifipi.device PROPERTIES SUFFIX "" RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/wifipi)
endfunction()
