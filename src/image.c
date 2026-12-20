/* ZoomBlaster "zbimage": whole disks to and from image files.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "bus_test.h"
#include "common.h"
#include "disk_formatter.h"
#include "disk_transfer.h"
#include "log.h"
#include "system.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum error_map { MAP_AUTO, MAP_ALWAYS, MAP_NEVER };

typedef struct options {
    common_options common;
    const char *filename, *name, *id;
    int retries, sides;
    bool standard_speed, quick, format_first, no_compare;
    enum error_map error_map;
} options;

static const char help[] =
"ZoomBlaster zbimage " ZOOMBLASTER_VERSION " - Commodore disks to and from image files,\n"
"with a ZoomFloppy\n"
"\n"
"  zbimage detect                        Show the drives that are connected\n"
"  zbimage read mydisk.d64               Read a whole disk into an image file\n"
"  zbimage write mydisk.d64              Write an image file to a disk and check it.\n"
"                                      ERASES EVERYTHING on the disk\n"
"  zbimage format --name \"MY DISK\"       Format a disk. ERASES EVERYTHING on it\n"
"  zbimage relabel --name \"NEW NAME\"     Give a disk another name. Keeps its files\n"
"  zbimage bus-test                      Test the connection to a drive. Does not\n"
"                                      touch the disk\n"
"  zbimage reset                         Free a stuck ZoomFloppy and reset the drives\n"
"\n"
"The end of the file name picks the kind of disk:\n"
"  .d64  1541, 1541-II, 1571 (one side), 2031, 4040\n"
"  .d71  1571 (both sides)      .d81  1581\n"
"  .d80  8050                   .d82  SFD-1001, 8250       .d67  2040, 3040\n"
"\n"
"Options:\n"
"  --device N       Device number of the drive, usually 8 to 11. You can leave it\n"
"                   out if only one drive is connected\n"
"  --drive N        Dual drives only: 0 (the default) or 1\n"
"  --log FILE       Save a log of everything that was sent and received\n"
"  --verbose        Show that log on the screen while working\n"
"  --adapter N      With several ZoomFloppies: 0 (the default), 1, ...\n"
"\n"
"Options for read and write:\n"
"  --speed S        auto (the default: fast when possible) or standard\n"
"  --retries N      Extra tries for bad sectors, 0 to 20 (default 2)\n"
"\n"
"Options for read:\n"
"  --error-map M    auto (the default: only if sectors are bad), always or never\n"
"  --force          Replace the image file if it already exists\n"
"\n"
"Options for write:\n"
"  --format         Format the disk first. Blank disks are formatted anyway\n"
"  --no-compare     Faster, but does not read the disk back to check it\n"
"  --force          Do not ask before erasing\n"
"\n"
"Options for format and relabel:\n"
"  --name NAME      Name of the disk, up to 16 characters. A format with no\n"
"                   name calls the disk UNTITLED\n"
"\n"
"Options for format:\n"
"  --id XX          Its ID, 2 characters. If you leave it out, one is made up\n"
"  --quick          Takes seconds. Only empties a disk that was formatted before\n"
"  --sides N        1571 only: 1 or 2 (the default)\n"
"  --force          Do not ask before erasing\n"
"\n"
"Options for reset:\n"
"  --end-stuck      First close hung OpenCBM and nibtools programs\n"
"\n"
"Press Ctrl+C at any time to stop cleanly.\n"
"Exit codes: 0 perfect, 1 finished with bad sectors, 2 wrong command line,\n"
"            3 failed, 4 cancelled\n";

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
        if (!strcmp(word, "--format")) { o->format_first = true; continue; }
        if (!strcmp(word, "--no-compare")) { o->no_compare = true; continue; }
        if (!strcmp(word, "--quick")) { o->quick = true; continue; }
        if (word[0] == '-' && word[1]) {
            bool good = value != NULL, known = true;
            if (!strcmp(word, "--retries")) good = good && zb_parse_number(value, 0, 20, &o->retries);
            else if (!strcmp(word, "--sides")) good = good && zb_parse_number(value, 1, 2, &o->sides);
            else if (!strcmp(word, "--name")) o->name = value;
            else if (!strcmp(word, "--id")) o->id = value;
            else if (!strcmp(word, "--speed")) { good = good && (!strcmp(value, "auto") || !strcmp(value, "standard")); o->standard_speed = good && value[0] == 's'; }
            else if (!strcmp(word, "--error-map")) {
                good = good && (!strcmp(value, "auto") || !strcmp(value, "always") || !strcmp(value, "never"));
                if (good) o->error_map = value[0] == 'n' ? MAP_NEVER : value[1] == 'l' ? MAP_ALWAYS : MAP_AUTO;
            } else known = false;
            if (!known) return zb_usage_error(&o->common, "Unknown option", word);
            if (!good) return zb_usage_error(&o->common, "Missing or wrong value after", word);
            i++;
            continue;
        }
        if (!o->common.verb) o->common.verb = word;
        else if (!o->filename) o->filename = word;
        else return zb_usage_error(&o->common, "One file name at a time, please. Not understood", word);
    }
    if (!o->common.verb) { fputs(help, stdout); return EXIT_USAGE; }
    return -1;
}

static int bus_test(zb_adapter *adapter, const options *o)
{
    zb_drive drive;
    zb_result result;
    bool all_good;
    int exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) return exit_code;
    printf("Device %d: %s\nTesting the connection. This takes a minute or two. The disk is not touched.\n", drive.device, drive.model);
    result = zb_bus_test(&drive, &all_good);
    if (result != ZB_OK) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED; }
    puts(all_good ? "\nGood: everything arrives in the end." : "\nNOT GOOD: some data does not arrive. Please keep the log.");
    return all_good ? EXIT_PERFECT : EXIT_FAILED;
}

/* ---- formatting ---- */
static int write_protected(void) { return zb_explain_write_protected("Nothing was erased."); }

