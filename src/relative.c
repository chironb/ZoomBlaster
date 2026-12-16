/* ZoomBlaster: REL files.
 *
 * The drive's own DOS makes the file, with empty records and the index. That
 * part differs between drives. Then the contents go straight into the sectors
 * of the file, the same way as when a whole disk is written. Sending them record
 * by record would be much slower, and would depend on the DOS finding the right
 * place each time, which some versions are known to get wrong.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "relative.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CHANNEL = 2, BLOCK = 254, SECTORS_PER_INDEX = 120, INDEXES_PER_GROUP = 6, SUPER_INDEX = 254, STATUS_NO_RECORD = 50 };
/* The file grows a piece at a time. During each piece the drive does not answer. */
enum { BLOCKS_PER_PIECE = 12, PATIENCE_PIECE_MS = 5 * 60 * 1000 };

bool zb_has_super_index(const zb_drive *drive) { return drive->family == ZB_FAMILY_8250 || drive->family == ZB_FAMILY_1581 || strstr(drive->greeting, "V2.7"); }

int zb_relative_blocks(size_t size, bool super_index)
{
    int blocks = zb_blocks_needed(size);
    return blocks + (blocks + SECTORS_PER_INDEX - 1) / SECTORS_PER_INDEX + super_index;
}

bool zb_only_empty_records(const uint8_t *data, size_t size, int record_length)
{
    for (size_t i = 0; i < size; i++) if (data[i] != (i % (size_t)record_length ? 0 : 255)) return false;
    return true;
}

/* ---- making it ---- */
/* Asks for a record that is not there yet and writes one byte to it. The DOS
 * then makes that record and all the ones before it. */
static zb_result grow_to(zb_drive *drive, unsigned record)
{
    const uint8_t position[5] = { 'P', 96 + CHANNEL, (uint8_t)record, (uint8_t)(record >> 8), 1 }, filler = ' ';
    zb_result result = zb_drive_command(drive, position, 5);
    int status;
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    if (status >= 20 && status != STATUS_NO_RECORD) { zb_log("record %u: %s", record, drive->status_text); return ZB_DRIVE_ERROR; }
    if (status < 20) return ZB_OK;                                  /* it is there already */
    result = zb_drive_start_sending(drive, CHANNEL);
    if (result == ZB_OK) result = zb_drive_send(drive, &filler, 1);
    if (result == ZB_OK) result = zb_drive_end_sending(drive);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, PATIENCE_PIECE_MS);
    zb_log("record %u made: %s", record, drive->status_text);
    return status < 0 ? (zb_result)status : status >= 20 ? ZB_DRIVE_ERROR : ZB_OK;
}

zb_result zb_make_relative(zb_disk_transfer *t, const zb_new_file *file, bool *made, zb_block_counter on_block, void *context)
{
    zb_drive *drive = t->drive;
    unsigned length = (unsigned)file->record_length, records = (unsigned)((file->size + length - 1) / length), done = 0;
    unsigned piece = BLOCKS_PER_PIECE * BLOCK / length;
    uint8_t name[4 + ZB_NAME_LENGTH + 8];
    char reason[sizeof drive->status_text];
    int status, size = snprintf((char *)name, sizeof name, "%d:%s,L,", drive->unit, file->name);
    zb_result result;
    *made = false;
    if (zb_cancel_requested) return ZB_CANCELLED;
    name[size++] = (uint8_t)length;
    if (length == 13) name[size++] = ',';               /* at the very end, a 13 would not count */
    result = zb_drive_open_bytes(drive, CHANNEL, name, size);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    if (status >= 20) { zb_log("open: %s", drive->status_text); return ZB_DRIVE_ERROR; }
    *made = true;
    do {
        done = records - done > piece ? done + piece : records;
        if (done) result = grow_to(drive, done);
        if (result == ZB_OK && on_block) on_block(context, zb_blocks_needed(done * length) / 2);
    } while (result == ZB_OK && done < records && !zb_cancel_requested);
    if (drive->adapter->needs_recovery || (result != ZB_OK && result != ZB_DRIVE_ERROR)) return result;
    memcpy(reason, drive->status_text, sizeof reason);
    {
        zb_result closed = zb_drive_close(drive, CHANNEL);
        if (closed != ZB_OK) return closed;
        status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
        if (status < 0) return (zb_result)status;
        zb_log("closed: %s", drive->status_text);
    }
    if (result == ZB_DRIVE_ERROR) { memcpy(drive->status_text, reason, sizeof reason); return result; }
    return status >= 20 ? ZB_DRIVE_ERROR : zb_cancel_requested ? ZB_CANCELLED : ZB_OK;
}

/* ---- the index ---- */
typedef struct index_list { uint8_t (*places)[2]; int count; } index_list;

static bool exists(const zb_disk_transfer *t, int track, int sector)
{ return track >= 1 && track <= t->format->tracks && sector < zb_format_sectors(t->format, track); }

/* Loads one sector of the index. *data is NULL if it is bad; see `problem`. */
static zb_result load(zb_disk_transfer *t, int track, int sector, const uint8_t **data, char *problem, size_t problem_size)
{
    int block;
    zb_result result;
    *data = NULL;
    if (!exists(t, track, sector)) { snprintf(problem, problem_size, "its index goes on at track %d sector %d, which does not exist", track, sector); return ZB_OK; }
    result = zb_need_sector(t, track, sector);
    if (result != ZB_OK) return result;
    block = zb_format_block(t->format, track, sector);
    if (t->codes[block] != ZB_SECTOR_OK) snprintf(problem, problem_size, "its index cannot be read at track %d sector %d", track, sector);
    else *data = t->data + 256 * (size_t)block;
    return ZB_OK;
}

