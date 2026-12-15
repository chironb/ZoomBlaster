/* ZoomBlaster: reading a whole disk, and carrying on when the drive jams.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DISK_READER_H
#define ZB_DISK_READER_H
#include "disk_format.h"

typedef struct zb_disk_reader zb_disk_reader;
struct zb_disk_reader {
    /* filled in by the caller */
    zb_drive *drive;
    const zb_disk_format *format;
    bool allow_fast;
    int retries;                         /* extra tries for each bad sector */
    uint8_t *data;                       /* 256 bytes per block */
    uint8_t *codes;                      /* one error map value per block */
    void (*on_sector)(zb_disk_reader *reader, int track, int sector, int code);
    void (*on_notice)(zb_disk_reader *reader, const char *text);

    /* results */
    bool used_fast;
    int jams;                            /* times it got stuck and carried on */
    /* private */
    int jams_in_a_row;
    bool fast_running, channel_open;
    int gap_ms;                          /* IEEE-488 drives: time between two sectors to aim for */
};

/* ZB_OK means the whole disk was visited; check `codes` for bad sectors. Bad
 * sectors are always filled with zeros, never with another sector's data. */
zb_result zb_read_disk(zb_disk_reader *reader);
#endif
