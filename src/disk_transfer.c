/* ZoomBlaster: reading or writing a whole disk, and carrying on when the drive
 * jams.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "disk_transfer.h"
#include "drivecode_1541.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_JAMS_PER_SECTOR = 2, MAX_JAMS_IN_A_ROW = 4, MAX_NO_SHOWS = 2, DRIVE_RESTART_MS = 15000 };
enum { DATA_CHANNEL = 2, CODE_ID_MISMATCH = 11, CODE_NO_SYNC = 3, CODE_MISMATCH = 7, CODE_PROTECTED = 8, DEAD_TRACK_PROBES = 3 };

static zb_result stream_stop(zb_disk_transfer *r);
static void notice(zb_disk_transfer *r, const char *text) { zb_log("%s", text); if (r->on_notice) r->on_notice(r, text); }

/* ---- fast transfer: a small program running inside the drive ----
 * The programs for the 1541 and 1571 are OpenCBM's: "turboread" and "turbowrite" by Joe Forster/STA
 * read and write sectors, "s1" by Michael Klein moves the bytes. */
typedef struct fast_program {
    const uint8_t *code; int length; const uint8_t *serial; int serial_length; const char *start;
    unsigned code_at, serial_at;
} fast_program;
#define PROGRAM(name, serial, start) { drivecode_##name, sizeof drivecode_##name, drivecode_##serial, sizeof drivecode_##serial, start, 0x0500, 0x0700 }

static fast_program fast_program_for(const zb_disk_transfer *r)
{
    /* The MSD's programs are our own. They start with M-E. */
    static const fast_program msd[2] = {
        { drivecode_fastmsd, sizeof drivecode_fastmsd, drivecode_s1_msd, sizeof drivecode_s1_msd, NULL, 0x4800, 0x4d00 },
        { drivecode_fastmsdw, sizeof drivecode_fastmsdw, drivecode_s1_msd, sizeof drivecode_s1_msd, NULL, 0x4800, 0x4d00 } };
    if (r->drive->is_msd) return msd[r->job == ZB_JOB_WRITE];
    static const fast_program programs[3][2] = {
        { PROGRAM(turboread1541, s1, "U4:"), PROGRAM(turbowrite1541, s1, "U4:") },
        { PROGRAM(turboread1571, s1, "U4:"), PROGRAM(turbowrite1571, s1, "U4:") },
        { PROGRAM(fast1581, s1_1581, "U4:"), PROGRAM(fast1581, s1_1581, "U3:") } };
    return programs[r->drive->family == ZB_FAMILY_1581 ? 2 : r->drive->family == ZB_FAMILY_157X][r->job == ZB_JOB_WRITE];
}

static zb_result fast_start(zb_disk_transfer *r)
{
    fast_program program = fast_program_for(r);
    zb_adapter *adapter = r->drive->adapter;
    zb_result result;
    int answer;
    zb_log("starting the fast %s in the drive", r->job == ZB_JOB_WRITE ? "writer" : "reader");
    result = zb_drive_write_memory(r->drive, program.code_at, program.code, program.length);
    if (result == ZB_OK) result = zb_drive_write_memory(r->drive, program.serial_at, program.serial, program.serial_length);
    if (program.start) { if (result == ZB_OK) result = zb_drive_command(r->drive, program.start, -1); }
    else {
        /* Which of the two drives, then start it */
        uint8_t unit = (uint8_t)r->drive->unit, start[5] = { 'M', '-', 'E', (uint8_t)program.code_at, (uint8_t)(program.code_at >> 8) };
        if (result == ZB_OK) result = zb_drive_write_memory(r->drive, program.code_at + 3, &unit, 1);
        if (result == ZB_OK) result = zb_drive_command(r->drive, start, 5);
    }
    if (result != ZB_OK) return result;
    r->fast_running = true;
    answer = zb_bus_wait(adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    return answer < 0 ? (zb_result)answer : ZB_OK;
}

/* Returns an error map value, or a negative zb_result. */
static int fast_read_sector(zb_disk_transfer *r, int track, int sector, uint8_t *data)
{
    uint8_t where[2] = { (uint8_t)track, (uint8_t)sector }, reply[257];
    int got = zb_fast_write(r->drive->adapter, where, 2, ZB_PATIENCE_SHORT_MS);
    if (got < 0) return got;
    got = zb_fast_read(r->drive->adapter, reply, sizeof reply, ZB_PATIENCE_DISK_MS);
    if (got < 0) return got;
    if (got != sizeof reply) { r->drive->adapter->needs_recovery = true; return ZB_DRIVE_SILENT; }
    if (reply[0] > ZB_SECTOR_OK) return reply[0];
    memcpy(data, reply + 1, 256);
    return ZB_SECTOR_OK;
}

static int fast_write_sector(zb_disk_transfer *r, int track, int sector, const uint8_t *data)
{
    uint8_t message[258] = { (uint8_t)track, (uint8_t)sector }, reply;
    int got;
    memcpy(message + 2, data, 256);
    got = zb_fast_write(r->drive->adapter, message, sizeof message, ZB_PATIENCE_DISK_MS);
    if (got < 0) return got;
    got = zb_fast_read(r->drive->adapter, &reply, 1, ZB_PATIENCE_DISK_MS);
    if (got < 0) return got;
    if (got != 1) { r->drive->adapter->needs_recovery = true; return ZB_DRIVE_SILENT; }
    return reply > ZB_SECTOR_OK ? reply : ZB_SECTOR_OK;
}

/* Track 0 tells the program to finish. The very last bit is sent by hand,
 * because the drive stops answering right after it. */
static zb_result fast_stop(zb_disk_transfer *r)
{
    zb_adapter *adapter = r->drive->adapter;
    uint8_t zero = 0;
    int result;
    if (!r->fast_running) return ZB_OK;
    if (adapter->is_ieee488) return stream_stop(r);
    r->fast_running = false;
    result = zb_fast_write(adapter, &zero, 1, ZB_PATIENCE_SHORT_MS);
    for (int bit = 7; result >= 0 && bit >= 0; bit--) {
        result = zb_bus_set_release(adapter, 0, ZB_WIRE_DATA | ZB_WIRE_CLOCK);
        if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_CLOCK, true, ZB_PATIENCE_SHORT_MS);
        if (result >= 0) result = zb_bus_set_release(adapter, ZB_WIRE_DATA, 0);
        if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_CLOCK, false, ZB_PATIENCE_SHORT_MS);
        if (result >= 0) result = zb_bus_set_release(adapter, ZB_WIRE_CLOCK, ZB_WIRE_DATA);
        if (result >= 0 && bit > 0) result = zb_bus_wait(adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    }
    zb_log("fast program finished: %s", result < 0 ? zb_result_text((zb_result)result) : "OK");
    return result < 0 ? (zb_result)result : ZB_OK;
}

/* ---- fast reading with IEEE-488 drives that have a disk controller ----
 * fastieee.a65 runs in the drive and sends the whole disk, track after track,
 * while the controller keeps reading the next sectors. The ZoomFloppy cannot
 * write to the bus right after reading from it, so the program gets all it
 * needs before it starts, and then only talks. */
enum { IEEE_RECORD = 3 + 256, IEEE_PROGRAM_AT = 0x1100, IEEE_2031_PROGRAM_AT = 0x0300, IEEE_MSD_PROGRAM_AT = 0x4800, IEEE_ZONES = 8 };

/* Where the bytes that fastieee.a65 and fastieeew.a65 rely on are in the
 * 8050's DOS 2.5, in DOS 2.7 (8250, SFD-1001, and 8050s that were given it)
 * and in the early 4040's DOS 2.0: the buffers, the job queue, the headers
 * with the disk ID, and the wires. Other DOS versions use standard speed. */
