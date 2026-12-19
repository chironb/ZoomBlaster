/* ZoomBlaster: what its programs have in common.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "common.h"
#include "log.h"
#include "system.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int zb_usage_error(const common_options *o, const char *message, const char *detail)
{
    fprintf(stderr, "%s%s%s\nType \"%s --help\" to see how it works.\n", message, detail ? ": " : "", detail ? detail : "", o->program);
    return EXIT_USAGE;
}


bool zb_parse_number(const char *text, int low, int high, int *value)
{
    char *end;
    long number = strtol(text, &end, 10);
    if (!*text || *end || number < low || number > high) return false;
    *value = (int)number;
    return true;
}


static void explain_open_failure(const common_options *o, zb_result result)
{
    char names[300];
    fprintf(stderr, "Cannot use the ZoomFloppy: %s.\n", zb_result_text(result));
    if (result == ZB_BUSY) {
        if (zb_system_stuck_programs(names, sizeof names, false))
            fprintf(stderr, "Still running: %s\nIf it has hung, this closes it and frees the ZoomFloppy:\n  %s reset --end-stuck\n", names, o->program);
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


/* Says everything there is to know about the drive itself. */
zb_result zb_show_details(zb_drive *drive, const char *indent)
{
    zb_drive_details details;
    zb_result result = zb_drive_examine(drive, &details);
    if (drive->units) {
        printf("%s%s", indent, drive->units == 2 ? "Two drives" : "One drive");
        printf(drive->sides == 2 ? ", uses both sides of a disk\n" : ", uses one side of a disk\n");
    }
    if (drive->greeting[0]) printf("%sDOS: \"%s\"\n", indent, drive->greeting);
    if (result == ZB_OK && details.rom[0]) printf("%sROM: %s\n", indent, details.rom);
    if (details.controller[0]) printf("%sDisk controller ROM: %s\n", indent, details.controller);
    if (!details.rom[0]) printf("%sROM signature: %04x\n", indent, drive->rom_signature);
    fflush(stdout);
    return result;
}

/* If the drive jams while it is being asked, reset it and ask once more. */
static zb_result identify(zb_adapter *adapter, zb_drive *drive)
{
    zb_result result = zb_drive_identify(drive);
    if (result == ZB_OK || result == ZB_CANCELLED || result == ZB_GONE) return result;
    puts("The drive stopped answering. Resetting it.");
    result = zb_adapter_recover(adapter, "the drive could not be identified");
    if (result == ZB_OK) result = zb_drive_wait_until_ready(drive, 15000);
    return result == ZB_OK ? zb_drive_identify(drive) : result;
}

/* Where to look for drives. Other numbers need a special command, and then
 * --device. */
enum { FIRST_USUAL_DEVICE = 8, LAST_USUAL_DEVICE = 15 };

/* The MSD's DOS and the ZoomFloppy are too quick for each other on IEEE-488:
 * now and then the DOS sends one byte and then decides nobody is listening
 * (see drivecode/msdbus.inc). Whole disks go with ZoomBlaster's own programs,
 * which do not have that trouble; everything else still goes through the DOS. */
static void warn_about_bus(const zb_drive *drive)
{
    if (!drive->is_msd || !drive->adapter->is_ieee488) return;
    fprintf(stderr, "Note: on IEEE-488 the %s's own DOS now and then stops in the middle of an answer,\n"
                    "so some steps wait a second or two. Disks and files are read and written by ZoomBlaster's\n"
                    "own programs, at full speed; REL files and disk commands still go through the drive's DOS.\n", drive->model);
}

static int detect(zb_adapter *adapter, const common_options *o)
{
    int found = 0, first = o->device_given ? o->device : FIRST_USUAL_DEVICE, last = o->device_given ? o->device : LAST_USUAL_DEVICE;
    for (int device = first; device <= last; device++) {
        zb_drive drive;
        zb_result result;
        zb_drive_init(&drive, adapter, device, 0);
        if (zb_drive_is_present(&drive, &result)) {
            found++;
            result = identify(adapter, &drive);
            printf("Device %2d: %s", device, drive.model);
            if (result != ZB_OK) printf(" (%s)", zb_result_text(result));
            putchar('\n');
            fflush(stdout);
            if (result == ZB_OK) result = zb_show_details(&drive, "           ");
            if (result == ZB_OK) warn_about_bus(&drive);
        }
        if (result == ZB_CANCELLED || result == ZB_GONE) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return result == ZB_GONE ? EXIT_FAILED : EXIT_CANCELLED; }
        if (adapter->needs_recovery && zb_adapter_recover(adapter, "a drive did not answer") != ZB_OK) return EXIT_FAILED;
    }
    if (found) return EXIT_PERFECT;
    if (o->device_given) printf("No drive answers as device %d.\n", o->device); else puts("No drives found.");
    no_drives_hint(adapter);
    return EXIT_FAILED;
}