static int format_failed(const zb_drive *drive, int dos_error, bool quick)
{
    if (dos_error == 26) return write_protected();
    fprintf(stderr, "The drive says: %s\n", drive->status_text);
    if (quick) fputs("A quick format only works on a disk that this kind of drive has formatted before.\n"
                     "Is the right disk in the drive, with the door closed? If so, leave out --quick\nto format it from scratch.\n", stderr);
    else if (dos_error == 74)
        fputs("The drive does not notice a disk that is turning. Is there one in it, with the door closed?\n"
              "If so, listen: if the motor does not run, check the cable and the power plug between the\n"
              "drive's circuit board and its mechanism.\n", stderr);
    else fputs("The disk could not be formatted. Is it in the drive, with the door closed? If so, it may\n"
               "be damaged or high density (these drives need double density disks), or the drive's\n"
               "head may need cleaning.\n", stderr);
    return EXIT_FAILED;
}

static int stopped_before_erasing(zb_result result)
{
    fprintf(stderr, "Stopped: %s. Nothing was erased.\n", zb_result_text(result));
    return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED;
}

/* Says which disk is in the drive and makes sure it may be erased. Returns -1
 * to carry on, or an exit code. *readable: it has a directory. */
static int agree_to_erase(zb_drive *drive, const options *o, zb_disk_title *before, bool *readable)
{
    char question[200];
    zb_result result;
    /* Look first: the 1541 calls a protected disk just a "read error". */
    int protected_disk = zb_drive_is_write_protected(drive);
    if (protected_disk == 1) return write_protected();
    result = protected_disk < 0 ? (zb_result)protected_disk : zb_read_disk_title(drive, before, false);
    if (result != ZB_OK && result != ZB_DRIVE_ERROR) return stopped_before_erasing(result);
    *readable = result == ZB_OK;
    /* A 1541 says "74 drive not ready" both without a disk and with one that
     * was never formatted, so that is no reason to stop here. */
    if (!*readable && o->quick) return format_failed(drive, atoi(drive->status_text), true);
    if (*readable) snprintf(question, sizeof question, "The disk in the drive is called \"%s\" (ID %s).\nThis ERASES EVERYTHING on it.", before->name, before->id);
    else snprintf(question, sizeof question, "There is no readable disk in the drive. It may be blank, or made for another kind of drive.\nThis ERASES ANYTHING that may be on it.");
    if (o->common.force) printf("%s\n", question);
    else if (!zb_ask_for_yes(question)) { puts("Nothing was erased."); return EXIT_CANCELLED; }
    if (!*readable && (result = zb_forget_unreadable_disk(drive)) != ZB_OK) return stopped_before_erasing(result);
    return -1;
}