typedef struct rom_bytes { uint16_t address; uint8_t length; uint8_t bytes[16]; } rom_bytes;
static const rom_bytes dos_2_5[] = {
    { 0xd804, 12, { 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x30, 0x31, 0x32, 0x33, 0x40 } },
    { 0xd88f, 13, { 0xa6, 0xab, 0x68, 0x8d, 0x3e, 0x43, 0x9d, 0x03, 0x10, 0x9d, 0x50, 0x43, 0x60 } },
    { 0xd9dc, 16, { 0x0a, 0x0a, 0x0a, 0xa8, 0xa5, 0x13, 0x99, 0x23, 0x10, 0xa5, 0x14, 0x99, 0x24, 0x10, 0xa5, 0x12 } },
    { 0xd9ec, 15, { 0x0a, 0xaa, 0xbd, 0x42, 0x43, 0x99, 0x21, 0x10, 0xbd, 0x43, 0x43, 0x99, 0x22, 0x10, 0x60 } },
    { 0xf44d, 12, { 0x2c, 0x82, 0x02, 0x10, 0xfb, 0xb5, 0xbf, 0x49, 0xff, 0x8d, 0x02, 0x02 } },
};
static const rom_bytes dos_2_7[] = {
    { 0xdbde, 12, { 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x30, 0x31, 0x32, 0x33, 0x40 } },
    { 0xdc69, 13, { 0xa6, 0xab, 0x68, 0x8d, 0x3e, 0x43, 0x9d, 0x03, 0x10, 0x9d, 0x50, 0x43, 0x60 } },
    { 0xddb1, 16, { 0x0a, 0x0a, 0x0a, 0xa8, 0xa5, 0x13, 0x99, 0x23, 0x10, 0xa5, 0x14, 0x99, 0x24, 0x10, 0xa5, 0x12 } },
    { 0xddc1, 15, { 0x0a, 0xaa, 0xbd, 0x42, 0x43, 0x99, 0x21, 0x10, 0xbd, 0x43, 0x43, 0x99, 0x22, 0x10, 0x60 } },
    { 0xc775, 12, { 0x2c, 0x82, 0x02, 0x10, 0xfb, 0xb5, 0xbf, 0x49, 0xff, 0x8d, 0x02, 0x02 } },
};
static const rom_bytes dos_2_0[] = {
    { 0xf100, 11, { 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x30, 0x31, 0x32, 0x33, 0x40 } },
    { 0xef1d, 5, { 0xa9, 0x00, 0x9d, 0x03, 0x10 } },
    { 0xec97, 16, { 0x0a, 0x0a, 0x0a, 0xa8, 0xa5, 0x13, 0x99, 0x23, 0x10, 0xa5, 0x14, 0x99, 0x24, 0x10, 0xa5, 0x12 } },
    { 0xeca7, 15, { 0x0a, 0xaa, 0xbd, 0x40, 0x43, 0x99, 0x21, 0x10, 0xbd, 0x41, 0x43, 0x99, 0x22, 0x10, 0x60 } },
    { 0xd66c, 12, { 0x2c, 0x82, 0x02, 0x10, 0xfb, 0xb5, 0xb5, 0x49, 0xff, 0x8d, 0x02, 0x02 } },
};

/* The 2031 has one processor and the disk side of a 1541: fast2031.a65 needs
 * its timer interrupt, the job queue at $00 with the headers at $06, and the
 * wires at $1800. */
static const rom_bytes dos_2_6_2031[] = {
    { 0xfeb6, 16, { 0x48, 0x8a, 0x48, 0x98, 0x48, 0xad, 0x0d, 0x18, 0x29, 0x02, 0xf0, 0x03, 0x20, 0x81, 0xe8, 0xad } },
    { 0xf2fe, 16, { 0xba, 0x86, 0x49, 0xad, 0x04, 0x1c, 0xad, 0x0c, 0x1c, 0x09, 0x0e, 0x8d, 0x0c, 0x1c, 0xa0, 0x05 } },
    { 0xf30e, 7, { 0xb9, 0x00, 0x00, 0x10, 0x2e, 0xc9, 0xd0 } },
    { 0xf3e1, 16, { 0xa4, 0x3f, 0xb9, 0x00, 0x00, 0x48, 0x10, 0x10, 0x29, 0x78, 0x85, 0x45, 0x98, 0x0a, 0x69, 0x06 } },
    { 0xea17, 10, { 0xa9, 0x59, 0x8d, 0x02, 0x18, 0xa9, 0xff, 0x8d, 0x03, 0x18 } },
};

/* The MSD's DOS 2.3: fastmsdi.a65 and fastmsdiw.a65 need its routine that
 * gives port B to the bus, its jobs in the interrupt, the job queue at $4C00
 * with buffer n at $4000+$100*n, and the bus lines on its ports. */
static const rom_bytes dos_2_3_msd[] = {
    { 0xfe11, 9, { 0x20, 0x33, 0xfe, 0x27, 0x03, 0xa2, 0x80, 0xd0, 0x2e } },
    { 0xfe00, 11, { 0x4f, 0x11, 0x0d, 0x48, 0x8a, 0x48, 0x98, 0x48, 0x20, 0xaa, 0xf2 } },
    { 0xf2ae, 12, { 0xa0, 0x00, 0xb9, 0x00, 0x4c, 0x30, 0x08, 0xc8, 0xc0, 0x0c, 0x90, 0xf6 } },
    { 0xf2ec, 6, { 0xad, 0xa9, 0x4e, 0x18, 0x69, 0x40 } },
    { 0xf214, 10, { 0xa9, 0x3f, 0x85, 0x02, 0xaf, 0x00, 0x4b, 0x2f, 0x02, 0xfa } },
    /* What the writer calls: motor, head, port B to the disk, any header,
     * write protect, checksum, GCR, write, back from GCR; and the DOS's check of the ID. */
    { 0xf733, 6, { 0xad, 0x8a, 0x4e, 0x0d, 0x8b, 0x4e } },
    { 0xf693, 6, { 0xa8, 0xa6, 0xb0, 0xbd, 0x88, 0x4e } },
    { 0xfe1a, 7, { 0x20, 0x33, 0xfe, 0xc7, 0x14, 0x77, 0x03 } },
    { 0xf321, 7, { 0xa2, 0x5a, 0x8e, 0xae, 0x4e, 0xa2, 0x06 } },
    { 0xf7ef, 8, { 0x20, 0x25, 0xfe, 0xa5, 0x01, 0x29, 0x04, 0x60 } },
    { 0xf52a, 8, { 0xa9, 0x00, 0xa8, 0x51, 0x42, 0xc8, 0xd0, 0xfb } },
    { 0xfb28, 8, { 0xad, 0xb1, 0x4e, 0xf0, 0x01, 0x60, 0x85, 0x42 } },
    { 0xf4dc, 8, { 0x20, 0x46, 0xf4, 0xf0, 0x01, 0x60, 0xa2, 0x08 } },
    { 0xf533, 8, { 0xa9, 0x00, 0x85, 0x40, 0x85, 0x42, 0x8d, 0xb0 } },
    { 0xf383, 12, { 0xac, 0xa8, 0x4e, 0xad, 0xab, 0x4e, 0xc9, 0x30, 0xf0, 0x16, 0xb9, 0x24 } },
};

static bool has_rom_bytes(zb_drive *drive, const rom_bytes *list, size_t count)
{
    uint8_t found[16];
    for (size_t i = 0; i < count; i++) {
        if (zb_drive_read_memory(drive, list[i].address, found, list[i].length) != ZB_OK || memcmp(found, list[i].bytes, list[i].length)) {
            zb_log("the ROM is different at %04x, so no fast transfer", list[i].address);
            return false;
        }
    }
    return true;
}

#define COUNT(list) (sizeof list / sizeof list[0])
static bool can_stream(zb_disk_transfer *r)
{
    zb_drive *drive = r->drive;
    if (!r->allow_fast || !drive->adapter->is_ieee488) return false;
    if (drive->is_msd) {
        if (strcmp(r->format->extension, "d64")) return false;
        if (!drive->fast_programs_fit) drive->fast_programs_fit = has_rom_bytes(drive, dos_2_3_msd, COUNT(dos_2_3_msd)) ? 1 : -1;
        return drive->fast_programs_fit > 0;
    }
    if (drive->family != ZB_FAMILY_8050 && drive->family != ZB_FAMILY_8250 && drive->family != ZB_FAMILY_4040 && drive->family != ZB_FAMILY_2031) return false;
    if (!drive->fast_programs_fit) {
        bool fits;
        if (drive->family == ZB_FAMILY_2031) fits = has_rom_bytes(drive, dos_2_6_2031, COUNT(dos_2_6_2031));
        else if (drive->family == ZB_FAMILY_4040) fits = has_rom_bytes(drive, dos_2_0, COUNT(dos_2_0));
        else if (drive->family == ZB_FAMILY_8050) fits = has_rom_bytes(drive, dos_2_5, COUNT(dos_2_5)) || has_rom_bytes(drive, dos_2_7, COUNT(dos_2_7));
        else fits = has_rom_bytes(drive, dos_2_7, COUNT(dos_2_7)) || has_rom_bytes(drive, dos_2_5, COUNT(dos_2_5));
        drive->fast_programs_fit = fits ? 1 : -1;
    }
    return drive->fast_programs_fit > 0;
}

