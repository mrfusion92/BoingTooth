/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/*
 * BTstack port, package P2: Broadcom chipset wrapper. Chip identification,
 * per-chip baud cap, firmware (.hcd) lookup/load/validation, BD_ADDR choice.
 * The wrapped BTstack driver (chipset/bcm) streams the in-memory image.
 */

#include "device/dispatch.h"
#include "common/libc_min.h"
#include "common/config.h"
#include "hw/hw.h"

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/utility.h>
#include <proto/timer.h>
#include <dos/dos.h>
#include <dos/dosextens.h>

#include "btstack_config.h"
#include "btstack_util.h"
#include "btstack_tlv.h"
#include "hci.h"
#include "hci_cmd.h"
#include "btstack_chipset_bcm.h"
#include "port_internal.h"

/* No built-in image: the firmware comes from DEVS:Firmware/BoingTooth/. */
const uint8_t brcm_patchram_buf[] = { 0 };
const int     brcm_patch_ram_length = 0;
const char    brcm_patch_version[] = "none";

#define COMPANY_BROADCOM    0x000F
#define FW_MAX_SIZE         262144UL

#define OP_WRITE_RAM        0xFC4C
#define OP_LAUNCH_RAM       0xFC4E
#define OP_DOWNLOAD_MINI    0xFC2E

enum { PCS_READ_ADDR, PCS_W4_ADDR, PCS_LOAD, PCS_STREAM, PCS_DONE };

struct ChipEntry {
    UWORD       lmp_subversion;
    const char *name;
    ULONG       max_baud;
};

static const struct ChipEntry chips[] = {
    { 0x2209, "BCM43430A1", 2000000 },   /* Pi 3B, Zero W */
    { 0x410C, "BCM43430B0", 2000000 },   /* Pi Zero 2 W */
    { 0x6119, "BCM4345C0",  3000000 },   /* Pi 3A+, 3B+, 4B, CM4 */
    { 0x6606, "BCM4345C5",  3000000 },   /* Pi 400 */
};

#define UNKNOWN_CHIP_MAX_BAUD   921600

static const btstack_chipset_t *bcm;
static btstack_chipset_t port_chipset;

static UBYTE  *fw_buf;
static ULONG   fw_len;
static UBYTE   step;
static BOOL    minidriver_sent, minidriver_waited;
static ULONG   fw_t0;
static const struct ChipEntry *chip;
static UBYTE   cand_addr[6];
static UBYTE   addr_kind = PORT_ADDR_UNKNOWN;
static BOOL    addr_applied;
static BOOL    have_chip_addr;
static char    user_path[PORT_PATH_LEN];
static ULONG   step_down_cap;
static ULONG   hunt_baud;

#define TAG_STORED_ADDR   ((uint32_t)(((uint32_t)'b' << 24) | ((uint32_t)'2' << 16) | ((uint32_t)'A' << 8) | (uint32_t)'D'))

/* ---- chip table ---------------------------------------------------------- */

static const struct ChipEntry *chip_lookup(UWORD subversion)
{
    UBYTE i;

    for (i = 0; i < sizeof(chips) / sizeof(chips[0]); i++)
        if (chips[i].lmp_subversion == subversion)
            return &chips[i];
    return NULL;
}

