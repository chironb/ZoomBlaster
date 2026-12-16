/* ZoomBlaster: putting files on a disk and deleting them, with the drive's own
 * DOS, which looks after the directory.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_FILE_WRITER_H
#define ZB_FILE_WRITER_H
#include "directory.h"

/* Turns a name into one the DOS accepts. Returns NULL, or what is wrong. */
const char *zb_prepare_file_name(const char *typed, char *prepared);

typedef struct zb_new_file {
    const char *name;                   /* from zb_prepare_file_name */
    char type;                          /* P, S, U, or L for REL */
    int record_length;                  /* REL files: 1 to 254. Otherwise 0 */
    const uint8_t *data;
    size_t size;
} zb_new_file;

/* Writes a new file. After a jam it tries again. If it does not work out, what
 * was written is removed. ZB_DRIVE_ERROR: see drive->status_text. */
zb_result zb_write_file(zb_disk_transfer *transfer, const zb_new_file *file, zb_block_counter on_block, void *context);

/* Deletes all files with exactly this name. *count: how many there were. */
zb_result zb_delete_file(zb_drive *drive, const uint8_t *name, int length, int *count);
/* Gives a file another name. `name` comes from zb_prepare_file_name. */
zb_result zb_rename_file(zb_drive *drive, const uint8_t *old_name, int old_length, const char *name);
/* Can the DOS be told to delete just this name? */
bool zb_is_plain_name(const uint8_t *name, int length);
int zb_blocks_needed(size_t size);
#endif
