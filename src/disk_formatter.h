/* ZoomBlaster: preparing a disk for use, with the drive's own DOS.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DISK_FORMATTER_H
#define ZB_DISK_FORMATTER_H
#include "drive.h"

typedef struct zb_disk_title {
    char name[17], id[3];
    int blocks_free;              /* -1 if it was not asked for */
} zb_disk_title;

/* Reads the name, ID and, if wanted, free space from the disk's directory.
 * ZB_DRIVE_ERROR: the disk is blank, missing or damaged; see status_text. */
zb_result zb_read_disk_title(zb_drive *drive, zb_disk_title *title, bool with_free_space);

/* The same, and calls on_line for each file: its size and the rest of the line,
 * which is the name in quotes and the type. */
zb_result zb_list_disk(zb_drive *drive, zb_disk_title *title, bool whole, void (*on_line)(void *context, int blocks, const uint8_t *text, int length), void *context);

/* Commodore characters to plain text, without the padding at the end. */
void zb_disk_text(char *to, const uint8_t *from, int length);

/* Turns what the user typed into a disk name or ID the DOS accepts. Returns
 * NULL, or what is wrong with it. `size` includes the final zero. */
const char *zb_prepare_disk_text(const char *typed, char *prepared, int size);

/* After the drive failed to read a disk, call this before formatting it.
 * The 1541 remembers such a failure. Formatting then writes every track, skips
 * the directory without a word, and still reports 00, OK. */
zb_result zb_forget_unreadable_disk(zb_drive *drive);

/* Formats the disk. Without an ID this is the DOS's quick format, which needs
 * a disk that this kind of drive has formatted before. ZB_OK means that the
 * drive reports success; ZB_DRIVE_ERROR that it does not, see *dos_error. */
zb_result zb_format_disk(zb_drive *drive, const char *name, const char *id, int sides, int *dos_error);
#endif