/* From one sector to the next queued. The controller takes whichever comes
 * round first anyway, but needs a few sectors between two jobs: measured on a
 * real 8050, 3 is best for reading and 2 for writing. ZB_IEEE_SKIP tries others. */
enum { READ_SKIP = 3, WRITE_SKIP = 2, READ_SKIP_2031 = 8, WRITE_SKIP_2031 = 8, TURN_2031 = 4, READ_SKIP_MSD = 8, WRITE_SKIP_MSD = 7 };

/* The drives with one processor, which do one job at a time: the 2031 and the MSD */
static bool one_job_at_a_time(const zb_drive *drive) { return drive->family == ZB_FAMILY_2031 || drive->is_msd; }

/* Their DOS needs the disk ID for its jobs, from the disk in it now; and
 * after writing, the new BAM. */
static zb_result initialize_drive(zb_disk_transfer *r)
{
    char command[4];
    snprintf(command, sizeof command, "I%d", r->drive->unit);
    return zb_drive_command(r->drive, command, -1);
}
static int stream_skip(int usual)
{
    const char *text = getenv("ZB_IEEE_SKIP");
    int skip = text ? atoi(text) : 0;
    return skip >= 1 && skip <= 16 ? skip : usual;
}

static zb_result stream_start(zb_disk_transfer *r, int skip, int first, int last, bool initialize)
{
    bool is_2031 = r->drive->family == ZB_FAMILY_2031, is_msd = r->drive->is_msd;
    uint8_t program[1024];
    const uint8_t *code = is_msd ? drivecode_fastmsdi : is_2031 ? drivecode_fast2031 : drivecode_fastieee;
    unsigned at = is_msd ? IEEE_MSD_PROGRAM_AT : is_2031 ? IEEE_2031_PROGRAM_AT : IEEE_PROGRAM_AT;
    unsigned size = is_msd ? sizeof drivecode_fastmsdi : is_2031 ? sizeof drivecode_fast2031 : sizeof drivecode_fastieee;
    uint8_t start[5] = { 'M', '-', 'E', (uint8_t)at, (uint8_t)(at >> 8) };
    unsigned id_at = (r->drive->family == ZB_FAMILY_4040 ? 0x4340 : 0x4342) + 2u * (unsigned)r->drive->unit;
    int zones = 0;
    zb_result result;
    if (size > sizeof program) return ZB_DRIVE_ERROR;
    memcpy(program, code, size);
    program[3] = (uint8_t)r->drive->unit;
    program[4] = (uint8_t)id_at; program[5] = (uint8_t)(id_at >> 8);
    program[6] = (uint8_t)first; program[7] = (uint8_t)last;
    program[8] = (uint8_t)skip;
    memset(program + 9, 0, 2 * IEEE_ZONES);
    for (int track = 1; track <= r->format->tracks; track++) {
        int sectors = zb_format_sectors(r->format, track);
        if (track < r->format->tracks && zb_format_sectors(r->format, track + 1) == sectors) continue;
        if (zones == IEEE_ZONES) return ZB_DRIVE_ERROR;
        program[9 + 2 * zones] = (uint8_t)track; program[10 + 2 * zones] = (uint8_t)sectors;
        zones++;
    }
    zb_log("starting the fast reader in the drive, %d sectors apart", skip);
    result = initialize && one_job_at_a_time(r->drive) ? initialize_drive(r) : ZB_OK;
    if (result == ZB_OK) result = zb_drive_write_memory(r->drive, (int)at, program, (int)size);
    if (result == ZB_OK) result = zb_drive_command(r->drive, start, 5);
    if (result == ZB_OK) r->fast_running = true;
    return result;
}

/* ATN tells the program to stop; UNTALK is harmless to the DOS. */
static zb_result stream_stop(zb_disk_transfer *r)
{
    static const uint8_t untalk = 0x5f;
    int result;
    if (!r->fast_running) return ZB_OK;
    r->fast_running = false;
    result = zb_bus_write(r->drive->adapter, true, false, &untalk, 1, ZB_PATIENCE_SHORT_MS);
    zb_log("fast reader stopped: %s", result < 0 ? zb_result_text((zb_result)result) : "OK");
    return result < 0 ? (zb_result)result : ZB_OK;
}

/* One sector as the program sends it. The ZoomFloppy gives up after about a
 * second without a byte; then nothing was taken, and it can simply wait again. */
static zb_result stream_record(zb_disk_transfer *r, uint8_t *record)
{
    zb_transport *transport = r->drive->adapter->transport;
    uint64_t started = transport->now_ms(transport);
    for (;;) {
        int got = zb_bus_read(r->drive->adapter, record, IEEE_RECORD, ZB_PATIENCE_SHORT_MS);
        if (got < 0) return (zb_result)got;
        if (got == IEEE_RECORD) return ZB_OK;
        if (got > 0) { zb_log("only %d bytes of a sector came", got); return ZB_DRIVE_SILENT; }
        if (zb_cancel_now) return ZB_CANCELLED;
        if (transport->now_ms(transport) - started > ZB_PATIENCE_DISK_MS) return ZB_DRIVE_SILENT;
    }
}

/* Reads or compares tracks FIRST to LAST. Sectors not reached stay unread.
 * Each track comes whole, its sectors in the order the drive read them. */
static zb_result stream_tracks(zb_disk_transfer *r, int first, int last, bool initialize)
{
    zb_transport *transport = r->drive->adapter->transport;
    uint8_t record[IEEE_RECORD];
    zb_result result = stream_start(r, stream_skip(r->drive->is_msd ? READ_SKIP_MSD : r->drive->family == ZB_FAMILY_2031 ? READ_SKIP_2031 : READ_SKIP), first, last, initialize);
    for (int track = first; result == ZB_OK && track <= last; track++) {
        int sectors = zb_format_sectors(r->format, track);
        bool seen[64] = { false };
        uint64_t began = transport->now_ms(transport);
        for (int i = 0; result == ZB_OK && i < sectors; i++) {
            int sector, block, code;
            if (zb_cancel_now) { result = ZB_CANCELLED; break; }
            result = stream_record(r, record);
            if (result != ZB_OK) break;
            sector = record[1];
            if (record[0] != track || sector >= sectors || seen[sector]) {
                zb_log("expected a sector of track %d, the drive sent %d/%d", track, record[0], sector);
                result = ZB_DRIVE_SILENT; break;
            }
            seen[sector] = true;
            block = zb_format_block(r->format, track, sector);
            code = record[2];
            if (code == ZB_SECTOR_OK && r->job == ZB_JOB_READ) memcpy(r->data + 256 * (size_t)block, record + 3, 256);
            else if (code == ZB_SECTOR_OK && memcmp(r->data + 256 * (size_t)block, record + 3, 256)) {
                zb_log("%d/%d: reads fine, but is not what was written", track, sector);
                code = CODE_MISMATCH;
            } else if (code != ZB_SECTOR_OK) zb_log("%d/%d: the controller says %d", track, sector, code);
            r->codes[block] = (uint8_t)(code ? code : ZB_SECTOR_NOT_READY);
            if (r->on_sector) r->on_sector(r, track, sector, r->codes[block]);
        }
        if (result == ZB_OK) zb_log("track %d: %d ms", track, (int)(transport->now_ms(transport) - began));
    }
    if (result == ZB_OK) {
        r->fast_running = false;                           /* it ended by itself after the last track */
        /* The 2031's program used the buffer where its DOS keeps the BAM. */
        if (r->drive->family == ZB_FAMILY_2031) result = initialize_drive(r);
    } else if (stream_stop(r) != ZB_OK) r->drive->adapter->needs_recovery = true;
    return result;
}

