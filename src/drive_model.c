/* ZoomBlaster: finding out exactly which drive this is.
 *
 * Where the knowledge comes from:
 * - the ROM signatures at $FF40 and $FFFE: OpenCBM's detect.c
 * - where each ROM keeps its greeting text: Chiron Bramberger's ChiCLI research
 * - sides and number of drives: Commodore's own source code of the 8250 and
 *   SFD-1001 disk controllers and of their DOS, preserved by Michael Steil
 * - checksums of the ROM chips: the MAME project
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive_model.h"
#include "drivecode_romcheck.h"
#include "log.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---- what is where ---- */
typedef struct known_drive { unsigned signature; zb_drive_family family; const char *model; unsigned greeting; } known_drive;
static const known_drive known_drives[] = {
    { 0xaaaa, ZB_FAMILY_1541, "1541", 0xe5b7 }, { 0xf00f, ZB_FAMILY_1541, "1541-II", 0xe5b7 },
    { 0xcd18, ZB_FAMILY_1541, "1541C", 0xe5b7 }, { 0x8085, ZB_FAMILY_1541, "1541 with JiffyDOS", 0xe5b7 },
    { 0x10ca, ZB_FAMILY_1541, "1541 with DolphinDOS", 0 }, { 0x6f10, ZB_FAMILY_1541, "1541 with SpeedDOS", 0 },
    { 0x2710, ZB_FAMILY_1541, "1541 with ProfessionalDOS", 0 }, { 0xaeea, ZB_FAMILY_1541, "1541 with 64'er DOS", 0 },
    { 0x180d, ZB_FAMILY_1541, "1541 with Turbo Access", 0 }, { 0x094c, ZB_FAMILY_1541, "1541 with Prologic DOS", 0 },
    { 0xfed7, ZB_FAMILY_157X, "1570", 0xe5b7 }, { 0x02ac, ZB_FAMILY_157X, "1571", 0xe5b7 }, { 0x01ba, ZB_FAMILY_1581, "1581", 0xa6da },
    { 0xfeb6, ZB_FAMILY_2031, "2031", 0xe5b7 },
    { 0x20f0, ZB_FAMILY_2040, "2040 or 3040 (DOS 1)", 0 }, { 0x32f0, ZB_FAMILY_2040, "2040 or 3040 (DOS 1)", 0 },
    { 0xc320, ZB_FAMILY_4040, "4040, or 3040 with DOS 2", 0xd8a5 }, { 0x20f8, ZB_FAMILY_4040, "4040, or 3040 with DOS 2", 0xd89c },
    { 0xf2e9, ZB_FAMILY_8050, "8050", 0 },
    { 0xc866, ZB_FAMILY_8250, "8250, SFD-1001 or 8050", 0xef93 }, { 0xc611, ZB_FAMILY_8250, "8250, SFD-1001 or 8050", 0xef93 },
    { 0xcad5, ZB_FAMILY_UNKNOWN, "D9060 or D9090 hard disk", 0xeee5 },
};
/* For drives with another signature: places where some DOS has its greeting. */
static const unsigned greeting_places[] = { 0xe5b7, 0xa6da, 0xef93, 0xeee5, 0xd8a5, 0xd89c, 0xe441, 0xe62f, 0xfea0, 0xee04 };