/* Collects where all sectors of the file are, as told by its index. `places`
 * has room for every block of the disk. */
static zb_result read_index(zb_disk_transfer *t, const zb_directory_entry *entry, index_list *list, char *problem, size_t problem_size)
{
    const uint8_t *super = NULL, *index;
    int room = zb_format_blocks(t->format), track = entry->index_track, sector = entry->index_sector;
    zb_result result = load(t, track, sector, &index, problem, problem_size);
    list->count = 0;
    if (result != ZB_OK || !index) return result;
    if (index[2] == SUPER_INDEX) super = index;
    for (int group = 0; group < (super ? 126 : 1); group++) {
        if (super) { track = super[3 + 2 * group]; sector = super[4 + 2 * group]; }
        for (int number = 0; track && number < INDEXES_PER_GROUP; number++) {
            result = load(t, track, sector, &index, problem, problem_size);
            if (result != ZB_OK || !index) return result;
            if (index[2] != number || index[3] != entry->record_length) {
                snprintf(problem, problem_size, "its index is damaged at track %d sector %d", track, sector);
                return ZB_OK;
            }
            for (int at = 16; at < 256 && index[at] && list->count < room; at += 2) {
                list->places[list->count][0] = index[at]; list->places[list->count++][1] = index[at + 1];
            }
            /* The last one in a group may lead to the next group. */
            track = index[0]; sector = index[1];
        }
        if (super && !super[3 + 2 * group]) break;
    }
    return ZB_OK;
}

zb_result zb_check_index(zb_disk_transfer *t, const zb_directory_entry *entry, char *problem, size_t problem_size)
{
    index_list list = { calloc((size_t)zb_format_blocks(t->format) + 1, 2), 0 };
    int track = entry->track, sector = entry->sector;
    zb_result result = list.places ? ZB_OK : ZB_OUT_OF_MEMORY;
    problem[0] = 0;
    if (result == ZB_OK) result = read_index(t, entry, &list, problem, problem_size);
    for (int i = 0; result == ZB_OK && !problem[0] && (i < list.count || track); i++) {
        const uint8_t *data;
        if (i >= list.count || !track || list.places[i][0] != track || list.places[i][1] != sector) {
            snprintf(problem, problem_size, "its index does not fit the file, from block %d on", i + 1);
            break;
        }
        result = load(t, track, sector, &data, problem, problem_size);
        if (result == ZB_OK && data) { track = data[0]; sector = data[1]; }
    }
    if (result == ZB_OK) zb_log("\"%s\": index of %d blocks%s%s", entry->text, list.count, problem[0] ? ": " : " is right", problem);
    free(list.places);
    return result;
}

/* ---- filling it ---- */
typedef struct filling { zb_block_counter on_block; void *context; int blocks; } filling;

static void count_written(void *context, int written)
{
    const filling *f = context;
    if (f->on_block) f->on_block(f->context, (f->blocks + written) / 2);
}

zb_result zb_fill_relative(zb_disk_transfer *t, const zb_new_file *file, zb_block_counter on_block, void *context)
{
    zb_directory *directory = malloc(sizeof *directory);
    index_list list = { calloc((size_t)zb_format_blocks(t->format) + 1, 2), 0 };
    int blocks = zb_blocks_needed(file->size);
    filling progress = { on_block, context, blocks };
    char problem[160] = "";
    zb_result result = directory && list.places ? zb_start_sectors(t) : ZB_OUT_OF_MEMORY;
    if (result == ZB_OK) result = zb_read_directory(t, directory);
    if (result == ZB_OK) {
        const zb_directory_entry *entry = zb_find_entry(directory, (const uint8_t *)file->name, (int)strlen(file->name));
        if (!entry || entry->type != ZB_TYPE_REL || entry->record_length != file->record_length) snprintf(problem, sizeof problem, "it is not in the directory as it should be");
        else result = read_index(t, entry, &list, problem, sizeof problem);
    }
    if (result == ZB_OK && !problem[0] && list.count < blocks) snprintf(problem, sizeof problem, "it has only %d of %d blocks", list.count, blocks);
    /* The last sector may have empty records after ours, which have to stay. */
    if (result == ZB_OK && !problem[0]) result = zb_need_sector(t, list.places[blocks - 1][0], list.places[blocks - 1][1]);
    if (directory && list.places) result = zb_end_sectors(t, result);
    if (result == ZB_OK && !problem[0] && t->codes[zb_format_block(t->format, list.places[blocks - 1][0], list.places[blocks - 1][1])] != ZB_SECTOR_OK)
        snprintf(problem, sizeof problem, "its last sector cannot be read");
    if (result == ZB_OK && problem[0]) {
        zb_log("the drive made \"%s\", but %s", file->name, problem);
        snprintf(t->drive->status_text, sizeof t->drive->status_text, "%s, BUT THE FILE IS NOT RIGHT", "00, OK");
        result = ZB_DRIVE_ERROR;
    }
    for (int i = 0; result == ZB_OK && i < blocks; i++) {
        uint8_t *data = t->data + 256 * (size_t)zb_format_block(t->format, list.places[i][0], list.places[i][1]);
        size_t at = (size_t)i * BLOCK, size = file->size - at < BLOCK ? file->size - at : BLOCK;
        if (i + 1 < blocks) { data[0] = list.places[i + 1][0]; data[1] = list.places[i + 1][1]; }
        memcpy(data + 2, file->data + at, size);
    }
    if (result == ZB_OK) result = zb_write_sectors(t, (const uint8_t (*)[2])list.places, blocks, count_written, &progress);
    free(list.places); free(directory);
    return result;
}