/* Formats, while showing the time, and checks the result. expected_id is what
 * the disk should have afterwards. Returns -1 if all is well. */
static int do_format(zb_drive *drive, const options *o, const char *name, const char *id, const char *expected_id, int sides, unsigned long *seconds, zb_disk_title *after)
{
    zb_result result;
    int dos_error = 0;
    zb_show_waiting(drive->adapter, o->common.verbose ? NULL : "Formatting");
    if (!zb_on_wait) { puts("Formatting..."); fflush(stdout); }
    result = zb_format_disk(drive, name, id, sides, &dos_error);
    *seconds = zb_show_waiting(NULL, NULL);
    if (result == ZB_DRIVE_ERROR) return format_failed(drive, dos_error, id == NULL);
    if (result != ZB_OK) {
        fprintf(stderr, "Stopped: %s.\nThe disk may be only partly formatted. Format it again before you use it.\n", zb_result_text(result));
        return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED;
    }
    /* Do not take the drive's word for it. */
    result = zb_read_disk_title(drive, after, true);
    if (result != ZB_OK || strcmp(after->name, name) || strcmp(after->id, expected_id)) {
        fputs("The drive says it worked, but the new directory does not read back correctly. Do not trust this disk.\n", stderr);
        if (result == ZB_DRIVE_ERROR) fprintf(stderr, "The drive says: %s\n", drive->status_text);
        return EXIT_FAILED;
    }
    return -1;
}

static void make_up_id(char *id)
{
    static const char letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    unsigned now = (unsigned)time(NULL);
    id[0] = letters[now / 32 % 32]; id[1] = letters[now % 32]; id[2] = 0;
}

static int format_disk(zb_adapter *adapter, const options *o)
{
    char name[17], id[3];
    zb_disk_title before, after;
    zb_drive drive;
    bool readable;
    int exit_code, sides;
    unsigned long seconds;

    zb_prepare_disk_text(o->name, name, sizeof name);            /* checked before, in main */
    if (o->id) zb_prepare_disk_text(o->id, id, sizeof id); else make_up_id(id);

    exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) return exit_code;
    if (o->sides && (drive.family != ZB_FAMILY_157X || o->quick)) {
        fputs("--sides is only for a full format in a 1571.\n", stderr);
        return EXIT_USAGE;
    }
    printf("Device %d: %s\n", drive.device, drive.model);
    exit_code = agree_to_erase(&drive, o, &before, &readable);
    if (exit_code >= 0) return exit_code;
    sides = o->sides ? o->sides : drive.sides == 1 ? 1 : 2;
    exit_code = do_format(&drive, o, name, o->quick ? NULL : id, o->quick ? before.id : id, sides, &seconds, &after);
    if (exit_code >= 0) return exit_code;
    printf("Done: \"%s\" (ID %s), %d blocks free (%lu:%02lu)\n", after.name, after.id, after.blocks_free, seconds / 60, seconds % 60);
    return EXIT_PERFECT;
}

static void show_notice(zb_disk_transfer *reader, const char *text);

/* ---- another name for a disk ---- */
/* The DOS has no command for this. The name is in one sector, together with
 * other things on some drives, so that sector is read, changed, written and
 * read again. */
