/* ZoomBlaster: reading or writing a whole disk, and carrying on when the drive
 * jams.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DISK_TRANSFER_H
#define ZB_DISK_TRANSFER_H
#include "disk_format.h"

typedef enum zb_transfer_job { ZB_JOB_READ, ZB_JOB_WRITE, ZB_JOB_COMPARE } zb_transfer_job;

typedef struct zb_disk_transfer zb_disk_transfer;
struct zb_disk_transfer {
    /* filled in by the caller */
    zb_drive *drive;
    const zb_disk_format *format;
    bool allow_fast;
    bool skip_compare;                   /* writing: do not read the disk back */
    int retries;                         /* extra tries for each bad sector */
    uint8_t *data;                       /* 256 bytes per block */
    uint8_t *codes;                      /* one error map value per block */
    void (*on_job)(zb_disk_transfer *transfer, zb_transfer_job job, bool again);
    void (*on_sector)(zb_disk_transfer *transfer, int track, int sector, int code);
    void (*on_notice)(zb_disk_transfer *transfer, const char *text);

    /* results */
    bool used_fast, write_protected;
    int jams;                            /* times it got stuck and carried on */
    int rewritten;                       /* sectors that only came out right after another try */
    /* private */
    zb_transfer_job job;
    int jams_in_a_row;
    bool fast_running, channel_open;
    bool tracks_streamed, tracks_failed;   /* single sectors by whole tracks (the MSD on IEEE-488) */
    bool fast_now;                       /* single sectors: what is being used */
    int gap_ms;                          /* IEEE-488 drives: time between two sectors to aim for */
    int fast_gap_ms;                     /* the same for fast transfer; 0: one turn later */
    int gaps_tried, best_gap_ms, best_average_ms;
};

/* ZB_OK means the whole disk was visited; check `codes` for bad sectors. Bad
 * sectors are always filled with zeros, never with another sector's data. */
zb_result zb_read_disk(zb_disk_transfer *transfer);

/* Writes `data` to a formatted disk, reads it all back and compares. What does
 * not match is written again. ZB_OK means the whole disk was visited; check
 * `codes` for sectors that still do not match. */
zb_result zb_write_disk(zb_disk_transfer *transfer);

/* Reading single sectors, with the same patience. Start, ask for sectors, end.
 * A sector is read only once; after ZB_OK its code tells if it is good, and it
 * is in `data`. If starting or asking fails, the rest must not be used except
 * zb_end_sectors, which always has to be called. */
/* If the fast programs for the 1571 fit this drive. Tells the user once if not. */
bool zb_has_fast_1571(zb_disk_transfer *t);
/* Whether single sectors come by whole tracks, with ZoomBlaster's own programs
 * (the MSD on IEEE-488); zb_write_sectors then writes them that way too. */
bool zb_streams_single_sectors(zb_disk_transfer *transfer);
zb_result zb_start_sectors(zb_disk_transfer *transfer);
zb_result zb_need_sector(zb_disk_transfer *transfer, int track, int sector);
zb_result zb_end_sectors(zb_disk_transfer *transfer, zb_result result);
/* Writes sectors from `data`, in the given order, without reading them back. */
zb_result zb_write_sectors(zb_disk_transfer *transfer, const uint8_t (*places)[2], int count, void (*on_written)(void *context, int written), void *context);
/* Writes one sector from `data`, and reads it back. Not between start and end. */
zb_result zb_write_one_sector(zb_disk_transfer *transfer, int track, int sector);
#endif