void port_chipset_local_version(const UBYTE *ev)
{
    ULONG main_baud;
    struct HWInfo hi;
    UWORD manufacturer;

    if (ev[5] != 0)
        return;
    port_info.hci_version    = ev[6];
    port_info.hci_revision   = little_endian_read_16(ev, 7);
    port_info.lmp_version    = ev[9];
    manufacturer             = little_endian_read_16(ev, 10);
    port_info.manufacturer   = manufacturer;
    port_info.lmp_subversion = little_endian_read_16(ev, 12);

    chip = chip_lookup(port_info.lmp_subversion);
    if (chip != NULL) {
        strncpy(port_info.chip_name, chip->name, sizeof(port_info.chip_name) - 1);
    } else {
        snprintf(port_info.chip_name, sizeof(port_info.chip_name), "BCM_%04X",
                 (unsigned)port_info.lmp_subversion);
    }
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "controller %s: manufacturer 0x%04x, HCI %u rev 0x%04x, LMP %u sub 0x%04x",
           port_info.chip_name, (unsigned)manufacturer, (unsigned)port_info.hci_version,
           (unsigned)port_info.hci_revision, (unsigned)port_info.lmp_version,
           (unsigned)port_info.lmp_subversion);

    main_baud = port_info.baud_preflight_max;
    if (chip != NULL) {
        if (chip->max_baud < main_baud)
            main_baud = chip->max_baud;
    } else if (UNKNOWN_CHIP_MAX_BAUD < main_baud) {
        main_baud = UNKNOWN_CHIP_MAX_BAUD;
    }
    /* P1 may have lowered its limit after the preflight (failed CTS probe: flow control off) */
    hw_get_info(&hi);
    if (hi.max_baud != 0 && hi.max_baud < main_baud)
        main_baud = hi.max_baud;
    if (port_user_max_baud != 0 && port_user_max_baud < main_baud)
        main_baud = port_user_max_baud;
    if (step_down_cap != 0 && step_down_cap < main_baud)
        main_baud = step_down_cap;
    if (manufacturer != COMPANY_BROADCOM || main_baud <= 115200)
        main_baud = 0;          /* the 0xFC18 baud command is Broadcom's */
    port_uart_config.baudrate_main = main_baud;
    port_info.baud_main = main_baud;
    if (main_baud != 0)
        hunt_baud = main_baud;
    BT_LOG(BTLOG_INFO, BTMOD_PORT, "main UART rate %lu (0 = stay at 115200)", (unsigned long)main_baud);
}

/* Called at each stack START (port_init): a cap or hunt rate left by an earlier
   start of the same boot must not limit this one. The retries and recoveries
   inside one start keep them. */
void port_chipset_reset(void)
{
    step_down_cap = 0;
    hunt_baud = 0;
}

void port_chipset_step_down(void)
{
    static const ULONG ladder[] = { 3000000, 2000000, 1500000, 1000000, 921600, 460800 };
    ULONG cur = port_info.baud_main;
    UBYTE i;

    if (cur == 0)
        return;
    step_down_cap = 115200;
    for (i = 0; i < sizeof(ladder) / sizeof(ladder[0]); i++) {
        if (ladder[i] < cur) {
            step_down_cap = ladder[i];
            break;
        }
    }
    BT_LOG(BTLOG_WARN, BTMOD_PORT, "bring-up failed at %lu baud: next main rate %lu",
           (unsigned long)cur, (unsigned long)step_down_cap);
}

ULONG port_chipset_main_baud(void)
{
    return hunt_baud;
}

void port_chipset_set_path(const char *path)
{
    strncpy(user_path, path, sizeof(user_path) - 1);
    user_path[sizeof(user_path) - 1] = '\0';
}

/* ---- BD_ADDR ------------------------------------------------------------- */

static BOOL addr_all_equal(const UBYTE a[6])
{
    UBYTE i;

    for (i = 1; i < 6; i++)
        if (a[i] != a[0])
            return FALSE;
    return TRUE;
}

static BOOL pcs_addr_invalid(const UBYTE a[6])
{
    static const UBYTE bcm_zero_default[6] = { 0x00, 0x20, 0x70, 0x02, 0xA0, 0x00 };

    if (addr_all_equal(a))
        return TRUE;
    if (a[0] == 0x43 && ((a[4] == 0x1F && a[5] == 0xAC) || (a[4] == 0x00 && a[5] == 0x00)))
        return TRUE;
    if (memcmp(a, bcm_zero_default, 6) == 0)
        return TRUE;
    return FALSE;
}

static ULONG xorshift32(ULONG x)
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