static int reset(zb_adapter *adapter, const common_options *o)
{
    zb_result result = adapter->was_interrupted ? ZB_OK : zb_adapter_recover(adapter, "the reset command");
    if (result != ZB_OK) { explain_open_failure(o, result); return EXIT_FAILED; }
    puts("The ZoomFloppy answers and the drives have been reset.");
    return EXIT_PERFECT;
}


/* Without --device: uses the drive if there is just one. With more of them it
 * shows which ones there are and stops, because a guess could change the wrong
 * disk. Returns -1 to carry on, or an exit code. */
static int choose_device(zb_adapter *adapter, int *chosen)
{
    int found[LAST_USUAL_DEVICE - FIRST_USUAL_DEVICE + 1], count = 0;
    bool was_reset = false;
    for (int device = FIRST_USUAL_DEVICE; device <= LAST_USUAL_DEVICE; device++) {
        zb_drive drive;
        zb_result result;
        zb_drive_init(&drive, adapter, device, 0);
        if (zb_drive_is_present(&drive, &result)) found[count++] = device;
        else if (result == ZB_CANCELLED) { fputs("Cancelled.\n", stderr); return EXIT_CANCELLED; }
        else if (result != ZB_OK) {
            /* A drive that hangs can make it look as if every number is taken.
             * Reset the drives and look again from the start. */
            if (result == ZB_GONE || was_reset || zb_adapter_recover(adapter, "a drive did not answer") != ZB_OK) {
                fprintf(stderr, "Stopped: %s.\n", zb_result_text(result));
                return EXIT_FAILED;
            }
            zb_log("looking for the drives again");
            was_reset = true; count = 0; device = FIRST_USUAL_DEVICE - 1;
        }
    }
    zb_log("looked for drives: found %d", count);
    if (count == 1) { *chosen = found[0]; return -1; }
    if (!count) { fputs("No drives found.\n", stderr); no_drives_hint(adapter); return EXIT_FAILED; }
    fputs("More than one drive is connected:\n", stderr);
    for (int i = 0; i < count; i++) {
        zb_drive drive;
        zb_drive_init(&drive, adapter, found[i], 0);
        if (identify(adapter, &drive) == ZB_OK) fprintf(stderr, "  Device %2d: %s\n", found[i], drive.model);
        else fprintf(stderr, "  Device %2d\n", found[i]);
    }
    fprintf(stderr, "Please say which one to use, for example: --device %d\n", found[0]);
    return EXIT_USAGE;
}

/* Finds the drive and asks what it is. Returns -1 to carry on, or an exit code. */
int zb_connect(zb_adapter *adapter, const common_options *o, zb_drive *drive)
{
    zb_result result;
    int device = o->device;
    if (!o->device_given) {
        int exit_code = choose_device(adapter, &device);
        if (exit_code >= 0) return exit_code;
    }
    zb_drive_init(drive, adapter, device, o->unit);
    if (!zb_drive_is_present(drive, &result)) {
        if (result == ZB_OK) { fprintf(stderr, "No drive answers as device %d.\n", device); no_drives_hint(adapter); return EXIT_FAILED; }
        if (result == ZB_CANCELLED) { fputs("Cancelled.\n", stderr); return EXIT_CANCELLED; }
        if (result == ZB_GONE || zb_adapter_recover(adapter, "the drive did not answer at first") != ZB_OK) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return EXIT_FAILED; }
    }
    result = zb_drive_wait_until_ready(drive, 15000);
    if (result == ZB_OK) result = identify(adapter, drive);
    else if (result != ZB_CANCELLED && result != ZB_GONE) {
        puts("The drive stopped answering. Resetting it.");
        result = zb_adapter_recover(adapter, "the drive did not answer");
        if (result == ZB_OK) result = zb_drive_wait_until_ready(drive, 15000);
        if (result == ZB_OK) result = zb_drive_identify(drive);
    }
    /* A 1571 starts as a 1541 and sees only one side of its disks. */
    if (result == ZB_OK && drive->family == ZB_FAMILY_157X && drive->sides == 2) result = zb_drive_command(drive, "U0>M1", -1);
    if (result != ZB_OK) { fprintf(stderr, "Stopped: %s.\n", zb_result_text(result)); return result == ZB_CANCELLED ? EXIT_CANCELLED : EXIT_FAILED; }
    if (o->unit && drive->units == 1) { fprintf(stderr, "Device %d is a %s. It has only one drive, number 0, so leave out --drive 1.\n", device, drive->model); return EXIT_USAGE; }
    warn_about_bus(drive);
    return -1;
}


bool zb_ask_for_yes(const char *question)
{
    char answer[16];
    printf("%s Type yes to go ahead: ", question);
    fflush(stdout);
    if (!fgets(answer, sizeof answer, stdin) || zb_cancel_requested) { putchar('\n'); return false; }
    answer[strcspn(answer, "\r\n")] = 0;
    return !strcmp(answer, "yes") || !strcmp(answer, "YES") || !strcmp(answer, "Yes");
}


