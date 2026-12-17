/* ZoomBlaster: what its programs have in common: options, finding the drive,
 * asking before something is erased, and saving the log.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_COMMON_H
#define ZB_COMMON_H
#include "drive_model.h"

#ifndef ZOOMBLASTER_VERSION
#define ZOOMBLASTER_VERSION "development"
#endif

enum exit_code { EXIT_PERFECT = 0, EXIT_BAD_SECTORS = 1, EXIT_USAGE = 2, EXIT_FAILED = 3, EXIT_CANCELLED = 4 };

typedef struct common_options {
    const char *program, *verb, *log_filename;
    int device, unit, adapter;           /* device: only if device_given */
    bool device_given;
    bool force, verbose, end_stuck;
} common_options;

int zb_usage_error(const common_options *o, const char *message, const char *detail);
bool zb_parse_number(const char *text, int low, int high, int *value);
/* Handles one word of the command line if it is an option that all programs
 * have. Returns how many words it used, 0 if it is something else, or -1 after
 * complaining about its value. `value` is the next word, or NULL. */
int zb_parse_common_option(common_options *o, const char *word, const char *value);

/* Finds the drive and asks what it is. Returns -1 to carry on, or an exit code. */
zb_result zb_show_details(zb_drive *drive, const char *indent);
int zb_connect(zb_adapter *adapter, const common_options *o, zb_drive *drive);
bool zb_ask_for_yes(const char *question);
bool zb_file_exists(const char *filename);
int zb_explain_write_protected(const char *what_did_not_happen);
/* Says why a drive had to be given up, for results other than ZB_OK. */
int zb_explain_stop(const zb_drive *drive, zb_result result, const char *question);

/* Shows the time that a long step takes, if someone is looking at the screen.
 * Start it with the adapter and a label (NULL: nothing to show, only count).
 * End it with NULL; that returns the seconds it took. */
unsigned long zb_show_waiting(zb_adapter *adapter, const char *label);

/* Opens the adapter, does the work and tidies up. "detect" and "reset" are
 * done here. A log is saved if the user asked for one, or as default_log if
 * something went wrong. */
typedef int (*zb_work)(zb_adapter *adapter, const void *options);
int zb_run(const common_options *o, zb_work work, const void *options, const char *default_log);
#endif
