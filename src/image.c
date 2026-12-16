/* ZoomBlaster "image": whole disks to and from image files.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "disk_formatter.h"
#include "disk_reader.h"
#include "log.h"
#include "system.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef ZOOMBLASTER_VERSION
#define ZOOMBLASTER_VERSION "development"
#endif

enum exit_code { EXIT_PERFECT = 0, EXIT_BAD_SECTORS = 1, EXIT_USAGE = 2, EXIT_FAILED = 3, EXIT_CANCELLED = 4 };
enum error_map { MAP_AUTO, MAP_ALWAYS, MAP_NEVER };

typedef struct options {
    const char *verb, *filename, *log_filename, *name, *id;
    int device, unit, adapter, retries, sides;
    bool standard_speed, force, verbose, end_stuck, quick;
    enum error_map error_map;
} options;

static const char help[] =
"ZoomBlaster image " ZOOMBLASTER_VERSION " - Commodore disks to image files, with a ZoomFloppy\n"
"\n"
"  image detect                          Show the drives that are connected\n"
"  image read --device 8 mydisk.d64      Read a whole disk into an image file\n"
"  image format --device 8 --name \"MY DISK\"\n"
"                                        Format a disk. ERASES EVERYTHING on it\n"
"  image reset                           Free a stuck ZoomFloppy and reset the drives\n"
"\n"
"For read, the end of the file name picks the kind of disk:\n"
"  .d64  1541, 1541-II, 1571 (one side), 2031, 4040\n"
"  .d71  1571 (both sides)      .d81  1581\n"
"  .d80  8050                   .d82  SFD-1001, 8250       .d67  2040, 3040\n"
"\n"
"Options:\n"
"  --device N       Device number of the drive, usually 8 (the default) to 11\n"
"  --drive N        Dual drives only: 0 (the default) or 1\n"
"  --log FILE       Save a log of everything that was sent and received\n"
"  --verbose        Show that log on the screen while working\n"
"  --adapter N      With several ZoomFloppies: 0 (the default), 1, ...\n"
"\n"
"Options for read:\n"
"  --speed S        auto (the default: fast when possible) or standard\n"
"  --retries N      Extra tries for bad sectors, 0 to 20 (default 2)\n"
"  --error-map M    auto (the default: only if sectors are bad), always or never\n"
"  --force          Replace the image file if it already exists\n"
"\n"
"Options for format:\n"
"  --name NAME      Name of the disk, up to 16 characters\n"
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

static int usage_error(const char *message, const char *detail)
{
    fprintf(stderr, "%s%s%s\nType \"image --help\" to see how it works.\n", message, detail ? ": " : "", detail ? detail : "");
    return EXIT_USAGE;
}

static bool parse_number(const char *text, int low, int high, int *value)
{
    char *end;
    long number = strtol(text, &end, 10);
    if (!*text || *end || number < low || number > high) return false;
    *value = (int)number;
    return true;
}

/* Returns -1 to carry on, or an exit code. */
static int parse(int count, char **words, options *o)
{
    for (int i = 1; i < count; i++) {
        const char *word = words[i], *value = i + 1 < count ? words[i + 1] : NULL;
        if (!strcmp(word, "--help") || !strcmp(word, "-h") || !strcmp(word, "/?")) { fputs(help, stdout); return EXIT_PERFECT; }
        if (!strcmp(word, "--version")) { puts("ZoomBlaster " ZOOMBLASTER_VERSION); return EXIT_PERFECT; }
        if (!strcmp(word, "--force")) { o->force = true; continue; }
        if (!strcmp(word, "--verbose")) { o->verbose = true; continue; }
        if (!strcmp(word, "--quick")) { o->quick = true; continue; }
        if (!strcmp(word, "--end-stuck")) { o->end_stuck = true; continue; }
        if (word[0] == '-' && word[1]) {
            bool good = value != NULL, known = true;
            if (!strcmp(word, "--device")) good = good && parse_number(value, 4, 30, &o->device);
            else if (!strcmp(word, "--drive")) good = good && parse_number(value, 0, 1, &o->unit);
            else if (!strcmp(word, "--adapter")) good = good && parse_number(value, 0, 15, &o->adapter);
            else if (!strcmp(word, "--retries")) good = good && parse_number(value, 0, 20, &o->retries);
            else if (!strcmp(word, "--sides")) good = good && parse_number(value, 1, 2, &o->sides);
            else if (!strcmp(word, "--name")) o->name = value;
            else if (!strcmp(word, "--id")) o->id = value;
            else if (!strcmp(word, "--log")) o->log_filename = value;
            else if (!strcmp(word, "--speed")) { good = good && (!strcmp(value, "auto") || !strcmp(value, "standard")); o->standard_speed = good && value[0] == 's'; }
            else if (!strcmp(word, "--error-map")) {
                good = good && (!strcmp(value, "auto") || !strcmp(value, "always") || !strcmp(value, "never"));
                if (good) o->error_map = value[0] == 'n' ? MAP_NEVER : value[1] == 'l' ? MAP_ALWAYS : MAP_AUTO;
            } else known = false;
            if (!known) return usage_error("Unknown option", word);
            if (!good) return usage_error("Missing or wrong value after", word);
            i++;
            continue;
        }
        if (!o->verb) o->verb = word;
        else if (!o->filename) o->filename = word;
        else return usage_error("One file name at a time, please. Not understood", word);
    }
    if (!o->verb) { fputs(help, stdout); return EXIT_USAGE; }
    return -1;
}

