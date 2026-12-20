/* ZoomBlaster "zbdrive": looking after the drives themselves.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "common.h"
#include "drivecode_1541.h"
#include "disk_format.h"
#include "disk_formatter.h"
#include "log.h"
#include "system.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct options {
    common_options common;
    const char *text;                    /* the word after the command */
    int from, length;                    /* read-memory; -1 if not given */
    uint8_t dos_command[64];
    int dos_length, new_device;
} options;

static const char help[] =
"ZoomBlaster zbdrive " ZOOMBLASTER_VERSION " - looks after Commodore disk drives,\n"
"with a ZoomFloppy\n"
"\n"
"  zbdrive detect                        Show the drives that are connected\n"
"  zbdrive reset                         Free a stuck ZoomFloppy and reset the drives\n"
"  zbdrive status                        Show what the drive last reported, and what\n"
"                                      that means\n"
"  zbdrive info                          Show what the drive and the disk in it are\n"
"  zbdrive command \"I0\"                  Send a DOS command and show the answer\n"
"  zbdrive validate                      Clean up the disk's map of free blocks\n"
"  zbdrive set-device 9                  Give the drive another device number, until\n"
"                                      it is reset or switched off\n"
"  zbdrive read-memory --from C000 --length 4000 rom.bin\n"
"                                      Save a part of the drive's memory to a file.\n"
"                                      The numbers are hexadecimal\n"
"\n"
"Options:\n"
"  --device N       Device number of the drive, usually 8 to 11. You can leave it\n"
"                   out if only one drive is connected\n"
"  --drive N        Dual drives only: 0 (the default) or 1\n"
"  --force          Do not ask before changing a disk or replacing a file\n"
"  --log FILE       Save a log of everything that was sent and received\n"
"  --verbose        Show that log on the screen while working\n"
"  --adapter N      With several ZoomFloppies: 0 (the default), 1, ...\n"
"\n"
"In a DOS command, {xx} stands for the byte with that hexadecimal number. For\n"
"example, \"M-R{00}{c0}{10}\" reads 16 bytes from address C000.\n"
"\n"
"Options for reset:\n"
"  --end-stuck      First close hung OpenCBM and nibtools programs\n"
"\n"
"Press Ctrl+C at any time to stop cleanly.\n"
"Exit codes: 0 fine, 1 the drive reports an error, 2 wrong command line,\n"
"            3 failed, 4 cancelled\n";

static bool parse_hex(const char *text, int high, int *value)
{
    char *end;
    long number;
    if (*text == '$') text++;
    if (!isxdigit((unsigned char)*text)) return false;
    number = strtol(text, &end, 16);
    if (*end || number < 0 || number > high) return false;
    *value = (int)number;
    return true;
}

/* Returns -1 to carry on, or an exit code. */
static int parse(int count, char **words, options *o)
{
    for (int i = 1; i < count; i++) {
        const char *word = words[i], *value = i + 1 < count ? words[i + 1] : NULL;
        int used = zb_parse_common_option(&o->common, word, value);
        if (used < 0) return EXIT_USAGE;
        if (used) { i += used - 1; continue; }
        if (!strcmp(word, "--help") || !strcmp(word, "-h") || !strcmp(word, "/?")) { fputs(help, stdout); return EXIT_PERFECT; }
        if (!strcmp(word, "--version")) { puts("ZoomBlaster " ZOOMBLASTER_VERSION); return EXIT_PERFECT; }
        if (word[0] == '-' && word[1]) {
            bool good = value != NULL, known = true;
            if (!strcmp(word, "--from")) good = good && parse_hex(value, 0xffff, &o->from);
            else if (!strcmp(word, "--length")) good = good && parse_hex(value, 0x10000, &o->length) && o->length > 0;
            else known = false;
            if (!known) return zb_usage_error(&o->common, "Unknown option", word);
            if (!good) return zb_usage_error(&o->common, "Missing or wrong value after", word);
            i++;
            continue;
        }
        if (!o->common.verb) o->common.verb = word;
        else if (!o->text) o->text = word;
        else return zb_usage_error(&o->common, "Not understood", word);
    }
    if (!o->common.verb) { fputs(help, stdout); return EXIT_USAGE; }
    return -1;
}