bool zb_file_exists(const char *filename) { FILE *file = fopen(filename, "rb"); if (file) fclose(file); return file != NULL; }



int zb_parse_common_option(common_options *o, const char *word, const char *value)
{
    bool good = value != NULL;
    if (!strcmp(word, "--force")) { o->force = true; return 1; }
    if (!strcmp(word, "--verbose")) { o->verbose = true; return 1; }
    if (!strcmp(word, "--end-stuck")) { o->end_stuck = true; return 1; }
    if (!strcmp(word, "--device")) { good = good && zb_parse_number(value, 4, 30, &o->device); o->device_given = good; }
    else if (!strcmp(word, "--drive")) good = good && zb_parse_number(value, 0, 1, &o->unit);
    else if (!strcmp(word, "--adapter")) good = good && zb_parse_number(value, 0, 15, &o->adapter);
    else if (!strcmp(word, "--log")) o->log_filename = value;
    else return 0;
    if (good) return 2;
    zb_usage_error(o, "Missing or wrong value after", word);
    return -1;
}

static zb_transport *waiting_transport;
static const char *waiting_label;
static uint64_t waiting_since;
static long seconds_shown;

static void show_seconds(void)
{
    long seconds = (long)((waiting_transport->now_ms(waiting_transport) - waiting_since) / 1000);
    if (seconds == seconds_shown) return;
    seconds_shown = seconds;
    printf("\r%s... %ld:%02ld", waiting_label, seconds / 60, seconds % 60);
    fflush(stdout);
}

unsigned long zb_show_waiting(zb_adapter *adapter, const char *label)
{
    if (adapter) {
        waiting_transport = adapter->transport;
        waiting_since = waiting_transport->now_ms(waiting_transport);
        waiting_label = label; seconds_shown = 0;
        zb_on_wait = label && zb_system_is_screen() ? show_seconds : NULL;
        return 0;
    }
    if (zb_on_wait && seconds_shown) putchar('\n');
    zb_on_wait = NULL;
    return (unsigned long)((waiting_transport->now_ms(waiting_transport) - waiting_since) / 1000);
}

int zb_explain_write_protected(const char *what_did_not_happen)
{
    fprintf(stderr, "The disk is write protected. %s\nTo write to it, uncover the notch on its edge, or on a 3.5 inch disk, close the little window.\n", what_did_not_happen);
    return EXIT_FAILED;
}

int zb_explain_stop(const zb_drive *drive, zb_result result, const char *question)
{
    if (result == ZB_CANCELLED) { puts("\nCancelled."); return EXIT_CANCELLED; }
    if (result == ZB_DRIVE_ERROR) fprintf(stderr, "\nThe drive says: %s\n%s\n", drive->status_text, question);
    else if (result == ZB_DRIVE_SILENT) fputs("\nStopped: the drive does not answer, even after several resets.\nCheck its power and cable, then try again.\n", stderr);
    else if (result == ZB_STUCK) fputs("\nStopped: the drive comes back after each reset, but then gets stuck again at once.\n", stderr);
    else fprintf(stderr, "\nStopped: %s.\n", zb_result_text(result));
    return EXIT_FAILED;
}

int zb_run(const common_options *o, zb_work work, const void *options, const char *default_log)
{
    zb_adapter adapter;
    zb_result result;
    char names[300];
    const char *log_name = o->log_filename;
    int exit_code;

    zb_system_stay_awake();
    zb_log_start(o->verbose);
    zb_log("ZoomBlaster %s %s, %s", o->program, ZOOMBLASTER_VERSION, o->verb);
    zb_system_catch_cancel();

    if (o->end_stuck && zb_system_stuck_programs(names, sizeof names, true)) printf("Closed: %s\n", names);
    result = zb_adapter_open(&adapter, o->adapter);
    if (result != ZB_OK) { explain_open_failure(o, result); exit_code = EXIT_FAILED; }
    else {
        if (adapter.was_interrupted) puts("An earlier program left the ZoomFloppy stuck. Freed it.");
        exit_code = !strcmp(o->verb, "detect") ? detect(&adapter, o) : !strcmp(o->verb, "reset") ? reset(&adapter, o) : work(&adapter, options);
        zb_adapter_close(&adapter);
    }
    if (!log_name && (exit_code == EXIT_FAILED || (result == ZB_OK && adapter.recoveries && exit_code != EXIT_CANCELLED && strcmp(o->verb, "reset")))) log_name = default_log;
    if (log_name) {
        if (zb_log_save(log_name)) printf("The log is in %s\n", log_name);
        else fprintf(stderr, "Could not write the log to %s\n", log_name);
    }
    zb_log_end();
    zb_system_finished();
    return exit_code;
}
