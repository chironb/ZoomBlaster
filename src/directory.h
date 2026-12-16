/* ZoomBlaster: the files on a Commodore disk.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DIRECTORY_H
#define ZB_DIRECTORY_H
#include "disk_transfer.h"

enum { ZB_TYPE_DEL = 0, ZB_TYPE_SEQ, ZB_TYPE_PRG, ZB_TYPE_USR, ZB_TYPE_REL, ZB_TYPE_CBM };
enum { ZB_NAME_LENGTH = 16, ZB_MAX_FILES = 304 };     /* a 1581 has room for 296 */

typedef struct zb_directory_entry {
    uint8_t name[ZB_NAME_LENGTH];       /* Commodore characters, without the padding */
    int name_length;
    char text[ZB_NAME_LENGTH + 1];      /* the same for people */
    int type;
    bool closed, locked, is_geos;
    int track, sector, blocks, record_length;
    int index_track, index_sector;       /* REL files only */
    int at_track, at_sector, at_byte;   /* where the entry itself is */
} zb_directory_entry;

typedef struct zb_directory { int count; bool damaged; zb_directory_entry entries[ZB_MAX_FILES]; } zb_directory;

const char *zb_type_name(int type);     /* "PRG" */
/* Reads the directory, between zb_start_sectors and zb_end_sectors. If some of
 * it cannot be read, `damaged` is set and the rest is missing. */
zb_result zb_read_directory(zb_disk_transfer *transfer, zb_directory *directory);
zb_directory_entry *zb_find_entry(zb_directory *directory, const uint8_t *name, int length);
/* "*" stands for anything, "?" for one character; capitals do not matter. */
bool zb_name_matches(const char *pattern, const char *name);

/* Follows a file from sector to sector. *data must be freed, also after an
 * error; *size is what was read before one. A file that cannot be read to its
 * end gives ZB_OK, with the reason in `problem`. */
typedef void (*zb_block_counter)(void *context, int blocks);
zb_result zb_read_file(zb_disk_transfer *transfer, const zb_directory_entry *entry, uint8_t **data, size_t *size,
                       char *problem, size_t problem_size, zb_block_counter on_block, void *context);
#endif
