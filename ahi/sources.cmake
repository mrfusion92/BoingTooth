# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

# P6 - boingtooth.audio (AHI driver). bta_lib.c must be the first object.
set(AHI_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/bta_lib.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_sub.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_task.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_a2dp.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_hfp.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_dsp.c
    ${CMAKE_CURRENT_LIST_DIR}/bta_glue.c
)

# BTstack files compiled into the driver (never modified).
set(BTSTACK_DIR ${CMAKE_CURRENT_LIST_DIR}/../third_party/btstack)
set(AHI_CODEC_SOURCES
    ${BTSTACK_DIR}/src/classic/btstack_sbc_bluedroid.c
    ${BTSTACK_DIR}/src/classic/btstack_sbc_encoder_bluedroid.c
    ${BTSTACK_DIR}/src/classic/btstack_sbc_plc.c
    ${BTSTACK_DIR}/src/classic/btstack_cvsd_plc.c
    ${BTSTACK_DIR}/src/classic/hfp_codec.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_analysis.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_dct.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_dct_coeffs.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_enc_bit_alloc_mono.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_enc_bit_alloc_ste.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_enc_coeffs.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_encoder.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/srce/sbc_packing.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/alloc.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/bitalloc-sbc.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/bitalloc.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/bitstream-decode.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/decoder-oina.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/decoder-private.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/decoder-sbc.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/dequant.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/framing-sbc.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/framing.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/oi_codec_version.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/synthesis-8-generated.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/synthesis-dct8.c
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/srce/synthesis-sbc.c
)

# The codec is the per-sample hot path of the driver (analysis, DCT, synthesis, PLC): -O2 instead
# of the -Os of the rest, about 4.4 kB more .text over these files. A source COMPILE_OPTIONS comes
# after the target's, so it wins. Only boingtooth.audio compiles these paths.
set_source_files_properties(${AHI_CODEC_SOURCES} PROPERTIES COMPILE_OPTIONS -O2)

# ahi/ first, so that ahi/btstack_config.h wins over the device's one.
set(AHI_INCLUDE_DIRS
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../src
    ${BTSTACK_DIR}/src
    ${BTSTACK_DIR}/src/classic
    ${BTSTACK_DIR}/3rd-party/bluedroid/encoder/include
    ${BTSTACK_DIR}/3rd-party/bluedroid/decoder/include
)

set(AHI_DEFINES __BIG_ENDIAN__=1)

# Compiled with "gcc -c", then objcopy -O binary -j .text gives the mode file.
set(AHI_MODEFILE_SOURCE ${CMAKE_CURRENT_LIST_DIR}/BOINGTOOTH.c)