static int relabel_disk(zb_adapter *adapter, const options *o)
{
    zb_disk_transfer transfer = { 0 };
    zb_disk_title before, after;
    zb_drive drive;
    zb_result result;
    char name[17];
    int exit_code, blocks, name_at, id_at, block, track = 1;

    zb_prepare_disk_text(o->name, name, sizeof name);            /* checked before, in main */
    exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) return exit_code;
    printf("Device %d: %s\n", drive.device, drive.model);
    if (drive.family == ZB_FAMILY_UNKNOWN && !drive.is_msd) { fputs("ZoomBlaster does not know where this kind of drive keeps the name of a disk.\n", stderr); return EXIT_FAILED; }
    if (zb_drive_is_write_protected(&drive) == 1) return zb_explain_write_protected("Nothing was changed.");
    result = zb_read_disk_title(&drive, &before, false);
    if (result != ZB_OK) return zb_explain_stop(&drive, result, "Is there a formatted disk in it, with the door closed?");

    transfer.drive = &drive; transfer.format = zb_format_usual_for(drive.family); transfer.retries = o->retries; transfer.on_notice = show_notice;
    blocks = zb_format_blocks(transfer.format);
    transfer.data = malloc((size_t)blocks * 256); transfer.codes = malloc((size_t)blocks);
    exit_code = EXIT_FAILED;
    if (!transfer.data || !transfer.codes) { fputs("Out of memory.\n", stderr); goto done; }
    name_at = zb_format_title_offset(transfer.format, &id_at);
    block = name_at / 256;
    while (zb_format_block(transfer.format, track + 1, 0) <= block) track++;

    result = zb_start_sectors(&transfer);
    if (result == ZB_OK) result = zb_need_sector(&transfer, track, 0);
    result = zb_end_sectors(&transfer, result);
    if (result != ZB_OK) { exit_code = zb_explain_stop(&drive, result, "Is the disk still in it, with the door closed?"); goto done; }
    if (block != zb_format_block(transfer.format, track, 0) || transfer.codes[block] != ZB_SECTOR_OK) { fputs("The sector with the disk's name cannot be read. Nothing was changed.\n", stderr); goto done; }

    memset(transfer.data + name_at, 0xa0, 16);
    memcpy(transfer.data + name_at, name, strlen(name));
    zb_cancel_postponed = true;                                  /* this sector matters too much to stop halfway */
    for (int attempt = 0; attempt < 3; attempt++) {
        result = zb_write_one_sector(&transfer, track, 0);
        if (result != ZB_DRIVE_ERROR || transfer.write_protected) break;
        zb_log("the sector with the name did not come out right; trying again");
    }
    zb_cancel_postponed = false;
    if (transfer.write_protected) { zb_explain_write_protected("Nothing was changed."); goto done; }
    if (result == ZB_OK) result = zb_read_disk_title(&drive, &after, false);
    if (result != ZB_OK || strcmp(after.name, name) || strcmp(after.id, before.id)) {
        fputs("The new name does not read back correctly. Copy the files to another disk while you can.\n", stderr);
        goto done;
    }
    printf("The disk \"%s\" is now called \"%s\"\n", before.name, after.name);
    exit_code = EXIT_PERFECT;
done:
    free(transfer.data); free(transfer.codes);
    return exit_code;
}

/* ---- reading ---- */
typedef struct display { char row[64], label[64]; int track; bool live; int bad; } display;
static display screen;

/* IEEE-488 drives are read and written at their own pace, which ZoomBlaster
 * measures on the first tracks. Say so, so a slow start is not a worry. The
 * 8050, 8250, SFD-1001, the early 4040 and the 2031 read and write fast instead, with
 * programs of ZoomBlaster's in the drive. */
static void explain_tuning(const zb_adapter *adapter, bool tuned)
{
    if (adapter->is_ieee488 && tuned) puts("ZoomBlaster finds the best pace for this drive on the first few tracks, so those go a little slower.");
}

static void finish_row(void) { if (screen.track) { printf("%s%s  %s\n", screen.live ? "\r" : "", screen.label, screen.row); fflush(stdout); } screen.track = 0; }

/* "Track   5 / 35", or on a two-sided disk "Side 2/2 - Track  80 / 154". */
static void make_label(const zb_disk_format *format, int track)
{
    int sides = format->tracks / format->tracks_per_side;
    if (sides > 1)
        snprintf(screen.label, sizeof screen.label, "Side %d/%d - Track %3d / %d", (track - 1) / format->tracks_per_side + 1, sides, track, format->tracks);
    else
        snprintf(screen.label, sizeof screen.label, "Track %3d / %d", track, format->tracks);
}