/* Turns what was typed into the bytes to send. */
static bool prepare_command(const char *typed, options *o)
{
    for (; *typed; typed++) {
        char c = *typed;
        if (o->dos_length == 58) return false;             /* as much as a 1541 has room for, and more than most */
        if (c == '{') {
            char digits[3] = { typed[1], typed[1] ? typed[2] : 0, 0 };
            int value;
            if (!isxdigit((unsigned char)digits[0]) || !isxdigit((unsigned char)digits[1]) || typed[3] != '}' || !parse_hex(digits, 255, &value)) return false;
            o->dos_command[o->dos_length++] = (uint8_t)value;
            typed += 3;
            continue;
        }
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);      /* the DOS's plain letters */
        if (c < ' ' || c > '_') return false;
        o->dos_command[o->dos_length++] = (uint8_t)c;
    }
    return o->dos_length > 0;
}

static bool starts_with(const options *o, const char *text)
{ return o->dos_length >= (int)strlen(text) && !memcmp(o->dos_command, text, strlen(text)); }

static bool changes_disk(const options *o)
{
    static const char *const starts[] = { "N", "S", "V", "D", "C", "R", "U2", "UB", "B-W", "B-A", "B-F", "B-E", "M-E", "U3", "U4", "U5", "U6", "U7", "U8", "UC", "UD", "UE", "UF", "UG", "UH" };
    for (size_t i = 0; i < sizeof starts / sizeof starts[0]; i++) if (starts_with(o, starts[i])) return true;
    return false;
}

/* ---- what the drive says ---- */
static const char *meaning(int code)
{
    static const struct { int code; const char *text; } known[] = {
        { 0, "Everything is fine." }, { 1, "Files were deleted. The first number tells how many." },
        { 25, "What was written does not read back correctly." }, { 26, "The disk is write protected." },
        { 30, "The drive did not understand the command." }, { 31, "The drive does not know this command." },
        { 32, "The command is too long." }, { 33, "* and ? are not allowed there." }, { 34, "The file name is missing." },
        { 39, "The drive does not know this command." }, { 50, "There is no such record in the file." },
        { 51, "Too much data for this record." }, { 52, "The file is too big for the disk." },
        { 60, "The file was never finished (*), or is still being written." }, { 61, "The file is not open." },
        { 62, "There is no file with that name." }, { 63, "There already is a file with that name." },
        { 64, "The file is of another type." }, { 65, "That block is already in use." },
        { 66, "There is no such track or sector." }, { 67, "There is no such track or sector." },
        { 70, "All channels of the drive are in use." }, { 71, "The map of free blocks is damaged. The validate command may help." },
        { 72, "The disk or its directory is full." }, { 73, "The drive has just started up. This is its DOS version." },
        { 74, "There is no disk in the drive, or it is not formatted." },
    };
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) if (known[i].code == code) return known[i].text;
    if (code >= 20 && code < 30) return zb_dos_error_meaning(code);
    return NULL;
}

/* 73 counts as fine: it is only the greeting after a reset. Except that the
 * same number is used for a disk of another DOS version. */
static int show_status(const zb_drive *drive)
{
    int code = atoi(drive->status_text);
    const char *text = meaning(code);
    bool greeting = code == 73 && !strstr(drive->status_text, "MISMATCH");
    if (code == 73 && !greeting) text = "This disk was formatted by another version of the DOS. It can only be read.";
    printf("The drive says: %s\n", drive->status_text);
    if (text) printf("%c%s\n", toupper((unsigned char)text[0]), text + 1);
    return code < 20 || greeting ? EXIT_PERFECT : EXIT_BAD_SECTORS;
}

static int stopped(const zb_drive *drive, zb_result result) { return zb_explain_stop(drive, result, "Is there a disk in it, with the door closed?"); }