static void explain_open_failure(zb_result result)
{
    char names[300];
    fprintf(stderr, "Cannot use the ZoomFloppy: %s.\n", zb_result_text(result));
    if (result == ZB_BUSY) {
        if (zb_system_stuck_programs(names, sizeof names, false))
            fprintf(stderr, "Still running: %s\nIf it has hung, this closes it and frees the ZoomFloppy:\n  image reset --end-stuck\n", names);
        else fputs("Close CBMXfer, VICE or whatever else is talking to it, then try again.\n", stderr);
    } else if (result == ZB_NO_DRIVER) {
        fputs("Install the ZoomFloppy driver that comes with OpenCBM. ZoomBlaster uses the same one.\n", stderr);
    } else if (result == ZB_STUCK) {
        fputs("Please unplug its USB cable, plug it back in, and try again.\n", stderr);
    }
}

static void no_drives_hint(const zb_adapter *adapter)
{
    fprintf(stderr, "Is the drive switched on and connected? The ZoomFloppy is set to its %s port.\n",
            adapter->is_ieee488 ? "IEEE-488" : "serial (IEC)");
    fputs("It chooses a port only once, when its USB cable is plugged in. For an IEEE-488 drive, such as\n"
          "an SFD-1001: switch the drive on first, then plug in the USB cable.\n", stderr);
}

static int detect(zb_adapter *adapter)
{
    int found = 0;
    for (int device = 8; device <= 15; device++) {
        zb_drive drive;
        zb_result result;
        zb_drive_init(&drive, adapter, device, 0);
        if (zb_drive_is_present(&drive, &result)) {
            found++;
            result = zb_drive_identify(&drive);
            printf("Device %2d: %s", device, drive.model);
            if (drive.family == ZB_FAMILY_UNKNOWN && result == ZB_OK) printf(" (ROM signature %04x)", drive.rom_signature);
            if (result != ZB_OK) printf(" (%s)", zb_result_text(result));
            putchar('\n');
            fflush(stdout);
        }
        if (result == ZB_CANCELLED || result == ZB_GONE) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return result == ZB_GONE ? EXIT_FAILED : EXIT_CANCELLED; }
        if (adapter->needs_recovery && zb_adapter_recover(adapter, "a drive did not answer") != ZB_OK) return EXIT_FAILED;
    }
    if (found) return EXIT_PERFECT;
    puts("No drives found.");
    no_drives_hint(adapter);
    return EXIT_FAILED;
}