static void show_sector(zb_disk_transfer *reader, int track, int sector, int code)
{
    if (track != screen.track) {
        int sectors = zb_format_sectors(reader->format, track);
        finish_row();
        /* A blank line where the second side starts */
        if (track > 1 && reader->format->tracks > reader->format->tracks_per_side && (track - 1) % reader->format->tracks_per_side == 0) putchar('\n');
        screen.track = track;
        make_label(reader->format, track);
        memset(screen.row, ' ', (size_t)sectors); screen.row[sectors] = 0;
    }
    screen.row[sector] = code == ZB_SECTOR_OK ? '.' : 'X';
    if (screen.live) { printf("\r%s  %s", screen.label, screen.row); fflush(stdout); }
}

static void show_notice(zb_disk_transfer *reader, const char *text)
{ (void)reader; finish_row(); printf("  %s\n", text); fflush(stdout); }

static bool write_image(const char *filename, const zb_disk_transfer *reader, bool with_map)
{
    char temporary[1100];
    size_t blocks = (size_t)zb_format_blocks(reader->format);
    FILE *file;
    bool good;
    if (snprintf(temporary, sizeof temporary, "%s.tmp", filename) >= (int)sizeof temporary) return false;
    file = fopen(temporary, "wb");
    if (!file) return false;
    good = fwrite(reader->data, 256, blocks, file) == blocks;
    if (good && with_map) good = fwrite(reader->codes, 1, blocks, file) == blocks;
    good = fclose(file) == 0 && good;
    good = good && zb_system_replace_file(temporary, filename);
    if (!good) remove(temporary);
    return good;
}

static void list_bad_sectors(const zb_disk_transfer *transfer)
{
    for (int track = 1, block = 0, shown = 0; track <= transfer->format->tracks; track++)
        for (int sector = 0; sector < zb_format_sectors(transfer->format, track); sector++, block++)
            if (transfer->codes[block] != ZB_SECTOR_OK) {
                int dos = zb_dos_error_from_code(transfer->codes[block]);
                if (shown++ < 30) printf("  Track %2d sector %2d: %s (error %d)\n", track, sector, zb_dos_error_meaning(dos), dos);
                else if (shown == 31) puts("  ... and more");
            }
}

static int read_disk(zb_adapter *adapter, const options *o)
{
    const zb_disk_format *format = zb_format_from_filename(o->filename);
    zb_disk_transfer reader = { 0 };
    zb_drive drive;
    zb_result result;
    char partial[1100];
    int blocks, bad = 0, unread = 0, exit_code = EXIT_FAILED;
    uint64_t started;

    exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) return exit_code;
    exit_code = EXIT_FAILED;
    if (!zb_format_fits_drive(format, drive.family)) {
        fprintf(stderr, "Device %d is a %s. It cannot read a .%s disk; use a file name ending in .%s instead.\n",
                drive.device, drive.model, format->extension, zb_format_usual_for(drive.family)->extension);
        return EXIT_FAILED;
    }

    blocks = zb_format_blocks(format);
    reader.drive = &drive; reader.format = format; reader.allow_fast = !o->standard_speed; reader.retries = o->retries;
    reader.on_sector = show_sector; reader.on_notice = show_notice;
    reader.data = malloc((size_t)blocks * 256); reader.codes = malloc((size_t)blocks);
    if (!reader.data || !reader.codes) { fputs("Out of memory.\n", stderr); goto done; }
    memset(&screen, 0, sizeof screen);
    screen.live = zb_system_is_screen() && !o->common.verbose;

    printf("Device %d: %s\nReading a %s into %s\n", drive.device, drive.model, format->description, o->filename);
    explain_tuning(adapter, (drive.family != ZB_FAMILY_8050 && drive.family != ZB_FAMILY_8250 && drive.family != ZB_FAMILY_4040 && drive.family != ZB_FAMILY_2031 && !drive.is_msd) || !reader.allow_fast);
    fflush(stdout);
    started = adapter->transport->now_ms(adapter->transport);
    result = zb_read_disk(&reader);
    finish_row();
    for (int i = 0; i < blocks; i++) { if (reader.codes[i] == ZB_SECTOR_UNREAD) unread++; else if (reader.codes[i] != ZB_SECTOR_OK) bad++; }

    if (result == ZB_OK) {
        unsigned long seconds = (unsigned long)((adapter->transport->now_ms(adapter->transport) - started) / 1000);
        bool with_map = o->error_map == MAP_ALWAYS || (o->error_map == MAP_AUTO && bad);
        if (!write_image(o->filename, &reader, with_map)) { fprintf(stderr, "Could not write %s\n", o->filename); goto done; }
        if (bad) {
            printf("\nFinished with %d bad sector%s out of %d:\n", bad, bad == 1 ? "" : "s", blocks);
            list_bad_sectors(&reader);
            printf("Bad sectors are zeros in the image%s.\n", with_map ? ", and marked in its error map" : "");
        } else printf("\nAll %d sectors read perfectly.\n", blocks);
        printf("Saved %s (%lu:%02lu)\n", o->filename, seconds / 60, seconds % 60);
        if (reader.jams) printf("The drive got stuck %d time%s and was freed each time.\n", reader.jams, reader.jams == 1 ? "" : "s");
        exit_code = bad ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    } else {
        exit_code = zb_explain_stop(&drive, result, "Is there a formatted disk in it, with the door closed?");
        if (unread < blocks) {
            snprintf(partial, sizeof partial, "%s.partial", o->filename);
            if (write_image(partial, &reader, true)) printf("The %d sectors read so far are in %s\n", blocks - unread - bad, partial);
        }
    }