static zb_result stream_disk(zb_disk_transfer *r) { return stream_tracks(r, 1, r->format->tracks, true); }
static zb_result stream_write_some(zb_disk_transfer *r, const bool *wanted);
static zb_result stream_write(zb_disk_transfer *r) { return stream_write_some(r, NULL); }

/* Writing the whole disk: fastieeew.a65 takes the sectors one after the
 * other and lets the controller write them, without the DOS's check after
 * each one. At the end it says which jobs did not go well; reading the disk
 * back is the real check. The ZoomFloppy holds back the last byte of each
 * write until the next one, so the end mark is followed by a spare byte. */
enum { IEEE_WRITE_RECORD = 2 + 256, IEEE_KEPT = 48, IEEE_REPORT = 2 + 3 * IEEE_KEPT, CODE_WRITE_PROTECTED = 8 };

/* The program pulls NDAC as soon as it listens; until then the ZoomFloppy
 * would find nobody there. */
static zb_result stream_wait_for_listener(zb_disk_transfer *r)
{
    zb_transport *transport = r->drive->adapter->transport;
    uint64_t give_up = transport->now_ms(transport) + ZB_PATIENCE_SHORT_MS;
    for (;;) {
        int lines = zb_bus_poll(r->drive->adapter);
        if (lines < 0) return (zb_result)lines;
        if (lines & 0x01) return ZB_OK;                         /* NDAC */
        if (transport->now_ms(transport) >= give_up) return ZB_DRIVE_SILENT;
        transport->sleep_ms(transport, 2);
    }
}

/* The order the 2031 writes a track in: each time the first sector not yet
 * written that is at least SKIP after the last one, as fast2031.a65 reads. */
static int next_2031_sector(bool *done, int sectors, int after, int skip)
{
    int sector = (after + skip) % sectors;
    while (done[sector]) sector = (sector + 1) % sectors;
    done[sector] = true;
    return sector;
}

/* The MSD's writer needs about 60 ms from one sector to the next (measured
 * on a real SD-2: 63 ms apart works, 57 ms does not), so the sectors are
 * further apart where more of them pass by in a turn. */
enum { MSD_WRITE_GAP_US = 63000, TURN_US = 200000 };
static int msd_write_skip(int sectors)
{
    if (stream_skip(0)) return stream_skip(0);
    return (MSD_WRITE_GAP_US * sectors + TURN_US - 1) / TURN_US;
}

/* WANTED: which blocks to write; NULL for all of them. */
static zb_result stream_write_some(zb_disk_transfer *r, const bool *wanted)
{
    zb_transport *transport = r->drive->adapter->transport;
    bool is_2031 = r->drive->family == ZB_FAMILY_2031, is_msd = r->drive->is_msd, one_at_a_time = one_job_at_a_time(r->drive);
    uint8_t program[1024];
    const uint8_t *code = is_msd ? drivecode_fastmsdiw : is_2031 ? drivecode_fast2031w : drivecode_fastieeew;
    unsigned at = is_msd ? IEEE_MSD_PROGRAM_AT : is_2031 ? IEEE_2031_PROGRAM_AT : IEEE_PROGRAM_AT;
    unsigned size = is_msd ? sizeof drivecode_fastmsdiw : is_2031 ? sizeof drivecode_fast2031w : sizeof drivecode_fastieeew;
    uint8_t start[5] = { 'M', '-', 'E', (uint8_t)at, (uint8_t)(at >> 8) };
    uint8_t record[IEEE_WRITE_RECORD], report[IEEE_REPORT];
    static const uint8_t end[2] = { 0, 0xff };
    unsigned id_at = (r->drive->family == ZB_FAMILY_4040 ? 0x4340 : 0x4342) + 2u * (unsigned)r->drive->unit;
    int skip = stream_skip(is_msd ? WRITE_SKIP_MSD : is_2031 ? WRITE_SKIP_2031 : WRITE_SKIP), blocks = zb_format_blocks(r->format), got = 0, last = -skip;
    zb_result result;
    if (size > sizeof program) return ZB_DRIVE_ERROR;
    memcpy(program, code, size);
    if (is_msd) program[3] = (uint8_t)r->drive->unit;
    else if (!is_2031) {
        program[3] = (uint8_t)r->drive->unit;
        program[4] = (uint8_t)id_at; program[5] = (uint8_t)(id_at >> 8);
    }
    if (is_msd) zb_log("starting the fast writer in the drive, %d to %d sectors apart", msd_write_skip(17), msd_write_skip(21));
    else zb_log("starting the fast writer in the drive, %d sectors apart", skip);
    result = one_at_a_time ? initialize_drive(r) : ZB_OK;
    if (result == ZB_OK) result = zb_drive_write_memory(r->drive, (int)at, program, (int)size);
    if (result == ZB_OK) result = zb_drive_command(r->drive, start, 5);
    if (result == ZB_OK) { r->fast_running = true; result = stream_wait_for_listener(r); }
    for (int track = 1; result == ZB_OK && track <= r->format->tracks; track++) {
        int sectors = zb_format_sectors(r->format, track), these = 0;
        bool done[64] = { false };
        int order[64], count = 0;
        uint64_t began = transport->now_ms(transport);
        for (int sector = 0; sector < sectors; sector++) {
            done[sector] = wanted && !wanted[zb_format_block(r->format, track, sector)];
            these += !done[sector];
        }
        if (!these) continue;
        if (track > 1) last += TURN_2031;
        /* 0, SKIP, 2*SKIP ... then 1, 1+SKIP ...: the jobs that wait are spread
         * round the track. The 2031 and the MSD do one job at a time. */
        if (is_msd) skip = msd_write_skip(sectors);
        if (one_at_a_time) while (count < these) order[count++] = last = next_2031_sector(done, sectors, last, skip);
        else for (int round = 0; round < skip; round++) for (int sector = round; sector < sectors; sector += skip) if (!done[sector]) order[count++] = sector;
        for (int i = 0; result == ZB_OK && i < count; i++) {
            int sector = order[i], block = zb_format_block(r->format, track, sector);
            if (zb_cancel_now) { result = ZB_CANCELLED; break; }
            record[0] = (uint8_t)track; record[1] = (uint8_t)sector;
            memcpy(record + 2, r->data + 256 * (size_t)block, 256);
            got = zb_bus_write(r->drive->adapter, false, false, record, IEEE_WRITE_RECORD, ZB_PATIENCE_DISK_MS);
            if (got < 0) result = (zb_result)got;
            else if (got != IEEE_WRITE_RECORD) result = ZB_DRIVE_SILENT;
            else if (r->on_sector) r->on_sector(r, track, sector, ZB_SECTOR_OK);
        }
        if (result == ZB_OK) zb_log("track %d: %d ms", track, (int)(transport->now_ms(transport) - began));
    }
    if (result == ZB_OK) {
        got = zb_bus_write(r->drive->adapter, false, false, end, 2, ZB_PATIENCE_DISK_MS);
        result = got < 0 ? (zb_result)got : got == 2 ? ZB_OK : ZB_DRIVE_SILENT;
    }
    /* The answer comes when the last jobs are done. */
    for (uint64_t give_up = transport->now_ms(transport) + ZB_PATIENCE_DISK_MS; result == ZB_OK; ) {
        got = zb_bus_read(r->drive->adapter, report, IEEE_REPORT, ZB_PATIENCE_SHORT_MS);
        if (got < 0) result = (zb_result)got;
        else if (got == IEEE_REPORT) break;
        else if (got > 0 || transport->now_ms(transport) >= give_up) result = ZB_DRIVE_SILENT;
    }
    if (result != ZB_OK) {
        if (stream_stop(r) != ZB_OK) r->drive->adapter->needs_recovery = true;
        return result;
    }
    r->fast_running = false;                               /* it ended by itself */
    /* The DOS must read the new BAM. */
    if (one_at_a_time && initialize_drive(r) != ZB_OK) r->drive->adapter->needs_recovery = true;
    for (int block = 0; block < blocks; block++) if (!wanted || wanted[block]) r->codes[block] = ZB_SECTOR_OK;
    zb_log("the fast writer says: %d jobs went wrong%s", report[0], report[1] ? ", and more" : "");
    for (int i = 0; i < report[0] && i < IEEE_KEPT; i++) {
        const uint8_t *entry = report + 2 + 3 * i;
        if (entry[0] < 1 || entry[0] > r->format->tracks || entry[1] >= zb_format_sectors(r->format, entry[0])) continue;
        r->codes[zb_format_block(r->format, entry[0], entry[1])] = entry[2] ? entry[2] : ZB_SECTOR_NOT_READY;
        zb_log("%d/%d: the controller says %d", entry[0], entry[1], entry[2]);
        if (entry[2] == CODE_WRITE_PROTECTED) r->write_protected = true;
    }
    return r->write_protected ? ZB_DRIVE_ERROR : ZB_OK;
}