static int reset(zb_adapter *adapter)
{
    zb_result result = adapter->was_interrupted ? ZB_OK : zb_adapter_recover(adapter, "the reset command");
    if (result != ZB_OK) { explain_open_failure(result); return EXIT_FAILED; }
    puts("The ZoomFloppy answers and the drives have been reset.");
    return EXIT_PERFECT;
}

/* Finds the drive and asks what it is. Returns -1 to carry on, or an exit code. */
static int connect(zb_adapter *adapter, const options *o, zb_drive *drive)
{
    zb_result result;
    zb_drive_init(drive, adapter, o->device, o->unit);
    if (!zb_drive_is_present(drive, &result)) {
        if (result == ZB_OK) { fprintf(stderr, "No drive answers as device %d.\n", o->device); no_drives_hint(adapter); return EXIT_FAILED; }
        if (result == ZB_CANCELLED) { fputs("Cancelled.\n", stderr); return EXIT_CANCELLED; }
        if (result == ZB_GONE || zb_adapter_recover(adapter, "the drive did not answer at first") != ZB_OK) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return EXIT_FAILED; }
    }
    result = zb_drive_wait_until_ready(drive, 15000);
    if (result == ZB_OK) result = zb_drive_identify(drive);
    if (result != ZB_OK && result != ZB_CANCELLED && result != ZB_GONE) {
        puts("The drive stopped answering. Resetting it.");
        result = zb_adapter_recover(adapter, "the drive could not be identified");
        if (result == ZB_OK) result = zb_drive_wait_until_ready(drive, 15000);
        if (result == ZB_OK) result = zb_drive_identify(drive);
    }
    if (result != ZB_OK) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED; }
    return -1;
}

/* ---- formatting ---- */
static zb_transport *waiting_transport;
static uint64_t waiting_since;
static long seconds_shown;

static void show_waiting(void)
{
    long seconds = (long)((waiting_transport->now_ms(waiting_transport) - waiting_since) / 1000);
    if (seconds == seconds_shown) return;
    seconds_shown = seconds;
    printf("\rFormatting... %ld:%02ld", seconds / 60, seconds % 60);
    fflush(stdout);
}

static bool ask_for_yes(const char *question)
{
    char answer[16];
    printf("%s Type yes to go ahead: ", question);
    fflush(stdout);
    if (!fgets(answer, sizeof answer, stdin) || zb_cancel_requested) { putchar('\n'); return false; }
    answer[strcspn(answer, "\r\n")] = 0;
    return !strcmp(answer, "yes") || !strcmp(answer, "YES") || !strcmp(answer, "Yes");
}

static int write_protected(void)
{
    fputs("The disk is write protected. Nothing was erased.\nUncover the notch on its edge to format it.\n", stderr);
    return EXIT_FAILED;
}

static int format_failed(const zb_drive *drive, int dos_error, bool quick)
{
    if (dos_error == 26) return write_protected();
    fprintf(stderr, "The drive says: %s\n", drive->status_text);
    if (quick) fputs("A quick format only works on a disk that this kind of drive has formatted before.\n"
                     "Is the right disk in the drive, with the door closed? If so, leave out --quick\nto format it from scratch.\n", stderr);
    else fputs("The disk could not be formatted. Is it in the drive, with the door closed? If so, it may\n"
               "be damaged or high density (these drives need double density disks), or the drive's\n"
               "head may need cleaning.\n", stderr);
    return EXIT_FAILED;
}

