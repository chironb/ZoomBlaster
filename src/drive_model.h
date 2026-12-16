/* ZoomBlaster: finding out exactly which drive this is.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DRIVE_MODEL_H
#define ZB_DRIVE_MODEL_H
#include "drive.h"

/* Works out family, model, number of drives and sides. Needs no disk, moves
 * nothing, and leaves device number and open files' disks alone. */
zb_result zb_drive_identify(zb_drive *drive);

/* Also names the exact ROM version: a small program in the drive works out the
 * ROM's checksum. Takes about 2 seconds for a 1541. */
typedef struct zb_drive_details {
    char rom[160];             /* Commodore's part numbers, or what the ROM is called */
    char controller[120];      /* the same for the second processor, if the drive has one */
} zb_drive_details;
zb_result zb_drive_examine(zb_drive *drive, zb_drive_details *details);

uint32_t zb_crc32_join(uint32_t first, uint32_t second, size_t second_length);
#endif