/* ---- standard transfer: plain DOS commands, works on every drive ---- */
static int standard_read_sector(zb_disk_transfer *r, int track, int sector, uint8_t *data)
{
    char command[32];
    zb_result result;
    int status;
    snprintf(command, sizeof command, "U1:%d %d %d %d", DATA_CHANNEL, r->drive->unit, track, sector);
    result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return status;
    if (status >= 20) { zb_log("%d/%d: %s", track, sector, r->drive->status_text); return zb_error_code_from_dos(status); }
    snprintf(command, sizeof command, "B-P:%d 0", DATA_CHANNEL);
    result = zb_drive_command(r->drive, command, -1);
    if (result == ZB_OK) result = zb_drive_read_channel(r->drive, DATA_CHANNEL, data, 256);
    return result == ZB_OK ? ZB_SECTOR_OK : (int)result;
}

/* The sector goes into the drive's buffer first; U2 puts it on the disk. */
static int standard_write_sector(zb_disk_transfer *r, int track, int sector, const uint8_t *data)
{
    char command[32];
    zb_result result;
    int status;
    result = zb_drive_fill_buffer(r->drive, DATA_CHANNEL, data);
    snprintf(command, sizeof command, "U2:%d %d %d %d", DATA_CHANNEL, r->drive->unit, track, sector);
    if (result == ZB_OK) result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return status;
    if (status >= 20) { zb_log("%d/%d: %s", track, sector, r->drive->status_text); return zb_error_code_from_dos(status); }
    return ZB_SECTOR_OK;
}

/* ---- keeping going ---- */
static zb_result prepare_drive(zb_disk_transfer *r, bool fast, bool first_time)
{
    char command[8];
    zb_result result;
    int status;
    if (!strcmp(r->format->extension, "d71") || (fast && r->drive->family == ZB_FAMILY_157X)) {
        /* 1571: use both sides. The fast programs need this mode for any disk. */
        result = zb_drive_command(r->drive, "U0>M1", -1);
        if (result != ZB_OK) return result;
    }
    snprintf(command, sizeof command, "I%d", r->drive->unit);
    result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    zb_log("initialize: %s", r->drive->status_text);
    if (status >= 20 && first_time) {
        if (status == 21 || status == 74) return ZB_DRIVE_ERROR;
        if (r->job == ZB_JOB_READ) notice(r, "The directory track has a problem. Trying to read the disk anyway.");
    }
    if (r->job == ZB_JOB_WRITE && (r->drive->family == ZB_FAMILY_1541 || r->drive->family == ZB_FAMILY_157X)) {
        /* The DOS refuses to write (73) if the old directory names another DOS
         * version. That does not matter here: the directory is replaced too. */
        static const uint8_t usual_version = 'A';
        result = zb_drive_write_memory(r->drive, 0x0101, &usual_version, 1);
        if (result != ZB_OK) return result;
    }
    if (fast && r->drive->adapter->is_ieee488) return ZB_OK;
    if (fast) return fast_start(r);
    result = zb_drive_open(r->drive, DATA_CHANNEL, "#");
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_SHORT_MS);
    if (status < 0) return (zb_result)status;
    r->channel_open = status < 20;
    return r->channel_open ? ZB_OK : ZB_DRIVE_ERROR;
}

static bool is_jam(int result)
{ return result == ZB_TIMEOUT || result == ZB_STALLED || result == ZB_USB_ERROR || result == ZB_DRIVE_SILENT || result == ZB_STUCK; }

/* Something got stuck. Reset the bus, wait for the drive to start up again and
 * get ready again. Gives up with ZB_STUCK if the drive comes back but keeps
 * jamming, and with ZB_DRIVE_SILENT if it does not even come back. */
static zb_result unstick(zb_disk_transfer *r, bool fast)
{
    zb_result result;
    int no_shows = 0;
    do {
        r->jams++; r->fast_running = r->channel_open = false;
        if (++r->jams_in_a_row > MAX_JAMS_IN_A_ROW) return ZB_STUCK;
        notice(r, "The drive stopped answering. Resetting it and carrying on.");
        result = zb_adapter_recover(r->drive->adapter, "the drive stopped answering");
        if (result != ZB_OK) return result == ZB_STUCK ? ZB_DRIVE_SILENT : result;
        result = zb_drive_wait_until_ready(r->drive, DRIVE_RESTART_MS);
        if (is_jam(result) && ++no_shows >= MAX_NO_SHOWS) return ZB_DRIVE_SILENT;
        if (result == ZB_OK) result = prepare_drive(r, fast, false);
    } while (is_jam(result));
    return result;
}

/* Reads, writes or compares one sector, depending on the job. */
static int attempt_sector(zb_disk_transfer *r, int track, int sector, uint8_t *block_data, bool fast)
{
    uint8_t found[256];
    int code;
    if (r->job == ZB_JOB_WRITE)
        return fast ? fast_write_sector(r, track, sector, block_data) : standard_write_sector(r, track, sector, block_data);
    code = fast ? fast_read_sector(r, track, sector, found) : standard_read_sector(r, track, sector, found);
    if (code != ZB_SECTOR_OK) return code;
    if (r->job == ZB_JOB_READ) memcpy(block_data, found, 256);
    else if (memcmp(block_data, found, 256)) { zb_log("%d/%d: reads fine, but is not what was written", track, sector); return CODE_MISMATCH; }
    return code;
}

/* Handles one sector, surviving jams. Sets codes[block]; returns ZB_OK unless
 * the whole job has to stop. */
static zb_result do_sector(zb_disk_transfer *r, int track, int sector, bool *fast)
{
    int block = zb_format_block(r->format, track, sector);
    for (int jams_here = 0;;) {
        zb_result result;
        int code = ZB_SECTOR_OK;
        if (zb_cancel_now) return ZB_CANCELLED;
        /* The DOS looks at whichever sector header passes first. If that one
         * has a foreign disk ID, it blames the sector it was asked for, healthy
         * or not. Asking again at another moment tells the two apart. */
        for (int attempt = 0; attempt == 0 || (code == CODE_ID_MISMATCH && attempt < 4); attempt++) {
            if (attempt) r->drive->adapter->transport->sleep_ms(r->drive->adapter->transport, 35 * attempt);
            code = attempt_sector(r, track, sector, r->data + 256 * (size_t)block, *fast);
        }
        if (code >= 0) {
            r->jams_in_a_row = 0;
            r->codes[block] = (uint8_t)code;
            if (r->job == ZB_JOB_WRITE && code == CODE_PROTECTED) { r->write_protected = true; return ZB_DRIVE_ERROR; }
            return ZB_OK;
        }
        if (!is_jam(code)) return (zb_result)code;
        zb_log("JAM at track %d sector %d: %s", track, sector, zb_result_text((zb_result)code));
        result = unstick(r, *fast);
        if (result == ZB_STUCK && *fast) {
            notice(r, "Fast transfer keeps getting stuck. Switching to standard speed.");
            *fast = false; r->jams_in_a_row = 0;
            result = unstick(r, false);
        }
        if (result != ZB_OK) return result;
        if (++jams_here >= MAX_JAMS_PER_SECTOR) { r->codes[block] = ZB_SECTOR_NOT_READY; return ZB_OK; }
    }
}