static int format_disk(zb_adapter *adapter, const options *o)
{
    static const char id_letters[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    char name[17], id[3], question[200];
    zb_disk_title before, after;
    zb_drive drive;
    zb_result result;
    int exit_code, dos_error = 0, protected_disk;
    unsigned long seconds;

    zb_prepare_disk_text(o->name, name, sizeof name);            /* checked before, in main */
    if (o->id) zb_prepare_disk_text(o->id, id, sizeof id);
    else { unsigned now = (unsigned)time(NULL); id[0] = id_letters[now / 32 % 32]; id[1] = id_letters[now % 32]; id[2] = 0; }

    exit_code = connect(adapter, o, &drive);
    if (exit_code >= 0) return exit_code;
    if (o->sides && (drive.family != ZB_FAMILY_157X || o->quick)) {
        fputs("--sides is only for a full format in a 1571.\n", stderr);
        return EXIT_USAGE;
    }
    printf("Device %d: %s\n", o->device, drive.model);

    /* Look first: the 1541 calls a protected disk just a "read error". */
    protected_disk = zb_drive_is_write_protected(&drive);
    if (protected_disk == 1) return write_protected();
    result = protected_disk < 0 ? (zb_result)protected_disk : zb_read_disk_title(&drive, &before, false);
    /* A 1541 says "74 drive not ready" both without a disk and with one that
     * was never formatted, so that is no reason to stop here. */
    if (result == ZB_DRIVE_ERROR && o->quick) return format_failed(&drive, atoi(drive.status_text), true);
    if (result == ZB_OK) snprintf(question, sizeof question, "The disk in the drive is called \"%s\" (ID %s).\nThis ERASES EVERYTHING on it.", before.name, before.id);
    else if (result == ZB_DRIVE_ERROR) snprintf(question, sizeof question, "There is no readable disk in the drive. It may be blank, or made for another kind of drive.\nThis ERASES ANYTHING that may be on it.");
    else { fprintf(stderr, "Stopped: %s. Nothing was erased.\n", zb_result_text(result)); return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED; }
    if (o->force) printf("%s\n", question);
    else if (!ask_for_yes(question)) { puts("Nothing was erased."); return EXIT_CANCELLED; }

    if (result == ZB_DRIVE_ERROR && (result = zb_forget_unreadable_disk(&drive)) != ZB_OK) {
        fprintf(stderr, "Stopped: %s. Nothing was erased.\n", zb_result_text(result));
        return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED;
    }

    waiting_transport = adapter->transport;
    waiting_since = waiting_transport->now_ms(waiting_transport);
    seconds_shown = -1;
    if (zb_system_is_screen() && !o->verbose) zb_on_wait = show_waiting;
    else { puts("Formatting..."); fflush(stdout); }
    result = zb_format_disk(&drive, name, o->quick ? NULL : id, o->sides ? o->sides : !strcmp(drive.model, "1570") ? 1 : 2, &dos_error);
    if (zb_on_wait) putchar('\n');
    zb_on_wait = NULL;
    seconds = (unsigned long)((waiting_transport->now_ms(waiting_transport) - waiting_since) / 1000);
    if (result == ZB_DRIVE_ERROR) return format_failed(&drive, dos_error, o->quick);
    if (result != ZB_OK) {
        fprintf(stderr, "Stopped: %s.\nThe disk may be only partly formatted. Format it again before you use it.\n", zb_result_text(result));
        return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED;
    }
    /* Do not take the drive's word for it. */
    result = zb_read_disk_title(&drive, &after, true);
    if (result != ZB_OK || strcmp(after.name, name) || strcmp(after.id, o->quick ? before.id : id)) {
        fputs("The drive says it worked, but the new directory does not read back correctly. Do not trust this disk.\n", stderr);
        if (result == ZB_DRIVE_ERROR) fprintf(stderr, "The drive says: %s\n", drive.status_text);
        return EXIT_FAILED;
    }
    printf("Done: \"%s\" (ID %s), %d blocks free (%lu:%02lu)\n", after.name, after.id, after.blocks_free, seconds / 60, seconds % 60);
    return EXIT_PERFECT;
}

/* ---- reading ---- */
typedef struct display { char row[64]; int track; bool live; int bad; } display;
static display screen;

static void finish_row(void) { if (screen.track) { if (screen.live) printf("\rTrack %3d  %s", screen.track, screen.row); else printf("Track %3d  %s", screen.track, screen.row); putchar('\n'); fflush(stdout); } screen.track = 0; }

static void show_sector(zb_disk_reader *reader, int track, int sector, int code)
{
    if (track != screen.track) {
        int sectors = zb_format_sectors(reader->format, track);
        finish_row();
        screen.track = track;
        memset(screen.row, ' ', (size_t)sectors); screen.row[sectors] = 0;
    }
    screen.row[sector] = code == ZB_SECTOR_OK ? '.' : 'X';
    if (screen.live) { printf("\rTrack %3d  %s", track, screen.row); fflush(stdout); }
}

static void show_notice(zb_disk_reader *reader, const char *text) { (void)reader; finish_row(); printf("  %s\n", text); fflush(stdout); }

static bool write_image(const char *filename, const zb_disk_reader *reader, bool with_map)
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

static int read_disk(zb_adapter *adapter, const options *o)
{
    const zb_disk_format *format = zb_format_from_filename(o->filename);
    zb_disk_reader reader = { 0 };
    zb_drive drive;
    zb_result result;
    char partial[1100];
    int blocks, bad = 0, unread = 0, exit_code = EXIT_FAILED;
    uint64_t started;

    exit_code = connect(adapter, o, &drive);
    if (exit_code >= 0) return exit_code;
    exit_code = EXIT_FAILED;
    if (!zb_format_fits_drive(format, drive.family)) {
        fprintf(stderr, "Device %d is a %s. It cannot read a .%s disk; use a file name ending in .%s instead.\n",
                o->device, drive.model, format->extension, zb_format_usual_for(drive.family)->extension);
        return EXIT_FAILED;
    }

    blocks = zb_format_blocks(format);
    reader.drive = &drive; reader.format = format; reader.allow_fast = !o->standard_speed; reader.retries = o->retries;
    reader.on_sector = show_sector; reader.on_notice = show_notice;
    reader.data = malloc((size_t)blocks * 256); reader.codes = malloc((size_t)blocks);
    if (!reader.data || !reader.codes) { fputs("Out of memory.\n", stderr); goto done; }
    memset(&screen, 0, sizeof screen);
    screen.live = zb_system_is_screen() && !o->verbose;

    printf("Device %d: %s\nReading a %s into %s\n", o->device, drive.model, format->description, o->filename);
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
            for (int track = 1, block = 0, shown = 0; track <= format->tracks; track++)
                for (int sector = 0; sector < zb_format_sectors(format, track); sector++, block++)
                    if (reader.codes[block] != ZB_SECTOR_OK) {
                        int dos = zb_dos_error_from_code(reader.codes[block]);
                        if (shown++ < 30) printf("  Track %2d sector %2d: %s (error %d)\n", track, sector, zb_dos_error_meaning(dos), dos);
                        else if (shown == 31) puts("  ... and more");
                    }
            printf("Bad sectors are zeros in the image%s.\n", with_map ? ", and marked in its error map" : "");
        } else printf("\nAll %d sectors read perfectly.\n", blocks);
        printf("Saved %s (%lu:%02lu)\n", o->filename, seconds / 60, seconds % 60);
        if (reader.jams) printf("The drive got stuck %d time%s and was freed each time.\n", reader.jams, reader.jams == 1 ? "" : "s");
        exit_code = bad ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    } else {
        if (result == ZB_CANCELLED) { puts("\nCancelled."); exit_code = EXIT_CANCELLED; }
        else if (result == ZB_DRIVE_ERROR) {
            fprintf(stderr, "\nThe drive says: %s\nIs there a formatted disk in it, with the door closed?\n", drive.status_text);
        } else if (result == ZB_DRIVE_SILENT) {
            fputs("\nStopped: the drive does not answer, even after several resets.\nCheck its power and cable, then try again.\n", stderr);
        } else if (result == ZB_STUCK) {
            fputs("\nStopped: the drive comes back after each reset, but then gets stuck again at once.\n", stderr);
        } else fprintf(stderr, "\nStopped: %s.\n", zb_result_text(result));
        if (unread < blocks) {
            snprintf(partial, sizeof partial, "%s.partial", o->filename);
            if (write_image(partial, &reader, true)) printf("The %d sectors read so far are in %s\n", blocks - unread - bad, partial);
        }
    }
