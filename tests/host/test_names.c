/* obex/obx_names.c: sanitising and conversion of received file names, UTF-16
   <-> Latin-1, MIME types, size texts, dates. The real file is included. */
#include "assert.h"
#include "../../obex/obx_names.c"

struct Library *LocaleBase;          /* optional library: not open on the host */

static void san(const char *in, const char *type, const char *want)
{
    char out[OBX_NAME_MAX];

    memset(out, 0x55, sizeof(out));
    obx_name_sanitise(in, out, sizeof(out), type);
    CHECK_STR(out, want);
}

static void test_sanitise(void)
{
    char out[OBX_NAME_MAX + 8];
    char in[300];
    int i;

    san("photo.jpg", NULL, "photo.jpg");
    san("a/b/c.txt", NULL, "c.txt");
    san("C:\\dir\\file.jpg", NULL, "file.jpg");
    san("..\\..\\evil.txt", NULL, "evil.txt");
    san("../../etc/passwd", NULL, "passwd");
    san("  .hidden. ", NULL, "hidden");
    san("name with spaces.txt", NULL, "name with spaces.txt");
    san("a:b*c?d#e\"f", NULL, "a_b_c_d_e_f");
    san("ctl\x01\x1f\x7f\x80\x9f.txt", NULL, "ctl_____.txt");
    san("caf\xe9 \xa0\xff.txt", NULL, "caf\xe9 \xa0\xff.txt");        /* Latin-1 letters stay */
    san("", NULL, "object.bin");
    san("....", NULL, "object.bin");
    san("dir/", NULL, "object.bin");
    san("", "text/x-vcard", "contact.vcf");
    san("", "TEXT/X-VCALENDAR", "calendar.vcs");
    san(" . ", "image/jpeg", "object.bin");

    /* long names: at most 107 bytes, and the extension survives (the comment in
       obx_name_sanitise says so; the copy loop cuts the name at 107 bytes
       before obx_name_shorten() can see the extension) */
    memset(in, 'a', sizeof(in));
    memcpy(in + 250, ".jpeg", 6);
    obx_name_sanitise(in, out, sizeof(out), NULL);
    CHECK_EQ(strlen(out), 107);
    CHECK_STR(out + 107 - 5, ".jpeg");
    memset(in, 'b', sizeof(in));
    memcpy(in + 200, ".averyveryverylongextension", 28);
    obx_name_sanitise(in, out, sizeof(out), NULL);
    CHECK(strlen(out) <= 107);
    CHECK(strchr(out, '.') != NULL);
    memset(in, 'c', 299);
    in[299] = 0;
    obx_name_sanitise(in, out, sizeof(out), NULL);
    CHECK_EQ(strlen(out), 107);

    /* a small destination is never overrun and always terminated */
    for (i = 1; i < 12; i++) {
        char small[16];

        memset(small, 0x55, sizeof(small));
        obx_name_sanitise("some long file name.txt", small, (ULONG)i, NULL);
        CHECK(small[i - 1] == 0 || (strlen(small) < (size_t)i));
        CHECK((unsigned char)small[i] == 0x55);
        memset(small, 0x55, sizeof(small));
        obx_name_sanitise("", small, (ULONG)i, "text/x-vcard");
        CHECK(strlen(small) < (size_t)i);
        CHECK((unsigned char)small[i] == 0x55);
    }
    {
        char one[2] = { 0x55, 0x55 };

        obx_name_sanitise("abc", one, 0, NULL);
        CHECK_EQ((unsigned char)one[0], 0x55);
    }
}

static void test_shorten(void)
{
    char n[64];

    strcpy(n, "short.txt");
    obx_name_shorten(n, 30, 4);
    CHECK_STR(n, "short.txt");
    strcpy(n, "abcdefghijklmnop.jpeg");
    obx_name_shorten(n, 12, 4);
    CHECK_STR(n, "abcdefg.jpeg");
    strcpy(n, "abcdefghijklmnop.verylongext");
    obx_name_shorten(n, 12, 4);
    CHECK(strlen(n) == 12 && strncmp(n + 7, ".very", 5) == 0);
    strcpy(n, "abcdefghijklmnop");
    obx_name_shorten(n, 8, 4);
    CHECK_STR(n, "abcdefgh");
    strcpy(n, ".abcdefghijklmnop");
    obx_name_shorten(n, 8, 4);
    CHECK_EQ(strlen(n), 8);
}