/* ---- the commands ---- */
static int show_info(zb_drive *drive)
{
    zb_disk_title title;
    zb_result result;
    int protected_disk = zb_drive_is_write_protected(drive);
    if (protected_disk < 0) return stopped(drive, (zb_result)protected_disk);
    result = zb_show_details(drive, "");
    if (result != ZB_OK) return stopped(drive, result);
    result = zb_read_disk_title(drive, &title, true);
    if (result == ZB_OK) printf("Disk: \"%s\" (ID %s), %d blocks free\n", title.name, title.id, title.blocks_free);
    else if (result == ZB_DRIVE_ERROR) printf("Disk: none, or not readable (%s)\n", drive->status_text);
    else return stopped(drive, result);
    if (drive->family == ZB_FAMILY_1541 || drive->family == ZB_FAMILY_157X) printf("Write protected: %s\n", protected_disk ? "yes, or no disk" : "no");
    return EXIT_PERFECT;
}

/* Waits for the answer to a command that may take long. */
static int wait_for_status(zb_drive *drive, const options *o, const char *label)
{
    int status;
    zb_show_waiting(drive->adapter, o->common.verbose ? NULL : label);
    status = zb_drive_status(drive, 10 * 60 * 1000);
    zb_show_waiting(NULL, NULL);
    return status;
}

static int send_dos_command(zb_drive *drive, const options *o)
{
    zb_result result;
    int status;
    if (changes_disk(o) && !o->common.force && !zb_ask_for_yes("This command can ERASE or change what is on the disk.")) { puts("Nothing was sent."); return EXIT_CANCELLED; }
    result = zb_drive_command(drive, o->dos_command, o->dos_length);
    if (result != ZB_OK) return stopped(drive, result);
    if (starts_with(o, "M-R") && o->dos_length >= 5) {
        uint8_t data[256];
        int wanted = o->dos_length > 5 && o->dos_command[5] ? o->dos_command[5] : 1, at = o->dos_command[3] | o->dos_command[4] << 8;
        int got = zb_drive_read_text(drive, 15, data, wanted);
        if (got < 0) return stopped(drive, (zb_result)got);
        for (int i = 0; i < got; i++) {
            if (i % 16 == 0) printf("%s%04X ", i ? "\n" : "", (unsigned)(at + i) & 0xffff);
            printf(" %02X", data[i]);
        }
        putchar('\n');
        return EXIT_PERFECT;
    }
    if (starts_with(o, "UJ") || starts_with(o, "U:") || starts_with(o, "U;") || starts_with(o, "UI")) {
        /* The drive starts again and is away for a moment. */
        drive->adapter->transport->sleep_ms(drive->adapter->transport, 2000);
        result = zb_drive_wait_until_ready(drive, 20000);
        return result == ZB_OK ? show_status(drive) : stopped(drive, result);
    }
    status = wait_for_status(drive, o, "Waiting for the drive");
    return status < 0 ? stopped(drive, (zb_result)status) : show_status(drive);
}

static int validate(zb_drive *drive, const options *o)
{
    zb_disk_title before, after;
    char command[4], question[300];
    zb_result result = zb_read_disk_title(drive, &before, true);
    int status;
    if (result != ZB_OK) return stopped(drive, result);
    if (zb_drive_is_write_protected(drive) == 1) return zb_explain_write_protected("Nothing was changed.");
    snprintf(question, sizeof question, "Disk: \"%s\" (ID %s), %d blocks free\n"
        "This removes unfinished files (*) and makes a new map of free blocks from the directory.\n"
        "Do NOT do this with GEOS disks, or disks that hold data outside their files: that data\n"
        "could be overwritten later.", before.name, before.id, before.blocks_free);
    if (o->common.force) printf("Disk: \"%s\" (ID %s), %d blocks free\n", before.name, before.id, before.blocks_free);
    else if (!zb_ask_for_yes(question)) { puts("Nothing was changed."); return EXIT_CANCELLED; }
    snprintf(command, sizeof command, "V%d", drive->unit);
    result = zb_drive_command(drive, command, -1);
    if (result != ZB_OK) return stopped(drive, result);
    status = wait_for_status(drive, o, "Validating");
    if (status < 0) return stopped(drive, (zb_result)status);
    if (status >= 20) {
        show_status(drive);
        puts("The disk was not validated. If a file is damaged, copy the others to another disk.");
        return EXIT_BAD_SECTORS;
    }
    result = zb_read_disk_title(drive, &after, true);
    if (result != ZB_OK) return stopped(drive, result);
    printf("Done: %d blocks free", after.blocks_free);
    if (after.blocks_free != before.blocks_free) printf(" (%+d)", after.blocks_free - before.blocks_free);
    putchar('\n');
    return EXIT_PERFECT;
}