void port_chipset_prepare_addr(void)
{
    UBYTE seed[6];
    const btstack_tlv_t *tlv = port_tlv_instance();
    void *ctx = port_tlv_context();

    /* P1 already applies the "low half XOR 0xAA" rule to MAC/serial sources. */
    if (hw_get_bdaddr_seed(seed) == BT_OK && !addr_all_equal(seed)) {
        memcpy(cand_addr, seed, 6);
        addr_kind = PORT_ADDR_SEED;
        return;
    }
    if (tlv != NULL && tlv->get_tag(ctx, TAG_STORED_ADDR, cand_addr, 6) == 6 && !addr_all_equal(cand_addr)) {
        addr_kind = PORT_ADDR_STORED;
        return;
    }
    {
        struct EClockVal ev;
        ULONG x = 0x9E3779B9UL ^ port_time_ms();
        UBYTE i;

        for (i = 0; i < 64; i++) {
            ReadEClock(&ev);
            x = xorshift32(x ^ ev.ev_lo);
        }
        for (i = 0; i < 6; i++) {
            x = xorshift32(x);
            cand_addr[i] = (UBYTE)(x >> 11);
        }
        cand_addr[0] &= 0xFC;
        if (addr_all_equal(cand_addr))
            cand_addr[5] ^= 0x5A;
    }
    addr_kind = PORT_ADDR_STORED;
    if (tlv != NULL && tlv->store_tag(ctx, TAG_STORED_ADDR, cand_addr, 6) != 0)
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "generated BD_ADDR could not be stored");
}

void port_chipset_bd_addr(const UBYTE *ev)
{
    bd_addr_t a;

    if (ev[5] != 0)
        return;
    reverse_bd_addr(&ev[6], a);
    if (step == PCS_W4_ADDR) {
        memcpy(port_info.chip_bd_addr, a, 6);
        have_chip_addr = TRUE;
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "controller BD_ADDR %s", bd_addr_to_str(a));
    } else {
        memcpy(port_info.bd_addr, a, 6);
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "BD_ADDR in use %s", bd_addr_to_str(a));
        if (pcs_addr_invalid(a))
            BT_LOG(BTLOG_ERROR, BTMOD_PORT, "BD_ADDR %s looks like a default address", bd_addr_to_str(a));
    }
}

static void pcs_decide_addr(void)
{
    if (!have_chip_addr || pcs_addr_invalid(port_info.chip_bd_addr)) {
        hci_set_bd_addr(cand_addr);
        addr_applied = TRUE;
        port_info.addr_source = addr_kind;
    } else {
        /* The firmware download resets the chip to its default address (43:45:C0:00:1F:AC
           on BCM4345C0): write the valid address it had before back after the download. */
        hci_set_bd_addr(port_info.chip_bd_addr);
        addr_applied = TRUE;
        port_info.addr_source = memcmp(port_info.chip_bd_addr, cand_addr, 6) == 0 ? addr_kind : PORT_ADDR_CHIP;
    }
}

/* ---- firmware ------------------------------------------------------------ */

/* Walks the records, drops Download_Minidriver records (the driver sends its
   own), checks that every record fits, is a vendor command, that a Write_RAM
   exists and that the last one is Launch_RAM. Compacts the image in place. */
static BOOL pcs_validate(UBYTE *p, ULONG *size, ULONG *commands)
{
    ULONG n = *size, rd = 0, wr = 0, count = 0;
    UWORD last = 0;
    BOOL have_write = FALSE;

    while (rd < n) {
        UWORD op;
        ULONG rec;

        if (n - rd < 3)
            return FALSE;
        op = (UWORD)(p[rd] | (p[rd + 1] << 8));
        rec = 3UL + p[rd + 2];
        if (n - rd < rec)
            return FALSE;
        if ((op >> 10) != 0x3F)
            return FALSE;
        if (op == OP_DOWNLOAD_MINI) {
            rd += rec;
            continue;
        }
        if (op == OP_WRITE_RAM)
            have_write = TRUE;
        last = op;
        if (wr != rd)
            memmove(&p[wr], &p[rd], rec);
        wr += rec;
        rd += rec;
        count++;
    }
    if (!have_write || last != OP_LAUNCH_RAM)
        return FALSE;
    *size = wr;
    *commands = count;
    return TRUE;
}

#define LOAD_OK       0
#define LOAD_MISSING  1
#define LOAD_INVALID  2
#define LOAD_IOERR    3