/* How many sectors to skip ahead, so the next one is just coming round when
 * the last one has been sent. A sector that is just missed costs a whole turn
 * of the disk. The serial drives' numbers were measured on the simulated 1541,
 * plus a little margin. IEEE-488 drives are tuned while reading; see below. */
enum { TURN_MS = 200, FIRST_GAP_MS = 124, LONGEST_GAP_MS = 185, GAP_TOO_SHORT_MS = 20, SMALLEST_GAP_MS = 40 };

/* A real SFD-1001 needs more than 110 ms for writing. */
static const int write_gaps[] = { 150, 165, 180 };

/* With the fast programs the same holds. Measured on simulated drives: a 1571
 * needs about 90 ms between two sectors for reading and 100 for writing, and a
 * 1541 about 180, so these have some margin. A drive that still misses sectors
 * gets a longer gap, and in the end the old way: three sectors further, one
 * turn later. That works with any drive. */
enum { FAST_1571_READ_GAP_MS = 110, FAST_1571_WRITE_GAP_MS = 120, FAST_1541_GAP_MS = 186, FAST_LONGER_MS = 20, NEXT_TURN = 0 };

static int interleave_for(const zb_disk_transfer *r, bool fast, int sectors)
{
    /* The 1581 has the whole side in its memory. */
    if (fast && r->drive->family == ZB_FAMILY_1581) return 1;
    if (fast) return r->fast_gap_ms == NEXT_TURN ? 3 : (r->fast_gap_ms * sectors + TURN_MS - 1) / TURN_MS;
    if (!r->drive->adapter->is_ieee488) return r->job == ZB_JOB_WRITE ? 14 : 10;
    return (r->gap_ms * sectors + TURN_MS - 1) / TURN_MS;
}

/* Compares a track's time with what it should have been. If sectors were
 * missed, the next track gets a gap that is one sector longer. A real SFD-1001
 * was found to need more than 96 ms. */
static void tune_gap(zb_disk_transfer *r, int track, int sectors, int steps, uint64_t elapsed_ms)
{
    int average, expected = interleave_for(r, false, sectors) * TURN_MS / sectors;
    if (steps < 8) return;
    average = (int)(elapsed_ms / (uint64_t)steps);
    if (average <= expected + GAP_TOO_SHORT_MS || r->gap_ms == SMALLEST_GAP_MS) return;
    r->gap_ms = expected + TURN_MS / sectors + 1;
    /* Too slow to catch any sector in the same turn: then shorter is better. */
    if (r->gap_ms > LONGEST_GAP_MS) r->gap_ms = SMALLEST_GAP_MS;
    zb_log("TUNING: track %d took %d ms per sector instead of %d; new gap %d ms", track, average, expected, r->gap_ms);
}

static void tune_fast_gap(zb_disk_transfer *r, int track, int sectors, int steps, uint64_t elapsed_ms)
{
    int average, expected = interleave_for(r, true, sectors) * TURN_MS / sectors;
    if (steps < 8 || r->fast_gap_ms == NEXT_TURN || r->drive->family == ZB_FAMILY_1581) return;
    average = (int)(elapsed_ms / (uint64_t)steps);
    if (average <= expected + GAP_TOO_SHORT_MS) return;
    r->fast_gap_ms = r->fast_gap_ms + FAST_LONGER_MS < LONGEST_GAP_MS ? r->fast_gap_ms + FAST_LONGER_MS : NEXT_TURN;
    zb_log("TUNING: track %d took %d ms per sector instead of %d; new fast gap %d ms", track, average, expected, r->fast_gap_ms);
}

/* Writing to IEEE-488 drives cannot be judged the same way, because most wait one more turn
 * to check each sector. So the first tracks each try another gap, and the rest
 * of the disk uses the one that was fastest. */
static void try_write_gaps(zb_disk_transfer *r, int track, int steps, uint64_t elapsed_ms)
{
    enum { GAPS = sizeof write_gaps / sizeof write_gaps[0] };
    int average;
    if (steps < 8 || r->gaps_tried >= GAPS) return;
    average = (int)(elapsed_ms / (uint64_t)steps);
    zb_log("TUNING: track %d took %d ms per sector with a gap of %d ms", track, average, r->gap_ms);
    if (!r->best_average_ms || average < r->best_average_ms) { r->best_average_ms = average; r->best_gap_ms = r->gap_ms; }
    r->gaps_tried++;
    r->gap_ms = r->gaps_tried < GAPS ? write_gaps[r->gaps_tried] : r->best_gap_ms;
    if (r->gaps_tried == GAPS) zb_log("TUNING: using a gap of %d ms from here on", r->gap_ms);
}

/* "No sync" means the drive found nothing at all on the track. Each sector of
 * such a track costs about ten seconds, so after a few of them, and not one
 * good sector, the rest get the same verdict until the next go at the disk. */
static zb_result do_tracks(zb_disk_transfer *r, bool *fast, bool only_bad)
{
    for (int track = 1; track <= r->format->tracks; track++) {
        int sectors = zb_format_sectors(r->format, track), first = zb_format_block(r->format, track, 0), sector = 0;
        bool visited[64] = { false };
        int no_sync = 0, others = 0, steps = 0, jams_before = r->jams;
        uint64_t first_done = 0, last_done = 0;
        int skip = interleave_for(r, *fast, sectors);
        for (int count = 0; count < sectors; count++, sector = (sector + skip) % sectors) {
            zb_result result;
            while (visited[sector]) sector = (sector + 1) % sectors;
            visited[sector] = true;
            if (only_bad && r->codes[first + sector] == ZB_SECTOR_OK) { others++; continue; }
            if (no_sync >= DEAD_TRACK_PROBES && !others) {
                if (no_sync++ == DEAD_TRACK_PROBES) zb_log("track %d: nothing found on it, skipping the rest", track);
                r->codes[first + sector] = CODE_NO_SYNC;
            } else {
                result = do_sector(r, track, sector, fast);
                if (result != ZB_OK) return result;
                if (r->codes[first + sector] == CODE_NO_SYNC) no_sync++; else others++;
                last_done = r->drive->adapter->transport->now_ms(r->drive->adapter->transport);
                if (count == 0) first_done = last_done; else steps++;
                if (r->codes[first + sector] != ZB_SECTOR_OK) steps = -1000;     /* says nothing about the gap */
            }
            if (r->on_sector) r->on_sector(r, track, sector, r->codes[first + sector]);
        }
        if (*fast && !only_bad && r->jams == jams_before) tune_fast_gap(r, track, sectors, steps, last_done - first_done);
        if (!*fast && !only_bad && r->jams == jams_before && r->drive->adapter->is_ieee488) {
            if (r->job == ZB_JOB_WRITE) try_write_gaps(r, track, steps, last_done - first_done);
            else tune_gap(r, track, sectors, steps, last_done - first_done);
        }
    }
    return ZB_OK;
}

static bool any_bad(const zb_disk_transfer *r)
{
    int blocks = zb_format_blocks(r->format);
    for (int i = 0; i < blocks; i++) if (r->codes[i] != ZB_SECTOR_OK) return true;
    return false;
}

/* The 1571's fast programs use routines from the drive's own ROM. They sit in
 * the same places in 310654-03 and 310654-05. Any other ROM is fine too if the
 * same bytes are there; if not, standard transfer works with all of them. */