done:
    free(reader.data); free(reader.codes);
    return exit_code;
}

static bool file_exists(const char *filename) { FILE *file = fopen(filename, "rb"); if (file) fclose(file); return file != NULL; }

static int run(const options *o)
{
    zb_adapter adapter;
    zb_result result;
    char names[300], log_name[1100] = "";
    int exit_code;

    if (o->end_stuck && zb_system_stuck_programs(names, sizeof names, true)) printf("Closed: %s\n", names);
    result = zb_adapter_open(&adapter, o->adapter);
    if (result != ZB_OK) { explain_open_failure(result); exit_code = EXIT_FAILED; }
    else {
        if (adapter.was_interrupted) puts("An earlier program left the ZoomFloppy stuck. Freed it.");
        exit_code = !strcmp(o->verb, "read") ? read_disk(&adapter, o) : !strcmp(o->verb, "format") ? format_disk(&adapter, o) : !strcmp(o->verb, "reset") ? reset(&adapter) : detect(&adapter);
        zb_adapter_close(&adapter);
    }
    if (o->log_filename) snprintf(log_name, sizeof log_name, "%s", o->log_filename);
    else if (o->filename && (exit_code == EXIT_FAILED || (result == ZB_OK && adapter.recoveries && exit_code != EXIT_CANCELLED)))
        snprintf(log_name, sizeof log_name, "%s.log", o->filename);
    else if (!strcmp(o->verb, "format") && exit_code == EXIT_FAILED) snprintf(log_name, sizeof log_name, "image-format.log");
    if (log_name[0]) {
        if (zb_log_save(log_name)) printf("The log is in %s\n", log_name);
        else fprintf(stderr, "Could not write the log to %s\n", log_name);
    }
    return exit_code;
}

