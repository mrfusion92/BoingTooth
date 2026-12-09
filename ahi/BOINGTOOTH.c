/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BOINGTOOTH.audio mode file: an IFF FORM AHIM that lists the two AHI audio
 * modes of boingtooth.audio. It is not code: the build compiles this file
 * and extracts the raw bytes of .text (objcopy -O binary -j .text), so the
 * object must hold nothing but this constant, with no relocations (the name
 * strings are referenced by offset, as AddAudioModes expects).
 *
 * The AHI tags and constants come from the AHI SDK headers.
 */

#include <stddef.h>
#include <exec/types.h>
#include <utility/tagitem.h>
#include <devices/ahi.h>

/* The same IDs as BTA_AUDIO_ID_HIFI and BTA_AUDIO_ID_16BIT in bta_internal.h;
   not included here, so the file builds without the project include paths. */
#define MODE_ID_HIFI   0x0B700001UL
#define MODE_ID_16BIT  0x0B700002UL

#define IFF_ID(a, b, c, d) \
    (((ULONG)(a) << 24) | ((ULONG)(b) << 16) | ((ULONG)(c) << 8) | (ULONG)(d))

#define MODE_TAGS   10
#define MODE_NAME   32             /* longest name 31 characters + NUL */

struct ModeChunk {
    ULONG          id;
    ULONG          size;
    struct TagItem tags[MODE_TAGS];
    char           name[MODE_NAME];
} __attribute__((packed));

struct NameChunk {
    ULONG id;
    ULONG size;
    char  name[12];                /* "boingtooth" + NUL, padded to even length + 2 */
} __attribute__((packed));

struct ModeFile {
    ULONG            form_id;
    ULONG            form_size;
    ULONG            type;
    struct NameChunk audn;
    struct ModeChunk audm[2];
} __attribute__((packed));

#define MODE_BODY   (sizeof(((struct ModeChunk *)0)->tags) + MODE_NAME)

#define MODE(audio_id, hifi, text)                                              \
    {                                                                           \
        IFF_ID('A', 'U', 'D', 'M'), MODE_BODY,                                  \
        {                                                                       \
            { AHIDB_AudioID,   (audio_id) },                                    \
            { AHIDB_Volume,    TRUE },                                          \
            { AHIDB_Panning,   TRUE },                                          \
            { AHIDB_Stereo,    TRUE },                                          \
            { AHIDB_HiFi,      (hifi) },                                        \
            { AHIDB_Record,    TRUE },                                          \
            { AHIDB_FullDuplex, TRUE },                                         \
            { AHIDB_Realtime,  TRUE },                                          \
            { AHIDB_Name,      offsetof(struct ModeChunk, name) -               \
                               offsetof(struct ModeChunk, tags) },              \
            { TAG_DONE,        0 }                                              \
        },                                                                      \
        text                                                                    \
    }

static const struct ModeFile mode_file
    __attribute__((used, section(".text"))) = {
    IFF_ID('F', 'O', 'R', 'M'),
    sizeof(struct ModeFile) - 8,
    IFF_ID('A', 'H', 'I', 'M'),
    { IFF_ID('A', 'U', 'D', 'N'), sizeof("boingtooth"), "boingtooth" },
    {
        MODE(MODE_ID_HIFI, TRUE, "BoingTooth:HiFi 16 bit stereo++"),
        MODE(MODE_ID_16BIT, FALSE, "BoingTooth:16 bit stereo++")
    }
};
