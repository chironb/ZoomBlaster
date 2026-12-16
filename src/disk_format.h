/* ZoomBlaster: the shapes of Commodore disks and their image files.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DISK_FORMAT_H
#define ZB_DISK_FORMAT_H
#include "drive.h"

typedef struct zb_zone { int last_track, sectors; } zb_zone;

typedef struct zb_disk_format {
    const char *extension;         /* "d64" */
    const char *description;
    int tracks, tracks_per_side;
    zb_zone zones[4];              /* for one side */
} zb_disk_format;

/* One byte per sector, as stored at the end of D64 files with an error map. */
enum { ZB_SECTOR_UNREAD = 0, ZB_SECTOR_OK = 1, ZB_SECTOR_NOT_READY = 15 };

const zb_disk_format *zb_format_from_filename(const char *filename);
bool zb_format_fits_drive(const zb_disk_format *format, zb_drive_family family);
/* Where the disk keeps its name (16 bytes) and, at *id_offset, its ID. */
int zb_format_title_offset(const zb_disk_format *format, int *id_offset);
const zb_disk_format *zb_format_usual_for(zb_drive_family family);
int zb_format_sectors(const zb_disk_format *format, int track);
int zb_format_block(const zb_disk_format *format, int track, int sector);
int zb_format_blocks(const zb_disk_format *format);
int zb_error_code_from_dos(int dos_error);
int zb_dos_error_from_code(int error_code);
const char *zb_dos_error_meaning(int dos_error);
#endif
