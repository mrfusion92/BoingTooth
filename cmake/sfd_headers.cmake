# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# Headers of the Emu68-tools components (devicetree.resource, mailbox.resource,
# gic400.library). gic400.library ships ready headers in include/. The two
# resources ship only .sfd files: proto/, inline/ and clib/ headers are made
# from them with sfdc (part of the cross toolchain; unverified command line:
# --mode=proto|macros|clib --target=m68k-amigaos --output=<file> <sfd>).
#
#   bt_sfd_headers(<name> <sfd-file> <out-dir>)
# creates the INTERFACE target bt_<name>_headers whose include directory is
# <out-dir>, and (when the headers are generated) the custom target
# bt_<name>_headers_gen, which the top-level file makes the binaries depend on.

function(bt_sfd_headers NAME SFD OUTDIR)
    set(tgt bt_${NAME}_headers)
    add_library(${tgt} INTERFACE)
    target_include_directories(${tgt} INTERFACE "${OUTDIR}")

    if(EXISTS "${OUTDIR}/proto/${NAME}.h")
        return()
    endif()
    if(NOT EXISTS "${SFD}")
        message(FATAL_ERROR "${SFD} not found: run 'git submodule update --init' for third_party")
    endif()
    if(NOT BT_SFDC)
        find_program(BT_SFDC sfdc HINTS ${M68K_TOOLCHAIN_PATH}/bin /opt/amiga/bin)
    endif()
    if(NOT BT_SFDC)
        message(FATAL_ERROR "sfdc not found: it is needed to make the ${NAME} headers from ${SFD}")
    endif()

    set(out_proto  "${OUTDIR}/proto/${NAME}.h")
    set(out_inline "${OUTDIR}/inline/${NAME}.h")
    set(out_clib   "${OUTDIR}/clib/${NAME}_protos.h")
    add_custom_command(
        OUTPUT ${out_proto} ${out_inline} ${out_clib}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${OUTDIR}/proto" "${OUTDIR}/inline" "${OUTDIR}/clib"
        COMMAND ${BT_SFDC} --target=m68k-amigaos --mode=proto  --output=${out_proto}  "${SFD}"
        COMMAND ${BT_SFDC} --target=m68k-amigaos --mode=macros --output=${out_inline} "${SFD}"
        COMMAND ${BT_SFDC} --target=m68k-amigaos --mode=clib   --output=${out_clib}   "${SFD}"
        DEPENDS "${SFD}"
        COMMENT "sfdc: headers for ${NAME}"
        VERBATIM)
    add_custom_target(${tgt}_gen DEPENDS ${out_proto} ${out_inline} ${out_clib})
endfunction()
