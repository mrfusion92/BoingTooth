/* src/core/core_store.c: the device file. Formats and parses with the real
   writer, parser and file access (ENV:/ENVARC: are mapped to a directory by
   amiga_host.c). core_devdb.c (the record table) is replaced by small stand-ins
   with the same contract. */
#include "assert.h"
#include <sys/stat.h>
#include "../../src/core/core_store.c"

extern const char *host_root;

/* ---- what core_store.c links against ----------------------------------- */

struct CoreState  core_state;
struct CoreRecord core_records[CORE_MAX_DEVICES];
const struct CoreProfile *core_profiles[CORE_MAX_PROFILES];
volatile LONG log_level = BTLOG_DEBUG;
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
void hci_dump_log(int log_level, const char *format, ...) { (void)log_level; (void)format; }
void btstack_assert_failed(const char *file, int line) { fprintf(stderr, "btstack_assert %s:%d\n", file, line); abort(); }
static int timer_runs;
void core_timer_start(btstack_timer_source_t *t, ULONG ms, void (*fn)(btstack_timer_source_t *), void *ctx)
{
    (void)t; (void)ms; (void)fn; (void)ctx;
    timer_runs = 1;
}
void core_timer_stop(btstack_timer_source_t *t) { (void)t; timer_runs = 0; }
UBYTE core_transport_of(UBYTE bd_type) { return bd_type == BD_ADDR_TYPE_ACL ? CORE_TRANSPORT_CLASSIC : CORE_TRANSPORT_LE; }

static const char *const prof_names[CORE_MAX_PROFILES] = { "HID", "HOGP", "SPP", "A2DP", "AVRCP", "HFP", "BAS", "OPP" };
static struct CoreProfile prof_tab[CORE_MAX_PROFILES];

const struct CoreProfile *core_prof_by_name(const char *token)
{
    UBYTE i;
    for (i = 0; i < CORE_MAX_PROFILES; i++)
        if (core_profiles[i] && strcmp(core_profiles[i]->name, token) == 0)
            return core_profiles[i];
    return NULL;
}

struct CoreRecord *core_rec_create(const bd_addr_t a, UBYTE bd_type)
{
    UWORD i;
    struct CoreRecord *r;

    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (core_records[i].in_use && memcmp(core_records[i].addr, a, 6) == 0 && core_records[i].addr_type == bd_type)
            return &core_records[i];
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        if (!core_records[i].in_use)
            break;
    if (i == CORE_MAX_DEVICES)
        return NULL;
    r = &core_records[i];
    memset(r, 0, sizeof(*r));
    r->in_use = 1;
    r->addr_type = bd_type;
    memcpy(r->addr, a, 6);
    r->flags = CORE_RECF_PENDING;
    r->seq = ++core_state.rec_seq;
    return r;
}

struct CoreSetting *core_rec_setting(struct CoreRecord *r, ULONG key, BOOL create)
{
    UBYTE i;
    for (i = 0; i < r->num_settings; i++)
        if (r->settings[i].key == key)
            return &r->settings[i];
    if (!create || r->num_settings >= CORE_MAX_SETTINGS)
        return NULL;
    r->settings[r->num_settings].key = key;
    r->settings[r->num_settings].value = 0;
    return &r->settings[r->num_settings++];
}

/* ---- helpers ------------------------------------------------------------ */

static char root[64];

static void setup(void)
{
    char cmd[200];
    UBYTE i;

    snprintf(root, sizeof(root), "../../build-hosttests/store.tmp");
    snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
    if (system(cmd)) {}
    mkdir(root, 0777);
    snprintf(cmd, sizeof(cmd), "%s/ENV", root);
    mkdir(cmd, 0777);
    snprintf(cmd, sizeof(cmd), "%s/ENVARC", root);
    mkdir(cmd, 0777);
    host_root = root;
    for (i = 0; i < CORE_MAX_PROFILES; i++) {
        prof_tab[i].name = prof_names[i];
        prof_tab[i].mask = 1UL << i;
        core_profiles[i] = &prof_tab[i];
    }
}

static void clear_records(void)
{
    memset(core_records, 0, sizeof(core_records));
    core_state.rec_seq = 0;
    store_dirty = FALSE;
}