/* The DOS keeps its device number twice in memory: once for listening and once
 * for talking. Where that is comes from Commodore's drive manuals. */
static int set_device(zb_adapter *adapter, zb_drive *drive, const options *o)
{
    uint8_t numbers[2] = { (uint8_t)(0x20 + o->new_device), (uint8_t)(0x40 + o->new_device) };
    zb_drive moved;
    zb_result result;
    unsigned where;
    if (o->new_device == drive->device) { printf("It already is device %d.\n", drive->device); return EXIT_PERFECT; }
    switch (drive->family) {
    case ZB_FAMILY_1541: case ZB_FAMILY_157X: case ZB_FAMILY_2031: where = 0x77; break;
    case ZB_FAMILY_2040: case ZB_FAMILY_4040: case ZB_FAMILY_8050: case ZB_FAMILY_8250: where = 0x0c; break;
    case ZB_FAMILY_1581: where = 0; break;
    default: fputs("ZoomBlaster does not know how to do that with this drive.\n", stderr); return EXIT_FAILED;
    }
    zb_drive_init(&moved, adapter, o->new_device, o->common.unit);
    if (zb_drive_is_present(&moved, &result)) { fprintf(stderr, "Another drive already is device %d.\n", o->new_device); return EXIT_FAILED; }
    if (result != ZB_OK) return stopped(drive, result);
    if (where) result = zb_drive_write_memory(drive, where, numbers, 2);
    else { uint8_t command[4] = { 'U', '0', '>', (uint8_t)o->new_device }; result = zb_drive_command(drive, command, 4); }
    if (result != ZB_OK) return stopped(drive, result);
    result = zb_drive_wait_until_ready(&moved, 3000);
    if (result == ZB_OK) result = zb_drive_identify(&moved);
    if (result == ZB_CANCELLED || result == ZB_GONE) return stopped(&moved, result);
    if (result != ZB_OK || moved.family != drive->family) { fprintf(stderr, "The drive does not answer as device %d. Switch it off and on again.\n", o->new_device); return EXIT_FAILED; }
    printf("It is device %d now, until it is reset or switched off.\n", o->new_device);
    return EXIT_PERFECT;
}

static int read_piece(zb_drive *drive, int from, uint8_t *data, int size)
{
    uint8_t command[6] = { 'M', '-', 'R', (uint8_t)from, (uint8_t)(from >> 8), (uint8_t)size };
    zb_result result = zb_drive_command(drive, command, 6);
    return result == ZB_OK ? zb_drive_read_text(drive, 15, data, size) : (int)result;
}