static int pcs_try_file(const char *path)
{
    BPTR fh;
    LONG size, got;
    UBYTE *buf;
    ULONG commands = 0, len;

    fh = Open((CONST_STRPTR)path, MODE_OLDFILE);
    if (fh == 0)
        return IoErr() == ERROR_OBJECT_NOT_FOUND || IoErr() == ERROR_DIR_NOT_FOUND ||
               IoErr() == ERROR_DEVICE_NOT_MOUNTED ? LOAD_MISSING : LOAD_IOERR;
    Seek(fh, 0, OFFSET_END);
    size = Seek(fh, 0, OFFSET_BEGINNING);
    if (size <= 0 || (ULONG)size > FW_MAX_SIZE) {
        Close(fh);
        return size < 0 ? LOAD_IOERR : LOAD_INVALID;
    }
    buf = AllocVec((ULONG)size, MEMF_ANY);
    if (buf == NULL) {
        Close(fh);
        return LOAD_IOERR;
    }
    got = Read(fh, buf, size);
    Close(fh);
    if (got != size) {
        FreeVec(buf);
        return LOAD_IOERR;
    }
    len = (ULONG)size;
    if (!pcs_validate(buf, &len, &commands)) {
        FreeVec(buf);
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "firmware %s rejected", path);
        return LOAD_INVALID;
    }
    fw_buf = buf;
    fw_len = len;
    port_info.fw_size = (ULONG)size;
    port_info.fw_commands = commands;
    strncpy(port_info.fw_path, path, sizeof(port_info.fw_path) - 1);
    port_info.fw_path[sizeof(port_info.fw_path) - 1] = '\0';
    return LOAD_OK;
}

/* Lexically greatest <prefix>*.hcd in dir; builds the full path into out. */
static BOOL pcs_find_versioned(const char *dir, const char *prefix, char *out, ULONG outsize)
{
    BPTR lock;
    struct FileInfoBlock *fib;
    char best[PORT_PATH_LEN];
    BOOL found = FALSE;
    LONG plen = (LONG)strlen(prefix);

    lock = Lock((CONST_STRPTR)dir, ACCESS_READ);
    if (lock == 0)
        return FALSE;
    fib = AllocDosObject(DOS_FIB, NULL);
    if (fib == NULL) {
        UnLock(lock);
        return FALSE;
    }
    best[0] = '\0';
    if (Examine(lock, fib)) {
        while (ExNext(lock, fib)) {
            const char *name = (const char *)fib->fib_FileName;
            LONG nlen = (LONG)strlen(name);

            if (fib->fib_DirEntryType > 0)
                continue;
            if (nlen < plen + 4 || nlen >= (LONG)sizeof(best))
                continue;
            if (Strnicmp((CONST_STRPTR)name, (CONST_STRPTR)prefix, plen) != 0)
                continue;
            if (Strnicmp((CONST_STRPTR)(name + nlen - 4), (CONST_STRPTR)".hcd", 4) != 0)
                continue;
            if (!found || strcmp(name, best) > 0) {
                strcpy(best, name);
                found = TRUE;
            }
        }
    }
    FreeDosObject(DOS_FIB, fib);
    UnLock(lock);
    if (!found)
        return FALSE;
    if (strlen(dir) + 1 + strlen(best) >= outsize)
        return FALSE;
    snprintf(out, outsize, "%s/%s", dir, best);
    return TRUE;
}

static void pcs_load_firmware(void)
{
    static char path[PORT_PATH_LEN];
    struct Process *me = (struct Process *)FindTask(NULL);
    APTR old_win = me->pr_WindowPtr;
    int result = LOAD_MISSING, r;
    char alt[24];
    const char *name = port_info.chip_name;

    me->pr_WindowPtr = (APTR)-1;
    port_info.fw_path[0] = '\0';
    port_info.fw_size = 0;
    port_info.fw_commands = 0;
    snprintf(alt, sizeof(alt), "BCM_%04X", (unsigned)port_info.lmp_subversion);

    if (port_info.manufacturer != COMPANY_BROADCOM) {
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "not a Broadcom controller: no firmware download");
        goto done;
    }

    if (user_path[0] != '\0') {
        r = pcs_try_file(user_path);
        if (r == LOAD_OK) {
            result = LOAD_OK;
            goto done;
        }
        result = r;
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "firmware %s unusable, trying the automatic lookup", user_path);
    }
    snprintf(path, sizeof(path), "%s/%s.hcd", BT_FIRMWARE_DIR, name);
    r = pcs_try_file(path);
    if (r == LOAD_OK) {
        result = LOAD_OK;
        goto done;
    }
    if (r > result)
        result = r;
    if (pcs_find_versioned(BT_FIRMWARE_DIR, name, path, sizeof(path))) {
        r = pcs_try_file(path);
        if (r == LOAD_OK) {
            result = LOAD_OK;
            goto done;
        }
        if (r > result)
            result = r;
    }
    snprintf(path, sizeof(path), "%s/%s.hcd", BT_FIRMWARE_DIR, alt);
    r = pcs_try_file(path);
    if (r == LOAD_OK) {
        result = LOAD_OK;
        goto done;
    }
    if (r > result)
        result = r;