/* A record with every field at its limit. */
static void fill_worst(struct CoreRecord *r, UBYTE n)
{
    UBYTE i;
    bd_addr_t a = { 0xDC, 0xA6, 0x32, 0x00, 0x00, n };

    memset(r, 0, sizeof(*r));
    r->in_use = 1;
    r->addr_type = BD_ADDR_TYPE_LE_RANDOM;
    memcpy(r->addr, a, 6);
    r->transports = CORE_TRANSPORT_CLASSIC | CORE_TRANSPORT_LE;
    r->flags = CORE_RECF_TRUSTED | CORE_RECF_NAME_VALID;
    r->cod = 0x5C0508;
    r->appearance = 0x03C4;
    r->profiles = 0xFF;
    r->autoconnect = 0xFF;
    r->seq = 2147483000UL + n;             /* 10 digits */
    r->dc_flags = 0x7FFF;
    for (i = 0; i < CORE_NAME_LEN - 1; i++)
        r->name[i] = (char)(0xC3 + (i & 1) * (0xA9 - 0xC3 + 0x100) % 0x100);   /* non-ASCII bytes */
    for (i = 0; i < CORE_ALIAS_LEN - 1; i++)
        r->alias[i] = (char)(i & 1 ? 0xA9 : 0xC3);
    for (i = 0; i < CORE_UNK_TOKENS; i++) {
        r->unk[i].which = i < 2 ? 1 : 2;
        memcpy(r->unk[i].text, "unknown", 8);
        r->unk[i].text[6] = (char)('a' + i);
    }
    for (i = 0; i < CORE_MAX_SETTINGS; i++) {
        r->settings[i].key = CORE_4CC('K', 'E', 'Y', 'A' + i);
        r->settings[i].value = -2147483647;                    /* 11 characters */
    }
    r->num_settings = CORE_MAX_SETTINGS;
}

static void put_file(const char *vol_path, const char *text, size_t len)
{
    BPTR fh = Open((CONST_STRPTR)vol_path, MODE_NEWFILE);
    CHECK(fh != 0);
    if (fh) {
        Write(fh, text, (LONG)len);
        Close(fh);
    }
}

/* ---- tests ---------------------------------------------------------------- */

static void test_worst_case(void)
{
    UBYTE i, n;
    static UBYTE big[CORE_STORE_BUF + 1];
    LONG len;
    UBYTE k;

    clear_records();
    for (i = 0; i < CORE_MAX_DEVICES; i++)
        fill_worst(&core_records[i], i);
    core_state.rec_seq = 0;

    /* the writer must fit its own worst case without degrading anything */
    len = core_store_format(big, sizeof(big));
    CHECK(len > 0);
    CHECK(len <= CORE_STORE_BUF - 64);

    /* and through the real flush: the file is written, not rejected */
    core_store_schedule();
    CHECK(timer_runs == 1);
    CHECK_EQ(core_store_flush(), BT_OK);
    CHECK(timer_runs == 0);

    clear_records();
    CHECK_EQ(core_store_load(), BT_OK);
    n = 0;
    for (i = 0; i < CORE_MAX_DEVICES; i++) {
        const struct CoreRecord *r = &core_records[i];
        struct CoreRecord w;

        if (!r->in_use)
            continue;
        n++;
        fill_worst(&w, (UBYTE)(r->addr[5]));
        CHECK_EQ(r->addr_type, BD_ADDR_TYPE_LE_RANDOM);
        CHECK_EQ(r->cod, w.cod);
        CHECK_EQ(r->appearance, w.appearance);
        CHECK_EQ(r->profiles, w.profiles);
        CHECK_EQ(r->autoconnect, w.autoconnect);
        CHECK_EQ(r->seq, w.seq);
        CHECK(r->flags & CORE_RECF_TRUSTED);
        CHECK_EQ(r->num_settings, CORE_MAX_SETTINGS);
        for (k = 0; k < CORE_MAX_SETTINGS; k++)
            CHECK_EQ(r->settings[k].value, -2147483647);
        for (k = 0; k < CORE_UNK_TOKENS; k++)
            CHECK(r->unk[k].which == w.unk[k].which && strcmp(r->unk[k].text, w.unk[k].text) == 0);
        /* alias is whole; the name is cut at an escape boundary at the quote cap */
        CHECK_STR(r->alias, w.alias);
        CHECK(strlen(r->name) > 50 && strncmp(r->name, w.name, strlen(r->name)) == 0);
        CHECK(r->flags & CORE_RECF_NAME_VALID);
    }
    CHECK_EQ(n, CORE_MAX_DEVICES);
}

static void test_old_small_file(void)
{
    const char *f =
        "version 1\n"
        "device 00:11:22:33:44:55 classic\n"
        "name \"Old pad\"\n"
        "transports classic\n"
        "profiles HID\n"
        "trusted yes\n"
        "seq 1\n"
        "end\n"
        "\n"
        "# a comment\n"
        "device AA:BB:CC:DD:EE:FF le-public\n"
        "name \"caf\\xc3\\xa9 \\\"q\\\" \\\\\"\n"
        "cod 0x240404\r\n"
        "end\n";
    struct CoreRecord *r;

    clear_records();
    put_file("ENV:BoingTooth/Devices", f, strlen(f));
    CHECK_EQ(core_store_load(), BT_OK);
    r = &core_records[0];
    CHECK(r->in_use);
    CHECK_STR(r->name, "Old pad");
    CHECK_EQ(r->profiles, 1);
    CHECK(r->flags & CORE_RECF_TRUSTED);
    CHECK(!(r->flags & CORE_RECF_PENDING));
    CHECK_EQ(r->addr_type, BD_ADDR_TYPE_ACL);
    r = &core_records[1];
    CHECK(r->in_use);
    CHECK_STR(r->name, "caf\xc3\xa9 \"q\" \\");
    CHECK_EQ(r->cod, 0x240404);
    CHECK_EQ(r->addr_type, BD_ADDR_TYPE_LE_PUBLIC);
    CHECK(!core_records[2].in_use);
}