static int read_memory(zb_drive *drive, const options *o)
{
    enum { PIECE = 64 };
    uint8_t *data = malloc((size_t)o->length + 1), check[16];
    int at = 0, piece = PIECE, got = 0, exit_code = EXIT_FAILED;
    bool live = zb_system_is_screen() && !o->common.verbose;
    FILE *file;
    if (!data) return EXIT_FAILED;
    /* Not every DOS can give several bytes at once, and some may not say so. */
    for (int i = 0; i < 16 && i < o->length && got >= 0; i++) got = read_piece(drive, o->from + i, check + i, 1);
    if (got >= 0) {
        int size = o->length < 16 ? o->length : 16;
        got = read_piece(drive, o->from, data, size);
        if (got >= 0 && (got != size || memcmp(data, check, (size_t)size))) { zb_log("reading one byte at a time"); piece = 1; }
    }
    while (got >= 0 && at < o->length) {
        int size = o->length - at < piece ? o->length - at : piece;
        if (zb_cancel_requested) { got = ZB_CANCELLED; break; }
        got = read_piece(drive, o->from + at, data + at, size);
        if (got >= 0 && got != size) got = ZB_DRIVE_SILENT;
        if (got > 0) at += got;
        if (live && (at % 256 == 0 || at == o->length)) { printf("\rReading memory... %d of %d bytes", at, o->length); fflush(stdout); }
    }
    if (live) putchar('\n');
    if (got < 0) exit_code = stopped(drive, (zb_result)got);
    else {
        bool good;
        file = fopen(o->text, "wb");
        good = file && fwrite(data, 1, (size_t)o->length, file) == (size_t)o->length;
        if (file) good = fclose(file) == 0 && good;
        if (good) { printf("Saved %d bytes, from %04X to %04X, in %s\n", o->length, (unsigned)o->from, (unsigned)(o->from + o->length - 1), o->text); exit_code = EXIT_PERFECT; }
        else fprintf(stderr, "Could not write %s\n", o->text);
    }
    free(data);
    return exit_code;
}

/* Not in the help: tries the fast way of moving bytes with an MSD drive, without
 * touching the disk. Sends a program that sends 512 known bytes, takes 256 and
 * sends them back. */
static int compare(const char *what, const uint8_t *got, const uint8_t *expected, int length)
{
    int wrong = 0;
    for (int i = 0; i < length; i++)
        if (got[i] != expected[i] && wrong++ < 8) printf("  byte %3d: %02X, should be %02X\n", i, got[i], expected[i]);
    printf("%s: %s (%d of %d bytes wrong)\n", what, wrong ? "WRONG" : "right", wrong, length);
    zb_log("%s: %d wrong", what, wrong);
    return wrong;
}