done:
    free(reader.data); free(reader.codes);
    return exit_code;
}

/* ---- writing ---- */
static void show_job(zb_disk_transfer *transfer, zb_transfer_job job, bool again)
{
    (void)transfer;
    finish_row();
    if (job == ZB_JOB_WRITE) puts(again ? "Writing again" : "Writing");
    else puts(again ? "Comparing again" : "Comparing the disk with the file");
    fflush(stdout);
}

/* Loads the whole image. *marked_bad: sectors that could not be read when it
 * was made. Returns NULL after saying what is wrong. */
static uint8_t *load_image(const char *filename, const zb_disk_format *format, int *marked_bad)
{
    size_t blocks = (size_t)zb_format_blocks(format), size;
    uint8_t *data = malloc(blocks * 257 + 1);
    FILE *file = fopen(filename, "rb");
    *marked_bad = 0;
    if (!file) { fprintf(stderr, "Cannot open %s\n", filename); free(data); return NULL; }
    if (!data) { fputs("Out of memory.\n", stderr); fclose(file); return NULL; }
    size = fread(data, 1, blocks * 257 + 1, file);
    fclose(file);
    if (size == blocks * 256 || size == blocks * 257) {
        for (size_t i = blocks * 256; i < size; i++) *marked_bad += data[i] > ZB_SECTOR_OK;
        return data;
    }
    fprintf(stderr, "%s is not a complete image of a %s.\n", filename, format->description);
    if (!strcmp(format->extension, "d64") && size > blocks * 256)
        fputs("It is too long. Images with more than 35 tracks cannot be written yet.\n", stderr);
    else fprintf(stderr, "It should be %lu bytes long, or %lu with an error map.\n", (unsigned long)blocks * 256, (unsigned long)blocks * 257);
    free(data);
    return NULL;
}

