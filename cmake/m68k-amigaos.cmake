# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# Toolchain file for building BoingTooth outside the CI image:
#
#   cmake -B build -DCMAKE_TOOLCHAIN_FILE=cmake/m68k-amigaos.cmake \
#         [-DM68K_TOOLCHAIN_PATH=/opt/amiga]
#
# Needs Bebbo's m68k-amigaos-gcc (https://github.com/AmigaPorts/m68k-amigaos-gcc).
# All binaries are -nostdlib: no C runtime flags are set here.

if(NOT DEFINED M68K_TOOLCHAIN_PATH)
    if(DEFINED ENV{M68K_TOOLCHAIN_PATH})
        set(M68K_TOOLCHAIN_PATH "$ENV{M68K_TOOLCHAIN_PATH}")
    else()
        set(M68K_TOOLCHAIN_PATH "/opt/amiga")
    endif()
endif()

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR m68k)

set(CMAKE_C_COMPILER   ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-gcc)
set(CMAKE_ASM_COMPILER ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-gcc)
set(CMAKE_AR           ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-ar CACHE FILEPATH "")
set(CMAKE_RANLIB       ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-ranlib CACHE FILEPATH "")
set(CMAKE_OBJCOPY      ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-objcopy CACHE FILEPATH "")
set(CMAKE_STRIP        ${M68K_TOOLCHAIN_PATH}/bin/m68k-amigaos-strip CACHE FILEPATH "")
set(BT_SFDC            ${M68K_TOOLCHAIN_PATH}/bin/sfdc CACHE FILEPATH "")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_FIND_ROOT_PATH ${M68K_TOOLCHAIN_PATH}/m68k-amigaos)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