static int msd_test(zb_drive *drive)
{
    static const uint8_t start[5] = { 'M', '-', 'E', 0x00, 0x4d };
    zb_adapter *adapter = drive->adapter;
    zb_transport *transport = adapter->transport;
    uint8_t expected[512], got[512], mine[256];
    uint64_t began;
    int answer, wrong = 0, status;
    zb_result result;
    if (!strstr(drive->model, "MSD")) { fputs("This test is only for MSD drives.\n", stderr); return EXIT_USAGE; }
    for (int i = 0; i < 256; i++) {
        expected[i] = (uint8_t)(i * 167 + 13);
        expected[256 + i] = (uint8_t)(i & 1 ? ~(i >> 1) : i >> 1);
        mine[i] = (uint8_t)((i * 73 + 5) ^ 0x5a);
    }
    puts("Sending the test program");
    result = zb_drive_write_memory(drive, 0x4d00, drivecode_msdtest, (int)sizeof drivecode_msdtest);
    if (result == ZB_OK) result = zb_drive_command(drive, start, 5);
    if (result != ZB_OK) return stopped(drive, result);
    began = transport->now_ms(transport);
    answer = zb_bus_wait(adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    if (answer < 0) { puts("The program did not say it is ready (the drive did not pull DATA)."); adapter->needs_recovery = true; return stopped(drive, (zb_result)answer); }
    puts("The program is ready. Receiving 512 bytes from the drive");
    answer = zb_fast_read(adapter, got, 512, ZB_PATIENCE_SHORT_MS);
    printf("Received %d bytes\n", answer < 0 ? 0 : answer);
    if (answer != 512) { adapter->needs_recovery = true; if (answer > 0) compare("From the drive, as far as it came", got, expected, answer); return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    wrong += compare("From the drive", got, expected, 512);
    puts("Sending 256 bytes to the drive, which sends them back");
    answer = zb_fast_write(adapter, mine, 256, ZB_PATIENCE_SHORT_MS);
    if (answer == 256) answer = zb_fast_read(adapter, got, 256, ZB_PATIENCE_SHORT_MS);
    if (answer != 256) { adapter->needs_recovery = true; printf("Stopped after %d bytes\n", answer < 0 ? 0 : answer); return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    wrong += compare("To the drive and back", got, mine, 256);
    printf("1024 bytes moved in %d ms\n", (int)(transport->now_ms(transport) - began));
    status = zb_drive_status(drive, ZB_PATIENCE_SHORT_MS);
    if (status < 0) { puts("The drive did not answer afterwards."); return stopped(drive, (zb_result)status); }
    printf("Afterwards the drive says: %s\n", drive->status_text);
    puts(wrong ? "\nThe test FAILED." : "\nThe test passed.");
    return wrong ? EXIT_FAILED : EXIT_PERFECT;
}

/* The same for an MSD on IEEE-488: its own handshake, both ways. The drive
 * takes 256 bytes, then sends part of its ROM and the 256 bytes back; then
 * the ROM is read again the DOS's way to check it. The ZoomFloppy keeps back
 * the last byte of a write until the next, so one more byte goes. */
static int msd_ieee_test(zb_drive *drive)
{
    enum { AT = 0x4800, PAGES = 16, LENGTH = PAGES * 256 };
    zb_adapter *adapter = drive->adapter;
    zb_transport *transport = adapter->transport;
    static uint8_t got[LENGTH], rom[LENGTH];
    uint8_t program[sizeof drivecode_msdieeetest], mine[257];
    uint8_t start[5] = { 'M', '-', 'E', AT & 0xff, AT >> 8 };
    uint64_t began;
    int answer, status, fast_ms, dos_ms, wrong;
    zb_result result;
    memcpy(program, drivecode_msdieeetest, sizeof program);
    program[3] = PAGES;
    for (int i = 0; i < 257; i++) mine[i] = (uint8_t)((i * 73 + 5) ^ 0x5a);
    printf("Sending the test program, which takes 256 bytes, then sends %d bytes of the ROM from C000 and the 256 back\n", LENGTH);
    result = zb_drive_write_memory(drive, AT, program, (int)sizeof program);
    if (result == ZB_OK) result = zb_drive_command(drive, start, 5);
    if (result != ZB_OK) return stopped(drive, result);
    /* The program pulls NDAC once it listens; until then the ZoomFloppy
     * would find nobody there. */
    for (began = transport->now_ms(transport); ; transport->sleep_ms(transport, 2)) {
        int lines = zb_bus_poll(adapter);
        if (lines < 0) return stopped(drive, (zb_result)lines);
        if (lines & 0x01) break;
        if (transport->now_ms(transport) - began > ZB_PATIENCE_SHORT_MS) { puts("The program did not start listening."); adapter->needs_recovery = true; return stopped(drive, ZB_DRIVE_SILENT); }
    }
    answer = zb_bus_write(adapter, false, false, mine, 257, ZB_PATIENCE_SHORT_MS);
    printf("Sent %d bytes\n", answer < 0 ? 0 : answer > 256 ? 256 : answer);
    if (answer != 257) { adapter->needs_recovery = true; return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    began = transport->now_ms(transport);
    answer = zb_bus_read(adapter, got, LENGTH, ZB_PATIENCE_SHORT_MS);
    fast_ms = (int)(transport->now_ms(transport) - began);
    printf("Received %d bytes in %d ms\n", answer < 0 ? 0 : answer, fast_ms);
    if (answer != LENGTH) { adapter->needs_recovery = true; return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    answer = zb_bus_read(adapter, rom, 256, ZB_PATIENCE_SHORT_MS);
    if (answer != 256) { adapter->needs_recovery = true; printf("Stopped after %d bytes\n", answer < 0 ? 0 : answer); return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    wrong = compare("To the drive and back", rom, mine, 256);
    status = zb_drive_status(drive, ZB_PATIENCE_SHORT_MS);
    if (status < 0) { puts("The drive did not answer afterwards."); return stopped(drive, (zb_result)status); }
    printf("Afterwards the drive says: %s\n", drive->status_text);
    puts("Reading the same ROM bytes the DOS's way, to check them");
    began = transport->now_ms(transport);
    result = zb_drive_read_memory(drive, 0xc000, rom, LENGTH);
    dos_ms = (int)(transport->now_ms(transport) - began);
    if (result != ZB_OK) return stopped(drive, result);
    wrong += compare("The ROM bytes", got, rom, LENGTH);
    if (wrong) { puts("\nThe test FAILED."); return EXIT_FAILED; }
    printf("\nWithout the DOS: %d bytes per second (%.1f ms for 256 bytes)\n", fast_ms ? LENGTH * 1000 / fast_ms : 0, fast_ms * 256.0 / LENGTH);
    printf("The DOS's way:   %d bytes per second (%.1f ms for 256 bytes)\n", dos_ms ? LENGTH * 1000 / dos_ms : 0, dos_ms * 256.0 / LENGTH);
    puts("The test passed.");
    return EXIT_PERFECT;
}

/* How fast can an IEEE-488 drive send, when its own processor talks without
 * the DOS? Sends part of its ROM that way, then reads the same part the
 * DOS's way to check it and to compare the speeds. */
static int ieee_test(zb_drive *drive)
{
    enum { AT = 0x1100, PAGES = 16, LENGTH = PAGES * 256 };
    zb_adapter *adapter = drive->adapter;
    zb_transport *transport = adapter->transport;
    static uint8_t got[LENGTH], rom[LENGTH];
    uint8_t program[sizeof drivecode_ieeetest];
    uint8_t start[5] = { 'M', '-', 'E', AT & 0xff, AT >> 8 };
    unsigned from;
    uint64_t began;
    int answer, status, fast_ms, dos_ms, source = -1;
    zb_result result;
    switch (drive->family) {
    case ZB_FAMILY_2040: from = 0xe000; break;
    case ZB_FAMILY_4040: from = strstr(drive->model, "2.7") ? 0xc000 : 0xd000; break;
    case ZB_FAMILY_8050: case ZB_FAMILY_8250: from = 0xc000; break;
    default:
        if (drive->is_msd && adapter->is_ieee488) return msd_ieee_test(drive);
        fputs("This test is only for the 2040, 3040, 4040, 8050, 8250 and SFD-1001.\n", stderr); return EXIT_USAGE;
    }
    if (!adapter->is_ieee488) { fputs("This test needs the drive on IEEE-488.\n", stderr); return EXIT_USAGE; }
    memcpy(program, drivecode_ieeetest, sizeof program);
    for (int i = 0; i + 2 < (int)sizeof program; i++) if (program[i] == 0xb9 && program[i + 1] == 0x00 && program[i + 2] == 0xc0) source = i + 2;
    if (source < 0) { fputs("The test program is broken.\n", stderr); return EXIT_FAILED; }
    program[3] = PAGES;
    program[source] = (uint8_t)(from >> 8);
    printf("Sending the test program, which sends %d bytes of the ROM from %04X\n", LENGTH, from);
    result = zb_drive_write_memory(drive, AT, program, (int)sizeof program);
    if (result == ZB_OK) result = zb_drive_command(drive, start, 5);
    if (result != ZB_OK) return stopped(drive, result);
    began = transport->now_ms(transport);
    answer = zb_bus_read(adapter, got, LENGTH, ZB_PATIENCE_SHORT_MS);
    fast_ms = (int)(transport->now_ms(transport) - began);
    printf("Received %d bytes in %d ms\n", answer < 0 ? 0 : answer, fast_ms);
    if (answer != LENGTH) { adapter->needs_recovery = true; return stopped(drive, answer < 0 ? (zb_result)answer : ZB_DRIVE_SILENT); }
    status = zb_drive_status(drive, ZB_PATIENCE_SHORT_MS);
    if (status < 0) { puts("The drive did not answer afterwards."); return stopped(drive, (zb_result)status); }
    printf("Afterwards the drive says: %s\n", drive->status_text);
    puts("Reading the same bytes the DOS's way, to check them");
    began = transport->now_ms(transport);
    result = zb_drive_read_memory(drive, from, rom, LENGTH);
    dos_ms = (int)(transport->now_ms(transport) - began);
    if (result != ZB_OK) return stopped(drive, result);
    if (compare("The bytes", got, rom, LENGTH)) { puts("\nThe test FAILED."); return EXIT_FAILED; }
    printf("\nWithout the DOS: %d bytes per second (%.1f ms for 256 bytes)\n", fast_ms ? LENGTH * 1000 / fast_ms : 0, fast_ms * 256.0 / LENGTH);
    printf("The DOS's way:   %d bytes per second (%.1f ms for 256 bytes)\n", dos_ms ? LENGTH * 1000 / dos_ms : 0, dos_ms * 256.0 / LENGTH);
    puts("The test passed.");
    return EXIT_PERFECT;
}

static int do_work(zb_adapter *adapter, const void *work_options)
{
    const options *o = work_options;
    const char *verb = o->common.verb;
    zb_drive drive;
    int exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) return exit_code;
    printf("Device %d: %s\n", drive.device, drive.model);
    fflush(stdout);
    /* Connecting read the drive's message already; it is gone from the drive now. */
    if (!strcmp(verb, "status")) return show_status(&drive);
    if (!strcmp(verb, "info")) return show_info(&drive);
    if (!strcmp(verb, "command")) return send_dos_command(&drive, o);
    if (!strcmp(verb, "validate")) return validate(&drive, o);
    if (!strcmp(verb, "set-device")) return set_device(adapter, &drive, o);
    if (!strcmp(verb, "msd-test")) return msd_test(&drive);
    if (!strcmp(verb, "ieee-test")) return ieee_test(&drive);
    return read_memory(&drive, o);
}

int main(int count, char **words)
{
    static const char *const verbs[] = { "detect", "reset", "status", "info", "command", "validate", "set-device", "read-memory", "msd-test", "ieee-test" };
    options o = { 0 };
    char log_name[64];
    const char *verb;
    bool known = false;
    int exit_code;
    o.common.program = "zbdrive"; o.from = o.length = -1;
    exit_code = parse(count, words, &o);
    if (exit_code >= 0) return exit_code;
    verb = o.common.verb;
    for (size_t i = 0; i < sizeof verbs / sizeof verbs[0]; i++) known = known || !strcmp(verb, verbs[i]);
    if (!known) return zb_usage_error(&o.common, "Unknown command", verb);
    if (!strcmp(verb, "command")) {
        if (!o.text) return zb_usage_error(&o.common, "Please say which DOS command, for example \"I0\"", NULL);
        if (o.text[0] == '$') return zb_usage_error(&o.common, "To see what is on a disk, use: zbfile list", NULL);
        if (!prepare_command(o.text, &o)) return zb_usage_error(&o.common, "That DOS command is too long, or has a character that the drive does not know", o.text);
    } else if (!strcmp(verb, "set-device")) {
        if (!o.text || !zb_parse_number(o.text, 4, 30, &o.new_device)) return zb_usage_error(&o.common, "Please give the new device number, from 4 to 30", NULL);
    } else if (!strcmp(verb, "read-memory")) {
        if (!o.text) return zb_usage_error(&o.common, "Please give a file name, for example rom.bin", NULL);
        if (o.from < 0 || o.length < 0) return zb_usage_error(&o.common, "Please say which part, for example --from C000 --length 4000", NULL);
        if (o.from + o.length > 0x10000) return zb_usage_error(&o.common, "The memory ends at FFFF", NULL);
        if (!o.common.force && zb_file_exists(o.text)) { fprintf(stderr, "%s already exists. Choose another name, or add --force to replace it.\n", o.text); return EXIT_USAGE; }
    } else if (o.text) return zb_usage_error(&o.common, "Not understood", o.text);
    if (((!strcmp(verb, "command") && changes_disk(&o)) || !strcmp(verb, "validate")) && !o.common.force && !zb_system_can_ask())
        return zb_usage_error(&o.common, "Changing a disk needs your permission, and nobody is here to give it. Add --force to do it without asking", NULL);
    snprintf(log_name, sizeof log_name, "zbdrive-%s.log", verb);
    return zb_run(&o.common, do_work, &o, log_name);
}