static int write_disk(zb_adapter *adapter, const options *o)
{
    const zb_disk_format *format = zb_format_from_filename(o->filename);
    zb_disk_transfer writer = { 0 };
    zb_disk_title before, after;
    zb_drive drive;
    zb_result result;
    char name[17], id[3], typed_id[3] = "";
    bool readable;
    int blocks = zb_format_blocks(format), marked_bad, bad = 0, exit_code, name_at, id_at;
    unsigned long seconds;
    uint64_t started;

    writer.data = load_image(o->filename, format, &marked_bad);
    if (!writer.data) return EXIT_USAGE;
    writer.codes = malloc((size_t)blocks);
    exit_code = EXIT_FAILED;
    if (!writer.codes) { fputs("Out of memory.\n", stderr); goto done; }
    name_at = zb_format_title_offset(format, &id_at);
    zb_disk_text(name, writer.data + name_at, 16);
    zb_disk_text(id, writer.data + id_at, 2);

    exit_code = zb_connect(adapter, &o->common, &drive);
    if (exit_code >= 0) goto done;
    exit_code = EXIT_FAILED;
    if (!zb_format_fits_drive(format, drive.family)) {
        fprintf(stderr, "Device %d is a %s. It cannot write a .%s image, only .%s.\n",
                drive.device, drive.model, format->extension, zb_format_usual_for(drive.family)->extension);
        goto done;
    }
    printf("Device %d: %s\nWriting %s, a %s called \"%s\" (ID %s)\n", drive.device, drive.model, o->filename, format->description, name, id);
    if (marked_bad) printf("Note: %d sector%s could not be read when this image was made. The new disk gets zeros there.\n", marked_bad, marked_bad == 1 ? "" : "s");
    explain_tuning(drive.adapter, (drive.family != ZB_FAMILY_8050 && drive.family != ZB_FAMILY_8250 && drive.family != ZB_FAMILY_4040 && drive.family != ZB_FAMILY_2031 && !drive.is_msd) || o->standard_speed);
    exit_code = agree_to_erase(&drive, o, &before, &readable);
    if (exit_code >= 0) goto done;
    exit_code = EXIT_FAILED;

    started = adapter->transport->now_ms(adapter->transport);
    if (!readable || o->format_first) {
        /* Every sector gets stamped with the ID while formatting, so use the
         * right one if it can be typed. The name is replaced later anyway. */
        memcpy(typed_id, writer.data + id_at, 2);
        if (strlen(typed_id) != 2 || zb_prepare_disk_text(typed_id, id, sizeof id)) make_up_id(id);
        exit_code = do_format(&drive, o, "ZOOMBLASTER", id, id, !strcmp(format->extension, "d71") ? 2 : 1, &seconds, &after);
        if (exit_code >= 0) goto done;
        exit_code = EXIT_FAILED;
    }

    writer.drive = &drive; writer.format = format; writer.allow_fast = !o->standard_speed; writer.retries = o->retries;
    writer.skip_compare = o->no_compare;
    writer.on_job = show_job; writer.on_sector = show_sector; writer.on_notice = show_notice;
    memset(&screen, 0, sizeof screen);
    screen.live = zb_system_is_screen() && !o->common.verbose;
    result = zb_write_disk(&writer);
    finish_row();
    seconds = (unsigned long)((adapter->transport->now_ms(adapter->transport) - started) / 1000);

    if (result == ZB_OK) {
        for (int i = 0; i < blocks; i++) bad += writer.codes[i] != ZB_SECTOR_OK;
        if (bad) {
            printf("\nFinished, but %d of %d sectors %s:\n", bad, blocks, o->no_compare ? "could not be written" : "are not right on the disk");
            list_bad_sectors(&writer);
            puts(readable && !o->format_first ? "Try again with --format. If that does not help, the disk is worn out or damaged."
                                              : "The disk is worn out or damaged. Use another one.");
        } else if (o->no_compare) printf("\nAll %d sectors written, but not checked (%lu:%02lu)\n", blocks, seconds / 60, seconds % 60);
        else printf("\nDone: all %d sectors on the disk match the file (%lu:%02lu)\n", blocks, seconds / 60, seconds % 60);
        if (writer.rewritten > 0) printf("%d of them had to be written more than once. That disk may be getting old.\n", writer.rewritten);
        if (writer.jams) printf("The drive got stuck %d time%s and was freed each time.\n", writer.jams, writer.jams == 1 ? "" : "s");
        exit_code = bad ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    } else if (writer.write_protected) {
        exit_code = write_protected();
    } else {
        exit_code = zb_explain_stop(&drive, result, "Is the disk still in it, with the door closed?");
        puts(writer.job == ZB_JOB_WRITE ? "The disk is incomplete. Write it again before you use it." : "The disk was written, but not completely checked.");
    }
done:
    free(writer.data); free(writer.codes);
    return exit_code;
}