done:
    me->pr_WindowPtr = old_win;
    switch (result) {
    case LOAD_OK:
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "firmware %s: %lu bytes, %lu commands", port_info.fw_path,
               (unsigned long)fw_len, (unsigned long)port_info.fw_commands);
        break;
    case LOAD_INVALID:
        port_info.fw_status = PORT_FW_INVALID;
        break;
    case LOAD_IOERR:
        port_info.fw_status = PORT_FW_IOERR;
        break;
    default:
        port_info.fw_status = PORT_FW_MISSING;
        BT_LOG(BTLOG_WARN, BTMOD_PORT, "no firmware %s.hcd in %s: running the ROM firmware", name,
               BT_FIRMWARE_DIR);
        break;
    }
    if (result != LOAD_OK)
        port_notify(PORT_NOTE_FIRMWARE, port_info.fw_status);
}

/* ---- the btstack_chipset_t ----------------------------------------------- */

static void pcs_free_fw(void)
{
    if (fw_buf != NULL) {
        FreeVec(fw_buf);
        fw_buf = NULL;
    }
    fw_len = 0;
}

static void pcs_init(const void *config)
{
    (void)config;
    pcs_free_fw();
    step = PCS_READ_ADDR;
    minidriver_sent = FALSE;
    minidriver_waited = FALSE;
    have_chip_addr = FALSE;
    chip = NULL;
    btstack_chipset_bcm_set_patchram(NULL, 0);
}

static btstack_chipset_result_t pcs_next_command(uint8_t *buf)
{
    btstack_chipset_result_t r;

    switch (step) {
    case PCS_READ_ADDR:
        buf[0] = 0x09;
        buf[1] = 0x10;
        buf[2] = 0x00;
        step = PCS_W4_ADDR;
        return BTSTACK_CHIPSET_VALID_COMMAND;

    case PCS_W4_ADDR:
        pcs_decide_addr();
        step = PCS_LOAD;
        /* fall through */

    case PCS_LOAD:
        pcs_load_firmware();
        if (fw_buf == NULL) {
            step = PCS_DONE;
            return BTSTACK_CHIPSET_NO_INIT_SCRIPT;
        }
        btstack_chipset_bcm_set_patchram(fw_buf, fw_len);
        bcm->init(NULL);
        step = PCS_STREAM;
        fw_t0 = port_time_ms();
        port_set_state(PORT_STATE_FIRMWARE);
        /* fall through */

    case PCS_STREAM:
        if (minidriver_sent && !minidriver_waited) {
            port_delay_ms(50);          /* Linux btbcm waits 50 ms after Download_Minidriver */
            minidriver_waited = TRUE;
        }
        r = bcm->next_command(buf);
        if (r == BTSTACK_CHIPSET_VALID_COMMAND) {
            minidriver_sent = TRUE;
            return r;
        }
        port_info.fw_time_ms = port_time_ms() - fw_t0;
        pcs_free_fw();
        btstack_chipset_bcm_set_patchram(NULL, 0);
        port_info.fw_status = PORT_FW_LOADED;
        port_set_state(PORT_STATE_CONFIG);
        port_notify(PORT_NOTE_FIRMWARE, PORT_FW_LOADED);
        BT_LOG(BTLOG_INFO, BTMOD_PORT, "firmware downloaded in %lu ms", (unsigned long)port_info.fw_time_ms);
        step = PCS_DONE;
        return r;

    default:
        return BTSTACK_CHIPSET_DONE;
    }
}

const btstack_chipset_t *port_chipset_instance(void)
{
    if (bcm == NULL) {
        bcm = btstack_chipset_bcm_instance();
        port_chipset.name = "BCM-BoingTooth";
        port_chipset.init = pcs_init;
        port_chipset.next_command = pcs_next_command;
        port_chipset.set_baudrate_command = bcm->set_baudrate_command;
        port_chipset.set_bd_addr_command = bcm->set_bd_addr_command;
    }
    return &port_chipset;
}