typedef struct known_rom { uint32_t checksum; const char *name; } known_rom;
static const known_rom known_roms[] = {
    /* 1540 and 1541 */
    { 0x29ae9752, "325302-01" }, { 0x10b39158, "325303-01" }, { 0x9a48d3f0, "901229-01" }, { 0xb29bab75, "901229-02" },
    { 0x9126e74a, "901229-03" }, { 0x102457cd, "901229-04" }, { 0x361c9f37, "901229-05" }, { 0x3a235039, "901229-06" },
    { 0xbc7e4aeb, "JiffyDOS 6.01 for the 1541" }, { 0x22f7757e, "1541 Flash!" },
    { 0x1b3ca08d, "251968-01, for the 1541C" }, { 0x2d862d20, "251968-02, for the 1541C" }, { 0x899fa3c5, "251968-03, for the 1541-II" },
    { 0x57224cde, "325302-01 and 901229-05 (some 1541-II have the same inside one chip, 355640-01)" },
    { 0xdd409902, "JiffyDOS 6.01 for the 1541-II" }, { 0x783575f6, "JiffyDOS 6.01 for the SX-64's drive" },
    /* 1570, 1571, 1581 */
    { 0x5a0c7937, "315090-01" }, { 0x3889b8b8, "310654-03" }, { 0x49cc496d, "310654-04" }, { 0x5755bae3, "310654-05" },
    { 0xf24efcc4, "318047-01, for the drive in a C128DCR" }, { 0xfe6cac6d, "JiffyDOS 6.01 for the 1571" },
    { 0xecc223cd, "a test version from before the 1581 was sold" }, { 0x113af078, "318045-01" }, { 0xa9011b84, "318045-02" },
    { 0x98873d0f, "JiffyDOS 6.01 for the 1581" },
    /* 2031, 2040, 3040, 4040 */
    { 0xee4b893b, "901484-03" }, { 0x6a629054, "901484-05" },
    { 0x25b5eed5, "901468-06" }, { 0x9b09ae83, "901468-07" }, { 0xb7157458, "901468-11" }, { 0x02c44ff9, "901468-12" },
    { 0xcbd785b3, "901468-13" }, { 0xbc4d4872, "901468-14" }, { 0xb6970533, "901468-15" }, { 0x1f5eefb7, "901468-16" },
    /* 8050, 8250, SFD-1001 */
    { 0x09a609b9, "901482-03" }, { 0x1bcf9df9, "901482-04" }, { 0x3cbd2756, "901482-06" }, { 0xc7532d90, "901482-07" },
    { 0x0073b8b2, "901887-01" }, { 0xde9b6132, "901888-01" }, { 0x96e3b209, "DOS 2.7B, for the 8250LP" },
    { 0x46cc260f, "SpeedDOS for the 8250LP" }, { 0x88cfd505, "SpeedDOS for the 8250LP" },
    /* D9060, D9090 */
    { 0x566df630, "300517-001" }, { 0x2d758a14, "300516-002" }, { 0xf0382bc3, "300517-002" }, { 0xd6a3e88f, "300516-003" }, { 0x2a9ad4ad, "300517-003" },
};

/* The disk controller of the drives with two processors has its own ROM. */
typedef struct known_controller { uint32_t checksum; int units; const char *name, *model; } known_controller;
static const known_controller known_controllers[] = {
    /* This chip holds the same 1 KB twice, but a real SFD-1001 shows something
     * else in place of the first half. The 1 KB is exactly what Commodore's
     * source code of September 2, 1983 gives. */
    { 0xf0aa31bd, 1, "251257-02A", NULL },
    { 0x9e9a9f90, 2, "901884-01, for Tandon or Matsushita mechanisms", NULL },
    { 0xbab998c9, 2, "901885-04, for Micropolis mechanisms", NULL },
    { 0x2915327a, 2, "901869-01, for MPI mechanisms", NULL },
    /* 2 KB */
    { 0x13a24482, 2, "DOS 2.7B", "8250LP" }, { 0x253e760f, 2, "SpeedDOS", "8250LP with SpeedDOS" },
};

/* ---- checksums ---- */
static uint32_t crc_step(uint32_t crc, uint8_t byte)
{
    crc ^= byte;
    for (int bit = 0; bit < 8; bit++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0);
    return crc;
}

/* The checksum of two pieces in a row, from the checksum of each. */
uint32_t zb_crc32_join(uint32_t first, uint32_t second, size_t second_length)
{
    while (second_length--) first = crc_step(first, 0);
    return first ^ second;
}