static void test_utf16(void)
{
    char out[32];
    UBYTE be[64];
    UWORD n;

    /* "Aé€" + U+1F600 (surrogate pair) + "Z" */
    {
        static const UBYTE u[] = { 0, 'A', 0, 0xE9, 0x20, 0xAC, 0xD8, 0x3D, 0xDE, 0x00, 0, 'Z', 0, 0 };
        n = obx_utf16_to_latin1(u, sizeof(u), out, sizeof(out));
        CHECK_EQ(n, 5);
        CHECK_STR(out, "A\xe9_" "_Z");
    }
    /* stops at NUL, ignores a stray odd byte, respects the size */
    {
        static const UBYTE u[] = { 0, 'a', 0, 'b', 0, 0, 0, 'c' };
        n = obx_utf16_to_latin1(u, sizeof(u), out, sizeof(out));
        CHECK_EQ(n, 2);
        CHECK_STR(out, "ab");
        n = obx_utf16_to_latin1(u, 3, out, sizeof(out));
        CHECK_EQ(n, 1);
        memset(out, 0x55, sizeof(out));
        n = obx_utf16_to_latin1(u, 4, out, 2);
        CHECK_EQ(n, 1);
        CHECK_STR(out, "a");
        CHECK_EQ(obx_utf16_to_latin1(u, 4, out, 0), 0);
    }
    /* a lone high surrogate at the end */
    {
        static const UBYTE u[] = { 0, 'a', 0xD8, 0x3D };
        n = obx_utf16_to_latin1(u, sizeof(u), out, sizeof(out));
        CHECK_STR(out, "a_");
    }
    /* back: Latin-1 -> UTF-16BE with a terminating 0 0 */
    n = obx_latin1_to_utf16("A\xe9", be, sizeof(be));
    CHECK_EQ(n, 6);
    CHECK(be[0] == 0 && be[1] == 'A' && be[2] == 0 && be[3] == 0xE9 && be[4] == 0 && be[5] == 0);
    n = obx_latin1_to_utf16("abcdef", be, 6);                 /* room for two chars + terminator */
    CHECK_EQ(n, 6);
    CHECK(be[1] == 'a' && be[3] == 'b' && be[4] == 0 && be[5] == 0);
    CHECK_EQ(obx_latin1_to_utf16("x", be, 1), 0);
    n = obx_latin1_to_utf16("", be, 2);
    CHECK_EQ(n, 2);
    /* round trip of every Latin-1 letter */
    {
        char in[256], back[256];
        UBYTE u[600];
        int i;

        for (i = 0; i < 255; i++)
            in[i] = (char)(i + 1);
        in[255] = 0;
        n = obx_latin1_to_utf16(in, u, sizeof(u));
        CHECK_EQ(n, 512);
        n = obx_utf16_to_latin1(u, n, back, sizeof(back));
        CHECK_EQ(n, 255);
        CHECK(memcmp(in, back, 256) == 0);
    }
}

static void test_misc(void)
{
    char t[32];

    CHECK_STR(obx_mime_of("x.JPG"), "image/jpeg");
    CHECK_STR(obx_mime_of("dir.d/noext"), "application/octet-stream");
    CHECK_STR(obx_mime_of("DH0:a.b/c.Vcf"), "text/x-vcard");
    CHECK_STR(obx_mime_of("a.unknown"), "application/octet-stream");
    CHECK(obx_stricmp("Caf\xc9", "caf\xe9") == 0);
    CHECK(obx_stricmp("abc", "abd") < 0);
    CHECK(obx_stricmp_prefix("TEXT/plain", "text/"));
    CHECK(!obx_stricmp_prefix("tex", "text"));
    CHECK_STR(obx_file_part("DH0:dir/file.txt"), "file.txt");
    CHECK_STR(obx_file_part("RAM:"), "");

    obx_size_text(0, TRUE, t, sizeof(t));          CHECK_STR(t, "0 bytes");
    obx_size_text(1, TRUE, t, sizeof(t));          CHECK_STR(t, "1 byte");
    obx_size_text(1023, TRUE, t, sizeof(t));       CHECK_STR(t, "1023 bytes");
    obx_size_text(1024, TRUE, t, sizeof(t));       CHECK_STR(t, "1 KB");
    obx_size_text(1048575, TRUE, t, sizeof(t));    CHECK_STR(t, "1024 KB");
    obx_size_text(1048576, TRUE, t, sizeof(t));    CHECK_STR(t, "1.0 MB");
    obx_size_text(1572864, TRUE, t, sizeof(t));    CHECK_STR(t, "1.5 MB");
    obx_size_text(1073741824UL, TRUE, t, sizeof(t)); CHECK_STR(t, "1.0 GB");
    obx_size_text(0xFFFFFFFFUL, TRUE, t, sizeof(t)); CHECK_STR(t, "4.0 GB");
    obx_size_text(5, FALSE, t, sizeof(t));         CHECK_STR(t, "unknown size");
    obx_size_text(5, FALSE, t, 4);                 CHECK_STR(t, "unk");
}

static void test_dates(void)
{
    struct DateStamp ds;
    char iso[16];

    CHECK(obx_iso_to_ds("19780101T000000", &ds));
    CHECK(ds.ds_Days == 0 && ds.ds_Minute == 0 && ds.ds_Tick == 0);
    CHECK(obx_iso_to_ds("20240229T123456", &ds));
    obx_ds_to_iso(&ds, iso);
    CHECK_STR(iso, "20240229T123456");
    CHECK(obx_iso_to_ds("20240229T123456Z", &ds));          /* no locale: UTC = local */
    obx_ds_to_iso(&ds, iso);
    CHECK_STR(iso, "20240229T123456");
    CHECK(!obx_iso_to_ds("19771231T235959", &ds));
    CHECK(!obx_iso_to_ds("20241301T000000", &ds));
    CHECK(!obx_iso_to_ds("20240229X123456", &ds));
    CHECK(!obx_iso_to_ds("2024022", &ds));
    CHECK(obx_unix_to_ds(252460800UL, &ds));
    CHECK_EQ(ds.ds_Days, 0);
    CHECK(!obx_unix_to_ds(252460799UL, &ds));
}

int main(void)
{
    test_sanitise();
    test_shorten();
    test_utf16();
    test_misc();
    test_dates();
    return t_done("names");
}