static bool has_1571_routines(zb_drive *drive)
{
    static const struct { uint16_t address; uint8_t bytes[16]; } routines[] = {          /* none may cross a page: M-R cannot */
        { 0x960d, { 0x20, 0x00, 0x96, 0x2c, 0x0f, 0x18, 0x30, 0xfb, 0xad, 0x01, 0x1c, 0xaa, 0xbd, 0x0d, 0xa0, 0x85 } },     /* read a sector */
        { 0x970f, { 0xa5, 0x12, 0x85, 0x16, 0xa5, 0x13, 0x85, 0x17, 0xa0, 0x00, 0xb1, 0x32, 0x85, 0x18, 0xc8, 0xb1 } },     /* find a sector */
        { 0x9775, { 0x20, 0xe9, 0xf5, 0x85, 0x3a, 0xad, 0x00, 0x1c, 0x29, 0x10, 0xd0, 0x05, 0xa9, 0x08, 0x4c, 0xb5 } },     /* write a sector */
        { 0x97d9, { 0x18, 0x30, 0xfb, 0xad, 0x0c, 0x1c, 0x09, 0xe0, 0x8d, 0x0c, 0x1c, 0xa9, 0x00, 0x8d, 0x03, 0x1c } },     /* its end; after $97e8 they differ */
        { 0x99b5, { 0xa4, 0x3f, 0x99, 0x00, 0x00, 0xa5, 0x50, 0xf0, 0x03, 0x20, 0xf9, 0x97, 0x20, 0x8f, 0xf9, 0xa6 } },     /* end a job */
        { 0xd57d, { 0x8d, 0x4d, 0x02, 0x95, 0x00, 0x9d, 0x5b, 0x02, 0x60, 0xa9, 0x80, 0xd0, 0x02, 0xa9, 0x90, 0x05 } },     /* start a job */
        { 0xd600, { 0xac, 0x99, 0x02, 0xad, 0x9a, 0x02, 0x38, 0xf9, 0xdb, 0xfe, 0x8d, 0x9a, 0x02, 0xb9, 0xdb, 0xfe } },     /* try beside the track */
        { 0xd6a6, { 0xa5, 0x6a, 0x29, 0x3f, 0xa8, 0xad, 0x6d, 0x02, 0x4d, 0x00, 0x1c, 0x8d, 0x00, 0x1c, 0xbd, 0x5b } },     /* try again */
    };
    uint8_t found[16];
    if (drive->fast_programs_fit) return drive->fast_programs_fit > 0;
    drive->fast_programs_fit = -1;
    for (size_t i = 0; i < sizeof routines / sizeof routines[0]; i++) {
        if (zb_drive_read_memory(drive, routines[i].address, found, 16) != ZB_OK || memcmp(found, routines[i].bytes, 16)) {
            zb_log("the ROM is different at %04x, so no fast transfer", routines[i].address);
            return false;
        }
    }
    drive->fast_programs_fit = 1;
    return true;
}

bool zb_has_fast_1571(zb_disk_transfer *r)
{
    bool first_look = !r->drive->fast_programs_fit;
    if (r->drive->sides != 2) return false;
    if (has_1571_routines(r->drive)) return true;
    if (first_look) notice(r, "Fast transfer does not fit this drive's ROM. Using standard speed, which takes much longer.");
    return false;
}

static bool can_be_fast(zb_disk_transfer *r)
{
    if (!r->allow_fast || r->drive->adapter->is_ieee488) return false;
    if (r->drive->family == ZB_FAMILY_157X) return zb_has_fast_1571(r);
    if (r->drive->family == ZB_FAMILY_1581) return true;
    if (r->drive->is_msd) return !strcmp(r->format->extension, "d64");
    return r->drive->family == ZB_FAMILY_1541 && !strcmp(r->format->extension, "d64");
}

/* The DOS of the 2040, 3040 and 4040 writes its copy of the BAM (track 18
 * sector 0) to the disk whenever a direct-access channel closes, changed or
 * not; later DOS versions write it only when it changed. After an image has
 * been written, that copy still belongs to the old disk. "I" first: it lets go
 * of the channel without writing anything, and reads the new BAM from the disk. */
static bool writes_bam_on_every_close(const zb_drive *drive)
{ return drive->family == ZB_FAMILY_2040 || drive->family == ZB_FAMILY_4040; }

static zb_result let_go_without_writing(zb_disk_transfer *r)
{
    char command[8];
    int status;
    zb_result result;
    snprintf(command, sizeof command, "I%d", r->drive->unit);
    result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    zb_log("initialize before closing, so the old BAM is not written back: %s", r->drive->status_text);
    return ZB_OK;
}

/* Ends whatever runs in the drive, so that another job can begin. */
static zb_result finish_job(zb_disk_transfer *r)
{
    zb_result result = fast_stop(r);
    if (result == ZB_OK && r->channel_open) {
        r->channel_open = false;
        if (writes_bam_on_every_close(r->drive)) result = let_go_without_writing(r);
        if (result == ZB_OK) result = zb_drive_close(r->drive, DATA_CHANNEL);
    }
    return result;
}

/* Gets the drive ready for a job. *fast becomes false if fast transfer turns
 * out not to work. */
static zb_result start_job(zb_disk_transfer *r, zb_transfer_job job, bool *fast, bool first_time)
{
    zb_result result = finish_job(r);
    r->job = job;
    if (result == ZB_OK) result = prepare_drive(r, *fast, first_time);
    if (is_jam(result)) { zb_log("JAM while getting ready: %s", zb_result_text(result)); result = unstick(r, *fast); }
    if (result == ZB_STUCK && *fast) { *fast = false; r->jams_in_a_row = 0; result = unstick(r, false); }
    return result;
}

static zb_result do_job(zb_disk_transfer *r, zb_transfer_job job, bool *fast, bool only_bad, bool first_time)
{
    zb_result result;
    if (r->on_job) r->on_job(r, job, only_bad);
    r->fast_gap_ms = r->drive->family != ZB_FAMILY_157X ? FAST_1541_GAP_MS : job == ZB_JOB_WRITE ? FAST_1571_WRITE_GAP_MS : FAST_1571_READ_GAP_MS;
    r->gap_ms = job == ZB_JOB_WRITE ? write_gaps[0] : FIRST_GAP_MS; r->gaps_tried = r->best_average_ms = 0;
    result = start_job(r, job, fast, first_time);
    if (result == ZB_OK && *fast && r->drive->adapter->is_ieee488) {
        result = job == ZB_JOB_WRITE ? stream_write(r) : stream_disk(r);
        if (!is_jam(result)) return result;
        /* What was read is kept; the rest at standard speed. */
        zb_log("JAM in the fast reader: %s", zb_result_text(result));
        notice(r, "Fast transfer stopped working. Carrying on at standard speed.");
        *fast = false; r->jams_in_a_row = 0;
        result = unstick(r, false);
        return result == ZB_OK ? do_tracks(r, fast, true) : result;
    }
    return result == ZB_OK ? do_tracks(r, fast, only_bad) : result;
}

/* Leaves the drive idle. Trouble here does not spoil what was done. */
static void leave_drive(zb_disk_transfer *r, zb_result result)
{
    if (result == ZB_OK) {
        zb_result ending = finish_job(r);
        if (ending != ZB_OK) { zb_log("tidying up: %s", zb_result_text(ending)); r->drive->adapter->needs_recovery = true; }
    } else if (r->fast_running) {
        r->drive->adapter->needs_recovery = true;        /* only a reset ends the drive's program now */
    }
}

static void start_transfer(zb_disk_transfer *r, bool fast)
{
    r->jams = r->jams_in_a_row = r->rewritten = 0;
    r->fast_running = r->channel_open = r->write_protected = false;
    r->tracks_streamed = r->tracks_failed = false;
    r->used_fast = fast;
    memset(r->codes, ZB_SECTOR_UNREAD, (size_t)zb_format_blocks(r->format));
}

zb_result zb_read_disk(zb_disk_transfer *r)
{
    bool fast = can_be_fast(r) || can_stream(r);
    zb_result result;
    start_transfer(r, fast);
    memset(r->data, 0, 256 * (size_t)zb_format_blocks(r->format));
    result = do_job(r, ZB_JOB_READ, &fast, false, true);
    /* Bad sectors get a second look at standard speed, where the drive's own
     * DOS does the trying. */
    for (int attempt = 0; result == ZB_OK && any_bad(r) && attempt < r->retries; attempt++) {
        if (attempt == 0) notice(r, "Having another go at the bad sectors.");
        fast = false;
        result = do_job(r, ZB_JOB_READ, &fast, true, false);
    }
    leave_drive(r, result);
    return result;
}

static int count_wrong(const zb_disk_transfer *r)
{
    int wrong = 0;
    for (int i = zb_format_blocks(r->format) - 1; i >= 0; i--) wrong += r->codes[i] != ZB_SECTOR_OK;
    return wrong;
}