static const char *rom_name(uint32_t checksum)
{
    for (size_t i = 0; i < sizeof known_roms / sizeof known_roms[0]; i++) if (known_roms[i].checksum == checksum) return known_roms[i].name;
    return NULL;
}

/* Puts the checksum program into the drive and makes sure that it arrived. */
static zb_result place_program(zb_drive *drive, unsigned where, int page_for_it, bool for_controller)
{
    uint8_t program[sizeof drivecode_romcheck];
    memcpy(program, drivecode_romcheck, sizeof program);
    for (size_t i = 0; i < sizeof drivecode_romcheck_pages; i++) program[drivecode_romcheck_pages[i]] = (uint8_t)page_for_it;
    if (for_controller) { program[ROMCHECK_FINISH] = 0x6c; program[ROMCHECK_FINISH + 1] = 0x02; program[ROMCHECK_FINISH + 2] = 0xfc; }
    for (int attempt = 1; attempt <= 3; attempt++) {
        uint8_t arrived[sizeof program];
        zb_result result = zb_drive_write_memory(drive, where, program, (int)sizeof program);
        if (result == ZB_OK) result = zb_drive_read_memory(drive, where, arrived, (int)sizeof arrived);
        if (result != ZB_OK) return result;
        if (!memcmp(arrived, program, sizeof program)) return ZB_OK;
        zb_log("AGAIN: the checksum program did not arrive intact");
    }
    return ZB_DRIVE_ERROR;
}

static zb_result read_answer(zb_drive *drive, unsigned where, uint32_t *checksum)
{
    uint8_t answer[4];
    zb_result result = zb_drive_read_memory(drive, where + ROMCHECK_ANSWER, answer, 4);
    if (result == ZB_OK) *checksum = ~((uint32_t)answer[0] | (uint32_t)answer[1] << 8 | (uint32_t)answer[2] << 16 | (uint32_t)answer[3] << 24);
    return result;
}

/* By the main processor. */
static zb_result check_rom(zb_drive *drive, unsigned where, int first_page, int pages, uint32_t *checksum)
{
    uint8_t range[2] = { (uint8_t)first_page, (uint8_t)pages }, run[5] = { 'M', '-', 'E', (uint8_t)where, (uint8_t)(where >> 8) };
    zb_result result = zb_drive_write_memory(drive, where + ROMCHECK_FIRST, range, 2);
    int status;
    if (result == ZB_OK) result = zb_drive_command(drive, run, 5);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    result = read_answer(drive, where, checksum);
    zb_log("device %d: ROM from %02x00, %d pages: checksum %08x", drive->device, (unsigned)first_page, pages, *checksum);
    return result;
}

/* ---- the second processor of the 8250 and SFD-1001 ----
 * The two processors share 4 KB of memory. The controller sees it at $0400 to
 * $13FF; for the DOS it lies at $1000, $2000, $3000 and $4000. The controller
 * looks all the time for "jobs" in a list at $1003. Each job belongs to one
 * 256-byte buffer, and job $D0 means: run the program in that buffer. It does
 * not start the motor. The first buffer is at $1100, or $0500 for it. */
enum { JOB_LIST = 0x1003, FIRST_BUFFER = 0x1100, FIRST_BUFFER_PAGE_FOR_CONTROLLER = 0x05, JOB_RUN_PROGRAM = 0xd0, JOB_SEEK_DRIVE_1 = 0xb1 };

/* Returns the result code, 0 if it is not done in time, or a negative zb_result. */
static int do_job(zb_drive *drive, uint8_t job, int patience_ms)
{
    zb_transport *transport = drive->adapter->transport;
    uint64_t give_up;
    zb_result result = zb_drive_write_memory(drive, JOB_LIST, &job, 1);
    if (result != ZB_OK) return result;
    give_up = transport->now_ms(transport) + (uint64_t)patience_ms;
    for (;;) {
        int code = zb_drive_read_memory_byte(drive, JOB_LIST);
        if (code < 0x80) return code;                           /* also errors */
        if (zb_cancel_now) return ZB_CANCELLED;
        if (transport->now_ms(transport) >= give_up) return 0;
        transport->sleep_ms(transport, 5);
    }
}