int main(int count, char **words)
{
    options o = { 0 };
    int exit_code;
    o.device = 8; o.retries = 2;
    exit_code = parse(count, words, &o);
    if (exit_code >= 0) return exit_code;
    if (strcmp(o.verb, "read") && strcmp(o.verb, "detect") && strcmp(o.verb, "reset") && strcmp(o.verb, "format")) return usage_error("Unknown command", o.verb);
    if (!strcmp(o.verb, "read")) {
        if (!o.filename) return usage_error("Please give a file name, for example mydisk.d64", NULL);
        if (strlen(o.filename) > 1000) return usage_error("That file name is too long", NULL);
        if (!zb_format_from_filename(o.filename)) return usage_error("The file name must end in .d64, .d71, .d81, .d80, .d82 or .d67", o.filename);
        if (!o.force && file_exists(o.filename)) { fprintf(stderr, "%s already exists. Choose another name, or add --force to replace it.\n", o.filename); return EXIT_USAGE; }
    } else if (o.filename) return usage_error("Not understood", o.filename);

    if (!strcmp(o.verb, "format")) {
        char checked[17];
        const char *problem;
        if (!o.name) return usage_error("Please give the disk a name, for example --name \"MY DISK\"", NULL);
        if ((problem = zb_prepare_disk_text(o.name, checked, 17)) != NULL) { fprintf(stderr, "The disk name %s%s.\n", problem, strstr(problem, "long") ? ". It can have up to 16 characters" : ""); return EXIT_USAGE; }
        if (o.quick && o.id) return usage_error("A quick format keeps the disk's old ID. Leave out --id, or leave out --quick", NULL);
        if (o.id && strlen(o.id) != 2) return usage_error("The ID must be exactly 2 characters", o.id);
        if (o.id && (problem = zb_prepare_disk_text(o.id, checked, 3)) != NULL) { fprintf(stderr, "The ID %s.\n", problem); return EXIT_USAGE; }
        if (!o.force && !zb_system_can_ask()) return usage_error("Formatting needs your permission, and nobody is here to give it. Add --force to erase without asking", NULL);
    }

    zb_log_start(o.verbose);
    zb_log("ZoomBlaster image %s, %s", ZOOMBLASTER_VERSION, o.verb);
    zb_system_catch_cancel();
    exit_code = run(&o);
    zb_log_end();
    zb_system_finished();
    return exit_code;
}