zb_result zb_write_disk(zb_disk_transfer *r)
{
    bool fast = can_be_fast(r) || can_stream(r);
    int first_wrong;
    zb_result result;
    start_transfer(r, fast);
    result = do_job(r, ZB_JOB_WRITE, &fast, false, true);
    if (result == ZB_OK && !r->skip_compare) {
        /* Whatever the drive said about writing, only reading it back counts. */
        memset(r->codes, ZB_SECTOR_UNREAD, (size_t)zb_format_blocks(r->format));
        if (can_stream(r)) fast = true;
        result = do_job(r, ZB_JOB_COMPARE, &fast, false, false);
        first_wrong = count_wrong(r);
        for (int attempt = 0; result == ZB_OK && any_bad(r) && attempt < r->retries; attempt++) {
            uint8_t wrong[4200];                 /* writing changes the codes; compare the same sectors */
            size_t blocks = (size_t)zb_format_blocks(r->format);
            if (attempt == 0) notice(r, "Some sectors did not come out right. Writing those again.");
            fast = false;
            memcpy(wrong, r->codes, blocks);
            result = do_job(r, ZB_JOB_WRITE, &fast, true, false);
            if (result != ZB_OK) break;
            memcpy(r->codes, wrong, blocks);
            result = do_job(r, ZB_JOB_COMPARE, &fast, true, false);
        }
        if (result == ZB_OK) r->rewritten = first_wrong - count_wrong(r);
    }
    leave_drive(r, result);
    return result;
}

/* ---- single sectors ---- */
static bool msd_streams(zb_disk_transfer *r) { return r->drive->is_msd && r->drive->adapter->is_ieee488 && can_stream(r); }
bool zb_streams_single_sectors(zb_disk_transfer *r) { return msd_streams(r); }

zb_result zb_start_sectors(zb_disk_transfer *r)
{
    start_transfer(r, can_be_fast(r));
    memset(r->data, 0, 256 * (size_t)zb_format_blocks(r->format));
    r->fast_now = r->used_fast;
    /* Its sectors come by whole tracks: no need for the DOS's block channel */
    if (msd_streams(r)) { r->job = ZB_JOB_READ; return finish_job(r); }
    return start_job(r, ZB_JOB_READ, &r->fast_now, true);
}

/* The MSD's DOS on IEEE-488 keeps stopping in its answers, and each stop
 * costs the ZoomFloppy's time limit. ZoomBlaster's own reader does not stop,
 * so single sectors come with the whole track it reads around them. */
static bool msd_by_tracks(zb_disk_transfer *r)
{ return r->drive->is_msd && r->drive->adapter->is_ieee488 && r->job == ZB_JOB_READ && !r->tracks_failed && can_stream(r); }

zb_result zb_need_sector(zb_disk_transfer *r, int track, int sector)
{
    uint8_t *code = &r->codes[zb_format_block(r->format, track, sector)];
    zb_result result;
    if (*code != ZB_SECTOR_UNREAD) return ZB_OK;
    if (msd_by_tracks(r)) {
        result = finish_job(r);                        /* the DOS's block channel, if open */
        if (result == ZB_OK) result = stream_tracks(r, track, track, !r->tracks_streamed);
        if (result == ZB_OK) r->tracks_streamed = true;
        if (result == ZB_OK && *code != ZB_SECTOR_UNREAD) return ZB_OK;
        if (zb_cancel_now) return ZB_CANCELLED;
        zb_log("the fast reader did not get track %d: %s; on with the drive's DOS", track, zb_result_text(result));
        r->tracks_failed = true;
        if ((result = start_job(r, ZB_JOB_READ, &r->fast_now, !r->tracks_streamed)) != ZB_OK) return result;
    }
    for (int attempt = 0; attempt <= r->retries; attempt++) {
        if (attempt == 1 && r->fast_now) {            /* let the drive's own DOS have a go at it */
            r->fast_now = false;
            if ((result = start_job(r, ZB_JOB_READ, &r->fast_now, false)) != ZB_OK) return result;
        }
        result = do_sector(r, track, sector, &r->fast_now);
        if (result != ZB_OK || *code == ZB_SECTOR_OK) return result;
    }
    return ZB_OK;
}

zb_result zb_end_sectors(zb_disk_transfer *r, zb_result result) { leave_drive(r, result); return result; }

zb_result zb_write_one_sector(zb_disk_transfer *r, int track, int sector)
{
    const uint8_t *code = &r->codes[zb_format_block(r->format, track, sector)];
    bool fast = false;
    zb_result result;
    r->fast_running = r->channel_open = false; r->jams_in_a_row = 0;
    result = start_job(r, ZB_JOB_WRITE, &fast, false);
    if (result == ZB_OK) result = do_sector(r, track, sector, &fast);
    if (result == ZB_OK && *code == ZB_SECTOR_OK) result = start_job(r, ZB_JOB_COMPARE, &fast, false);
    if (result == ZB_OK && *code == ZB_SECTOR_OK) result = do_sector(r, track, sector, &fast);
    leave_drive(r, result);
    return result != ZB_OK ? result : *code == ZB_SECTOR_OK ? ZB_OK : ZB_DRIVE_ERROR;
}

zb_result zb_write_sectors(zb_disk_transfer *r, const uint8_t (*places)[2], int count, void (*on_written)(void *context, int written), void *context)
{
    bool fast = can_be_fast(r);
    zb_result result;
    int wrong = 0;
    if (msd_streams(r) && !r->tracks_failed) {
        /* ZoomBlaster's own writer, for all of them at once */
        size_t blocks = (size_t)zb_format_blocks(r->format);
        bool *wanted = calloc(blocks, 1);
        if (!wanted) return ZB_OUT_OF_MEMORY;
        for (int i = 0; i < count; i++) wanted[zb_format_block(r->format, places[i][0], places[i][1])] = true;
        r->job = ZB_JOB_WRITE;
        result = finish_job(r);
        if (result == ZB_OK) result = stream_write_some(r, wanted);
        free(wanted);
        r->job = ZB_JOB_READ;
        if (result == ZB_OK) {
            for (int i = 0; i < count; i++)
                if (r->codes[zb_format_block(r->format, places[i][0], places[i][1])] != ZB_SECTOR_OK) { wrong++; zb_log("writing %d/%d: code %d", places[i][0], places[i][1], r->codes[zb_format_block(r->format, places[i][0], places[i][1])]); }
            if (on_written) on_written(context, count);
            if (wrong) { strcpy(r->drive->status_text, "25,WRITE ERROR"); result = ZB_DRIVE_ERROR; }
            return result;
        }
        if (r->write_protected || zb_cancel_now) return result;
        zb_log("the fast writer did not work: %s; on with the drive's DOS", zb_result_text(result));
        r->tracks_failed = true;
    }
    r->fast_running = r->channel_open = false; r->jams_in_a_row = 0;
    r->gap_ms = write_gaps[0];
    result = start_job(r, ZB_JOB_WRITE, &fast, false);
    for (int attempt = 0; attempt < 2; attempt++) {
        if (result == ZB_OK && attempt && fast) { fast = false; result = start_job(r, ZB_JOB_WRITE, &fast, false); }
        wrong = 0;
        for (int i = 0; result == ZB_OK && i < count; i++) {
            const uint8_t *code = &r->codes[zb_format_block(r->format, places[i][0], places[i][1])];
            if (attempt && *code == ZB_SECTOR_OK) continue;
            /* Between two sectors is a good moment to stop. */
            if (zb_cancel_requested) { leave_drive(r, ZB_OK); return ZB_CANCELLED; }
            result = do_sector(r, places[i][0], places[i][1], &fast);
            if (*code != ZB_SECTOR_OK) { wrong++; zb_log("writing %d/%d: code %d", places[i][0], places[i][1], *code); }
            else if (on_written) on_written(context, i + 1);
        }
        if (!wrong || result != ZB_OK) break;
    }
    leave_drive(r, result);
    if (result == ZB_OK && wrong) { strcpy(r->drive->status_text, "25,WRITE ERROR"); result = ZB_DRIVE_ERROR; }
    return result;
}