/* True after a controller did not come back from running the program. */
static bool leave_controller_alone;

static zb_result check_controller_rom(zb_drive *drive, int first_page, int pages, uint32_t *checksum)
{
    uint8_t range[2] = { (uint8_t)first_page, (uint8_t)pages };
    zb_result result = zb_drive_write_memory(drive, FIRST_BUFFER + ROMCHECK_FIRST, range, 2);
    int code;
    if (result != ZB_OK) return result;
    code = do_job(drive, JOB_RUN_PROGRAM, 3000);
    if (code < 0) return (zb_result)code;
    if (!code) {
        zb_log("the disk controller does not come back from the checksum program");
        leave_controller_alone = true;
        drive->adapter->needs_recovery = true;                  /* only a reset helps now */
        return ZB_DRIVE_SILENT;
    }
    if (code != 2) return ZB_DRIVE_ERROR;
    result = read_answer(drive, FIRST_BUFFER, checksum);
    zb_log("device %d: controller ROM from %02x00, %d pages: checksum %08x", drive->device, (unsigned)first_page, pages, *checksum);
    return result;
}

/* One drive or two? The controller's ROM tells, if it is one we know. If not,
 * ask it to do something with drive 1: the SFD-1001 has no such drive and
 * refuses at once, while an 8250 first has to start the motor. */
static zb_result look_at_controller(zb_drive *drive)
{
    uint32_t lower, upper, both;
    const known_controller *known = NULL;
    zb_result result = place_program(drive, FIRST_BUFFER, FIRST_BUFFER_PAGE_FOR_CONTROLLER, true);
    if (result == ZB_OK) result = check_controller_rom(drive, 0xf8, 4, &lower);
    if (result == ZB_OK) result = check_controller_rom(drive, 0xfc, 4, &upper);
    if (result == ZB_OK) {
        both = zb_crc32_join(lower, upper, 1024);
        for (size_t i = 0; i < sizeof known_controllers / sizeof known_controllers[0] && !known; i++)
            if (known_controllers[i].checksum == both || known_controllers[i].checksum == upper) known = &known_controllers[i];
        if (known) {
            drive->units = known->units;
            snprintf(drive->controller_rom, sizeof drive->controller_rom, "%s", known->name);
            if (known->model) snprintf(drive->model, sizeof drive->model, "%s", known->model);
            return ZB_OK;
        }
        snprintf(drive->controller_rom, sizeof drive->controller_rom, "an unknown version (checksums %08x, %08x)", (unsigned)upper, (unsigned)both);
    } else if (result != ZB_DRIVE_ERROR) return result;
    {
        int code = do_job(drive, JOB_SEEK_DRIVE_1, 150);
        if (code < 0) return (zb_result)code;
        drive->units = code ? 1 : 2;
        /* Leave nothing behind that is still going on. */
        for (int i = 0; !code && i < 100; i++) {
            drive->adapter->transport->sleep_ms(drive->adapter->transport, 100);
            code = zb_drive_read_memory_byte(drive, JOB_LIST);
            if (code < 0) return (zb_result)code;
            if (code >= 0x80) code = 0;
        }
        zb_log("device %d: asking for drive 1 gave code %d", drive->device, code);
    }
    return ZB_OK;
}

/* ---- names ---- */
/* In Commodore's message tables the first and last letter have their top bit
 * set. Returns false if there is no such text with "DOS" in it. */