static void test_truncated(void)
{
    static char big[CORE_STORE_BUF * 2];
    size_t n = 0;
    UBYTE i;

    /* a file that ends in the middle of a record: the complete ones before it load */
    {
        const char *f = "version 1\ndevice 00:11:22:33:44:55 classic\nname \"A\"\nend\n"
                        "device 00:11:22:33:44:66 classic\nname \"B\nprofiles HI";
        clear_records();
        put_file("ENV:BoingTooth/Devices", f, strlen(f));
        CHECK_EQ(core_store_load(), BT_OK);
        CHECK(core_records[0].in_use);
        CHECK_STR(core_records[0].name, "A");
        CHECK(core_records[1].in_use);                  /* partial record: no crash, no more records */
        CHECK(!core_records[2].in_use);
    }

    /* a file longer than the buffer: reading stops at CORE_STORE_BUF and the
       partial last line is dropped, the records inside the buffer are kept */
    n += (size_t)snprintf(big + n, sizeof(big) - n, "version 1\n");
    n += (size_t)snprintf(big + n, sizeof(big) - n, "device 00:11:22:33:44:55 classic\nname \"first\"\nend\n");
    while (n < CORE_STORE_BUF - 40)
        n += (size_t)snprintf(big + n, sizeof(big) - n, "# padding line to fill the buffer ....\n");
    n += (size_t)snprintf(big + n, sizeof(big) - n, "device 00:11:22:33:44:66 classic\nname \"cut here\"\nend\n");
    for (i = 0; i < 20; i++)
        n += (size_t)snprintf(big + n, sizeof(big) - n, "device 00:11:22:33:44:77 classic\nend\n");
    clear_records();
    put_file("ENV:BoingTooth/Devices", big, n);
    CHECK_EQ(core_store_load(), BT_OK);
    CHECK_STR(core_records[0].name, "first");

    /* garbage and a binary file */
    {
        char junk[300];
        for (i = 0; i < 255; i++) junk[i] = (char)(i * 7 + 3);
        clear_records();
        put_file("ENV:BoingTooth/Devices", junk, 255);
        CHECK_EQ(core_store_load(), BT_OK);
    }

    /* nothing at all */
    {
        clear_records();
        put_file("ENV:BoingTooth/Devices", "", 0);
        CHECK_EQ(core_store_load(), BT_OK);
        CHECK(!core_records[0].in_use);
    }
}

static void test_unknown_tokens(void)
{
    const char *f =
        "version 7\n"
        "device 00:11:22:33:44:55 classic\n"
        "name \"X\"\n"
        "futurekey some value\n"
        "profiles HID LATER SPP YONDER\n"
        "autoconnect HID LATER2\n"
        "set DCFL 3\n"
        "set ABCD -5\n"
        "end\n";
    static UBYTE out[CORE_STORE_BUF];
    LONG len;
    struct CoreRecord *r;
    char *p;

    clear_records();
    put_file("ENV:BoingTooth/Devices", f, strlen(f));
    CHECK_EQ(core_store_load(), BT_OK);
    r = &core_records[0];
    CHECK_EQ(r->profiles, (1 << 0) | (1 << 2));
    CHECK_EQ(r->autoconnect, 1);
    CHECK_EQ(r->unk[0].which, 1);
    CHECK_STR(r->unk[0].text, "LATER");
    CHECK_STR(r->unk[1].text, "YONDER");
    CHECK_EQ(r->unk[2].which, 2);
    CHECK_STR(r->unk[2].text, "LATER2");
    CHECK_EQ(r->num_settings, 1);
    CHECK_EQ(r->settings[0].value, -5);

    /* written back, so a later release finds them again */
    len = core_store_format(out, sizeof(out));
    CHECK(len > 0);
    out[len] = 0;
    p = (char *)out;
    CHECK(strstr(p, "profiles HID SPP LATER YONDER\n") != NULL);
    CHECK(strstr(p, "autoconnect HID LATER2\n") != NULL);
    CHECK(strstr(p, "set ABCD -5\n") != NULL);
}

int main(void)
{
    setup();
    {
        char d[128];
        snprintf(d, sizeof(d), "%s/ENV/BoingTooth", root);
        mkdir(d, 0777);
    }
    test_worst_case();
    test_old_small_file();
    test_truncated();
    test_unknown_tokens();
    {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
        if (system(cmd)) {}
    }
    return t_done("store");
}