static int do_work(zb_adapter *adapter, const void *work_options)
{
    const options *o = work_options;
    if (!strcmp(o->common.verb, "read")) return read_disk(adapter, o);
    if (!strcmp(o->common.verb, "write")) return write_disk(adapter, o);
    if (!strcmp(o->common.verb, "format")) return format_disk(adapter, o);
    if (!strcmp(o->common.verb, "relabel")) return relabel_disk(adapter, o);
    return bus_test(adapter, o);
}

int main(int count, char **words)
{
    options o = { 0 };
    char log_name[1100] = "";
    int exit_code;
    o.common.program = "zbimage"; o.retries = 2;
    exit_code = parse(count, words, &o);
    if (exit_code >= 0) return exit_code;
    if (strcmp(o.common.verb, "read") && strcmp(o.common.verb, "write") && strcmp(o.common.verb, "detect") && strcmp(o.common.verb, "reset") && strcmp(o.common.verb, "format") && strcmp(o.common.verb, "relabel") && strcmp(o.common.verb, "bus-test")) return zb_usage_error(&o.common, "Unknown command", o.common.verb);
    if (!strcmp(o.common.verb, "read") || !strcmp(o.common.verb, "write")) {
        bool writing = o.common.verb[0] == 'w';
        if (!o.filename) return zb_usage_error(&o.common, "Please give a file name, for example mydisk.d64", NULL);
        if (strlen(o.filename) > 1000) return zb_usage_error(&o.common, "That file name is too long", NULL);
        if (!zb_format_from_filename(o.filename)) return zb_usage_error(&o.common, "The file name must end in .d64, .d71, .d81, .d80, .d82 or .d67", o.filename);
        if (writing && !zb_file_exists(o.filename)) { fprintf(stderr, "There is no file called %s\n", o.filename); return EXIT_USAGE; }
        if (!writing && !o.common.force && zb_file_exists(o.filename)) { fprintf(stderr, "%s already exists. Choose another name, or add --force to replace it.\n", o.filename); return EXIT_USAGE; }
    } else if (o.filename) return zb_usage_error(&o.common, "Not understood", o.filename);

    if (!strcmp(o.common.verb, "format") || !strcmp(o.common.verb, "relabel")) {
        char checked[17];
        const char *problem;
        if (!o.name && !strcmp(o.common.verb, "format")) o.name = "UNTITLED";     /* like a new disk on a modern computer */
        if (!o.name) return zb_usage_error(&o.common, "Please give the disk a name, for example --name \"MY DISK\"", NULL);
        if ((problem = zb_prepare_disk_text(o.name, checked, 17)) != NULL) { fprintf(stderr, "The disk name %s%s.\n", problem, strstr(problem, "long") ? ". It can have up to 16 characters" : ""); return EXIT_USAGE; }
        if (o.quick && o.id) return zb_usage_error(&o.common, "A quick format keeps the disk's old ID. Leave out --id, or leave out --quick", NULL);
        if (o.id && strlen(o.id) != 2) return zb_usage_error(&o.common, "The ID must be exactly 2 characters", o.id);
        if (o.id && (problem = zb_prepare_disk_text(o.id, checked, 3)) != NULL) { fprintf(stderr, "The ID %s.\n", problem); return EXIT_USAGE; }
    }
    if ((!strcmp(o.common.verb, "format") || !strcmp(o.common.verb, "write")) && !o.common.force && !zb_system_can_ask())
        return zb_usage_error(&o.common, "Erasing a disk needs your permission, and nobody is here to give it. Add --force to erase without asking", NULL);

    if (o.filename) snprintf(log_name, sizeof log_name, !strcmp(o.common.verb, "write") ? "%s.write.log" : "%s.log", o.filename);
    else if (!strcmp(o.common.verb, "relabel")) snprintf(log_name, sizeof log_name, "zbimage-relabel.log");
    else if (!strcmp(o.common.verb, "format")) snprintf(log_name, sizeof log_name, "zbimage-format.log");
    return zb_run(&o.common, do_work, &o, log_name[0] ? log_name : NULL);
}