static zb_result read_greeting(zb_drive *drive, unsigned where, bool *found)
{
    uint8_t raw[32];
    size_t length = 0;
    int start = 0;
    zb_result result = zb_drive_read_memory(drive, where, raw, (int)sizeof raw);
    *found = false;
    if (result != ZB_OK) return result;
    while (start < 4 && !isalnum(raw[start] & 0x7f) && raw[start] != '(') start++;
    for (int i = start; i < (int)sizeof raw && length < sizeof drive->greeting - 1; i++) {
        int c = raw[i] & 0x7f;
        if (c < 32 || c > 95) break;
        drive->greeting[length++] = (char)c;
        if (raw[i] >= 0x80 && i > start) break;
    }
    drive->greeting[length] = 0;
    *found = length >= 6 && strstr(drive->greeting, "DOS");
    if (!*found) drive->greeting[0] = 0;
    return ZB_OK;
}

static void set_model(zb_drive *drive, zb_drive_family family, const char *model)
{
    drive->family = family;
    snprintf(drive->model, sizeof drive->model, "%s", model);
}

/* The greeting is more exact than the signature, and also works for versions
 * that nobody has put in a table yet. */
static void learn_from_greeting(zb_drive *drive)
{
    static const struct { const char *text; zb_drive_family family; const char *model; } numbers[] = {
        { "1541", ZB_FAMILY_1541, "1541" }, { "1571", ZB_FAMILY_157X, "1571" }, { "1570", ZB_FAMILY_157X, "1570" },
        { "1581", ZB_FAMILY_1581, "1581" }, { "2031", ZB_FAMILY_2031, "2031" }, { "V170", ZB_FAMILY_1541, "1540" },
    };
    const char *text = drive->greeting, *jiffy = strstr(text, "JIFFYDOS"), *model = NULL;
    for (size_t i = 0; i < sizeof numbers / sizeof numbers[0]; i++)
        if (strstr(text, numbers[i].text)) {
            /* The text of a 1541-II and a 1541C also says 1541. */
            if (drive->family == ZB_FAMILY_1541 && numbers[i].family == ZB_FAMILY_1541 && !strncmp(drive->model, "1541", 4) && !strcmp(numbers[i].model, "1541") && !jiffy) break;
            model = numbers[i].model; drive->family = numbers[i].family;
            break;
        }
    if (model && jiffy) {
        char version[8] = "";
        sscanf(jiffy + 8, " %7[0-9.]", version);
        snprintf(drive->model, sizeof drive->model, "%s with JiffyDOS%s%s", model, version[0] ? " " : "", version);
    } else if (model) snprintf(drive->model, sizeof drive->model, "%s%s", model, strstr(text, "V3.1 1571") ? " (the drive in a C128DCR)" : "");
    else if (strstr(text, "CMD HD")) set_model(drive, ZB_FAMILY_UNKNOWN, "CMD HD hard disk");
    else if (strstr(text, "CMD FD")) set_model(drive, ZB_FAMILY_1581, "CMD FD-2000 or FD-4000");
}

/* Devices that are no Commodore drives, such as an SD2IEC, answer a request
 * for memory with a message. Ask them to introduce themselves. "UI" is the
 * gentle kind of reset: it keeps the device number. */
static zb_result ask_for_name(zb_drive *drive)
{
    char *from, *to;
    zb_result result = zb_drive_command(drive, "UI", 2);
    if (result != ZB_OK) return result;
    drive->adapter->transport->sleep_ms(drive->adapter->transport, 500);
    result = zb_drive_wait_until_ready(drive, 8000);
    if (result != ZB_OK) return result;
    if (atoi(drive->status_text) != 73 || !(from = strchr(drive->status_text, ','))) return ZB_OK;
    for (from++; *from == ' '; from++) { }
    to = strchr(from, ',');
    if (to && to > from) snprintf(drive->model, sizeof drive->model, "%.*s", (int)(to - from), from);
    return ZB_OK;
}

static zb_result read_word(zb_drive *drive, unsigned where, unsigned *value)
{
    uint8_t bytes[2] = { 0, 0 };
    zb_result result = zb_drive_read_memory(drive, where, bytes, 2);
    *value = bytes[0] | (unsigned)bytes[1] << 8;
    return result;
}

