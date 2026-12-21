/* src/device/cfg.c: settings file writer and parser (round trip, quoting,
   comments, old unquoted files). The real cfg.c is included, so its static
   helpers are reachable. */
#include "assert.h"
#include <sys/stat.h>
#include "../../src/device/cfg.c"

/* what cfg.c links against outside the file */
struct DevBase *DevBase;
volatile LONG log_level = BTLOG_DEBUG;
void dev_ctl_signal(ULONG flags) { (void)flags; }
void log_set_level(UBYTE l) { log_level = l; }
void log_write(UBYTE level, UBYTE module, const char *fmt, ...) { (void)level; (void)module; (void)fmt; }
const char *err_name(BTErr e) { (void)e; return "err"; }

static char tmpdir[64];

static void path_of(char *out, size_t n, const char *name)
{
    snprintf(out, n, "%s/%s", tmpdir, name);
}

static void put_file(const char *name, const char *text, size_t len)
{
    char p[128];
    FILE *f;

    path_of(p, sizeof(p), name);
    f = fopen(p, "wb");
    fwrite(text, 1, len, f);
    fclose(f);
}

static BTErr read_text(const char *text, struct BTConfig *c)
{
    char p[128];

    put_file("in.prefs", text, strlen(text));
    path_of(p, sizeof(p), "in.prefs");
    return cfg_read_file((CONST_STRPTR)p, c);
}

static void round_trip_name(const char *name, const char *snoop)
{
    struct BTConfig a, b;
    char p[128];

    cfg_defaults(&a);
    strcpy(a.bc_Name, name);
    strcpy(a.bc_SnoopFile, snoop);
    path_of(p, sizeof(p), "rt.prefs");
    CHECK_EQ(cfg_write_file((CONST_STRPTR)p, &a), BT_OK);
    CHECK_EQ(cfg_read_file((CONST_STRPTR)p, &b), BT_OK);
    CHECK_STR(b.bc_Name, name);
    CHECK_STR(b.bc_SnoopFile, snoop);
}

int main(void)
{
    struct BTConfig c, d;
    char p[128];

    snprintf(tmpdir, sizeof(tmpdir), "%s", "../../build-hosttests/cfg.tmp");
    mkdir(tmpdir, 0777);

    /* round trip of the whole structure */
    cfg_defaults(&c);
    c.bc_ScanMode = BTSCAN_VISIBLE;
    c.bc_VisibleTimeout = 600;
    c.bc_MouseSpeed = 250;
    c.bc_PadPatch = 1;
    c.bc_PadSlotPort[0] = BTPAD_PORT_NONE;
    c.bc_PadSlotPort[1] = 3;
    c.bc_PadPortMode[2] = BTPP_REPLACE;
    c.bc_PairingMode = BTPAIRMODE_AUTO;
    c.bc_AudioQuality = BTAQ_LOW;
    c.bc_Transport = BTTRANS_IRQ;
    c.bc_Baud = 921600;
    c.bc_LogLevel = BTLOG_DEBUG;
    c.bc_Snoop = 1;
    c.bc_TaskPri = -3;
    c.bc_SerialService = 0;
    path_of(p, sizeof(p), "all.prefs");
    CHECK_EQ(cfg_write_file((CONST_STRPTR)p, &c), BT_OK);
    CHECK_EQ(cfg_read_file((CONST_STRPTR)p, &d), BT_OK);
    CHECK(memcmp(&c, &d, sizeof(c)) == 0);

    /* names that need the quoting */
    round_trip_name("Amiga #2", "RAM:snoop #1.btsnoop");
    round_trip_name("say \"hi\"", "RAM:a\"b");
    round_trip_name("back\\slash", "RAM:x\\y\\");
    round_trip_name("  lead and trail  ", "RAM:  sp  ");
    round_trip_name("caf\xE9 \xFC\xDF", "RAM:\xE9");           /* Latin-1 bytes */
    round_trip_name("tab\tcr\rnl\n", "RAM:ctl\x01\x7f");
    round_trip_name("#", "#");
    {
        char longname[BT_NAME_LEN];
        char longsnoop[108];

        memset(longname, '"', sizeof(longname) - 1);
        longname[sizeof(longname) - 1] = 0;
        memset(longsnoop, '\\', sizeof(longsnoop) - 1);
        longsnoop[sizeof(longsnoop) - 1] = 0;
        round_trip_name(longname, longsnoop);                  /* every byte escaped */
    }

    /* comments */
    CHECK_EQ(read_text("# whole line comment\n"
                       "   # indented comment\n"
                       "SCAN=VISIBLE # trailing\n"
                       "MOUSESPEED=150\t# tab comment\n"
                       "NAME=\"x # y\" # after the quote\n", &c), BT_OK);
    CHECK_EQ(c.bc_ScanMode, BTSCAN_VISIBLE);
    CHECK_EQ(c.bc_MouseSpeed, 150);
    CHECK_STR(c.bc_Name, "x # y");

    /* old unquoted values */
    CHECK_EQ(read_text("NAME=Old Name\nSNOOPFILE=RAM:old.snoop\n", &c), BT_OK);
    CHECK_STR(c.bc_Name, "Old Name");
    CHECK_STR(c.bc_SnoopFile, "RAM:old.snoop");
    CHECK_EQ(read_text("NAME=Old Name # a comment\n", &c), BT_OK);
    CHECK_STR(c.bc_Name, "Old Name");

    /* a value that starts with # is a value, not a comment */
    CHECK_EQ(read_text("NAME=#1\n", &c), BT_OK);
    CHECK_STR(c.bc_Name, "#1");
    /* NAME= # x is empty: rejected, the default name stays */
    CHECK_EQ(read_text("NAME= # x\n", &c), BT_OK);
    CHECK_STR(c.bc_Name, BT_DEFAULT_NAME);

    /* an unterminated quote is read as plain text */
    CHECK_EQ(read_text("NAME=\"open\n", &c), BT_OK);
    CHECK_STR(c.bc_Name, "\"open");

    /* bad values and unknown keys keep the defaults */
    CHECK_EQ(read_text("SCAN=SIDEWAYS\nUNKNOWNKEY=1\nBAUD=abc\nPADPORTS=1,2\n", &c), BT_OK);
    CHECK_EQ(c.bc_ScanMode, BTSCAN_CONNECTABLE);
    CHECK_EQ(c.bc_Baud, 0);
    CHECK_EQ(c.bc_PadSlotPort[0], 1);
    CHECK_EQ(c.bc_PadSlotPort[1], 0);

    /* missing file */
    path_of(p, sizeof(p), "does-not-exist");
    CHECK_EQ(cfg_read_file((CONST_STRPTR)p, &c), BTERR_FILE);

    {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "rm -rf %s", tmpdir);
        if (system(cmd)) {}
    }
    return t_done("cfg");
}