/* MSD's two models have the same DOS, which counts its drives. */
static zb_result look_at_msd(zb_drive *drive)
{
    int second = zb_drive_read_memory_byte(drive, 0x00b7);
    char version[8] = "", *jiffy = strstr(drive->greeting, "JDOS");
    if (second < 0) return (zb_result)second;
    if (jiffy) sscanf(jiffy + 4, " %7[0-9.]", version);
    drive->units = second ? 2 : 1;
    drive->is_msd = true;
    if (drive->adapter->is_ieee488) drive->memory_byte_by_byte = drive->stops_mid_answer = true;
    snprintf(drive->model, sizeof drive->model, "MSD SD-%d%s%s", drive->units, jiffy ? " with JiffyDOS " : "", version);
    return ZB_OK;
}

zb_result zb_drive_identify(zb_drive *drive)
{
    const known_drive *known = NULL;
    bool found = false;
    unsigned vector;
    zb_result result = read_word(drive, 0xff40, &drive->rom_signature);
    if (result != ZB_OK) return result;
    drive->greeting[0] = drive->controller_rom[0] = 0; drive->units = drive->sides = 0; drive->is_msd = false; set_model(drive, ZB_FAMILY_UNKNOWN, "unknown drive");
    if (drive->rom_signature == 0xaaaa) {
        /* Only filler there. Plain 1541s have that, but so do the 2031, 8250
         * and SFD-1001, so look at the interrupt vector as well. */
        result = read_word(drive, 0xfffe, &vector);
        if (result != ZB_OK) return result;
        if (vector != 0xfe67) drive->rom_signature = vector;
    }
    for (size_t i = 0; i < sizeof known_drives / sizeof known_drives[0]; i++) if (known_drives[i].signature == drive->rom_signature) known = &known_drives[i];
    if (known) {
        set_model(drive, known->family, known->model);
        if (known->greeting) result = read_greeting(drive, known->greeting, &found);
    }
    for (size_t i = 0; result == ZB_OK && !found && (!known || known->signature == 0x01ba) && i < sizeof greeting_places / sizeof greeting_places[0]; i++)
        result = read_greeting(drive, greeting_places[i], &found);
    if (result != ZB_OK) return result;
    if (found) learn_from_greeting(drive);
    if (strstr(drive->greeting, "M.S.D")) result = look_at_msd(drive);
    else if (!strcmp(drive->model, "unknown drive")) result = ask_for_name(drive);
    if (result != ZB_OK) return result;

    switch (drive->family) {
    case ZB_FAMILY_1541: case ZB_FAMILY_2031: drive->units = drive->sides = 1; break;
    case ZB_FAMILY_157X: drive->units = 1; drive->sides = !strncmp(drive->model, "1570", 4) ? 1 : 2; break;
    case ZB_FAMILY_1581: drive->units = 1; drive->sides = 2; break;
    case ZB_FAMILY_2040: case ZB_FAMILY_4040: case ZB_FAMILY_8050: drive->units = 2; drive->sides = 1; break;
    case ZB_FAMILY_8250: {
        /* Two jumpers on the controller's board say what kind of mechanism it
         * has. It passes them on to the DOS, which keeps them here. */
        int sides = zb_drive_read_memory_byte(drive, 0x10ac), is_80_tracks = sides < 0 ? sides : zb_drive_read_memory_byte(drive, 0x10ea);
        if (is_80_tracks < 0) return (zb_result)is_80_tracks;
        zb_log("device %d: sides %d, 8050 format %d", drive->device, sides, is_80_tracks);
        if (is_80_tracks == 0) { set_model(drive, ZB_FAMILY_4040, "4040 with DOS 2.7"); drive->units = 2; drive->sides = 1; }
        else if (sides == 1) { set_model(drive, ZB_FAMILY_8050, "8050"); drive->units = 2; drive->sides = 1; }
        else if (sides == 2) {
            drive->sides = 2;
            set_model(drive, ZB_FAMILY_8250, "8250 or SFD-1001");
            if (!leave_controller_alone) result = look_at_controller(drive);
            if (result != ZB_OK) return result;
            if (!strcmp(drive->model, "8250 or SFD-1001") && drive->units) set_model(drive, ZB_FAMILY_8250, drive->units == 1 ? "SFD-1001" : "8250");
        }
        break; }
    default: break;
    }
    if (drive->rom_signature == 0xcad5) {
        /* The same drive with two kinds of hard disk: 4 or 6 heads. */
        int heads = zb_drive_read_memory_byte(drive, 0x109d);
        if (heads < 0) return (zb_result)heads;
        if (heads == 4) set_model(drive, ZB_FAMILY_UNKNOWN, "D9060 hard disk");
        if (heads == 6) set_model(drive, ZB_FAMILY_UNKNOWN, "D9090 hard disk");
    }
    if (drive->adapter->is_ieee488 && (drive->family == ZB_FAMILY_1541 || drive->family == ZB_FAMILY_157X || drive->family == ZB_FAMILY_1581))
        set_model(drive, ZB_FAMILY_UNKNOWN, "unknown IEEE-488 drive");     /* those are serial drives */
    zb_log("device %d: signature %04x, \"%s\": %s", drive->device, drive->rom_signature, drive->greeting, drive->model);
    return drive->adapter->needs_recovery ? ZB_TIMEOUT : ZB_OK;
}

zb_result zb_drive_examine(zb_drive *drive, zb_drive_details *details)
{
    unsigned buffer = 0x0300;
    int first_page = 0xc0, pages = 0x20, pieces = 2;
    uint32_t checksum[3], all = 0;
    const char *name;
    zb_result result;
    size_t length = 0;
    memset(details, 0, sizeof *details);
    snprintf(details->controller, sizeof details->controller, "%s", drive->controller_rom);
    switch (drive->family) {
    case ZB_FAMILY_1541: case ZB_FAMILY_2031: break;
    case ZB_FAMILY_157X: case ZB_FAMILY_1581: first_page = 0x80; pages = 0x80; pieces = 1; break;
    case ZB_FAMILY_2040: first_page = 0xe0; pages = 0x10; buffer = FIRST_BUFFER; break;
    case ZB_FAMILY_4040: first_page = 0xd0; pages = 0x10; pieces = 3; buffer = FIRST_BUFFER; break;
    case ZB_FAMILY_8050: case ZB_FAMILY_8250: buffer = FIRST_BUFFER; break;
    default:
        if (drive->rom_signature != 0xcad5) return ZB_OK;
        buffer = FIRST_BUFFER;
    }
    if (strstr(drive->model, "CMD")) return ZB_OK;
    if (drive->family == ZB_FAMILY_4040 && strstr(drive->model, "2.7")) { first_page = 0xc0; pages = 0x20; pieces = 2; }
    result = place_program(drive, buffer, (int)(buffer >> 8), false);
    for (int i = 0; i < pieces && result == ZB_OK; i++) {
        result = check_rom(drive, buffer, first_page + i * pages, pages, &checksum[i]);
        all = i ? zb_crc32_join(all, checksum[i], (size_t)pages * 256) : checksum[0];
    }
    if (result != ZB_OK) return result == ZB_DRIVE_ERROR ? ZB_OK : result;
    if ((name = rom_name(all)) != NULL) { snprintf(details->rom, sizeof details->rom, "%s", name); return ZB_OK; }
    for (int i = 0; i < pieces; i++) {
        name = rom_name(checksum[i]);
        length += (size_t)snprintf(details->rom + length, sizeof details->rom - length, "%s", i == 0 ? "" : i + 1 == pieces ? " and " : ", ");
        if (name) length += (size_t)snprintf(details->rom + length, sizeof details->rom - length, "%s", name);
        else length += (size_t)snprintf(details->rom + length, sizeof details->rom - length, "an unknown version (checksum %08x)", (unsigned)checksum[i]);
    }
    return ZB_OK;
}
