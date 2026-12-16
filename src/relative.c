/* ZoomBlaster: REL files.
 *
 * The DOS of the drives is very slow at making REL files: a 1541 needs about 5
 * minutes for 50 KB. So ZoomBlaster has the DOS write two ordinary files, which
 * is fast: the records, and a small one of as many blocks as the index needs.
 * That way the DOS still decides which blocks to use and keeps the map of free
 * blocks. Then ZoomBlaster writes the index into the blocks of the small file,
 * and changes the directory, so that both become one REL file. The result is
 * the same as what the DOS would have made, as described in Commodore's source.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "relative.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 254, SECTORS_PER_INDEX = 120, INDEXES_PER_GROUP = 6, SUPER_INDEX = 254, MAX_GROUPS = 126 };

int zb_has_super_index(zb_drive *drive)
{
    int byte;
    if (drive->family == ZB_FAMILY_1581) return 1;
    if (!strstr(drive->greeting, "V2.7")) return 0;
    /* DOS 2.7 has a switch for it: 0 is on. It is on in an 8250 and SFD-1001,
     * and off in an 8050, unless somebody changed it. */
    byte = zb_drive_read_memory_byte(drive, 0x43a4);
    return byte < 0 ? byte : !byte;
}

int zb_index_blocks(size_t size, bool super_index)
{ return (zb_blocks_needed(size) + SECTORS_PER_INDEX - 1) / SECTORS_PER_INDEX + super_index; }

/* The DOS always fills the last block with empty records, as many as fit. */
size_t zb_relative_size(size_t size, int record_length)
{
    size_t room = (size_t)zb_blocks_needed(size) * BLOCK;
    return room - room % (size_t)record_length;
}

void zb_add_empty_records(uint8_t *data, size_t from, size_t to, int record_length)
{ for (; from < to; from++) data[from] = from % (size_t)record_length ? 0 : 255; }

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
    for (int group = 0; group < (super ? MAX_GROUPS : 1); group++) {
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

zb_result zb_check_index(zb_disk_transfer *t, const zb_directory_entry *entry, bool whole, char *problem, size_t problem_size)
{
    index_list list = { calloc((size_t)zb_format_blocks(t->format) + 1, 2), 0 };
    int track = entry->track, sector = entry->sector;
    zb_result result = list.places ? ZB_OK : ZB_OUT_OF_MEMORY;
    problem[0] = 0;
    if (result == ZB_OK) result = read_index(t, entry, &list, problem, problem_size);
    if (result == ZB_OK && !problem[0] && (!list.count || list.places[0][0] != track || list.places[0][1] != sector))
        snprintf(problem, problem_size, "its index does not fit the file");
    for (int i = 0; whole && result == ZB_OK && !problem[0] && (i < list.count || track); i++) {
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

/* ---- making one ---- */
/* Follows an ordinary file and collects its blocks. */
static zb_result collect(zb_disk_transfer *t, const zb_directory_entry *entry, index_list *list, char *problem, size_t problem_size)
{
    int track = entry->track, sector = entry->sector, room = zb_format_blocks(t->format);
    list->count = 0;
    while (track && list->count < room) {
        const uint8_t *data;
        zb_result result = load(t, track, sector, &data, problem, problem_size);
        if (result != ZB_OK || !data) return result;
        list->places[list->count][0] = (uint8_t)track; list->places[list->count++][1] = (uint8_t)sector;
        track = data[0]; sector = data[1];
    }
    return ZB_OK;
}

/* Fills in the index, in the memory copy of the sectors. */
static void build_index(zb_disk_transfer *t, const index_list *records, const index_list *index, bool super, int record_length)
{
    const uint8_t (*places)[2] = (const uint8_t (*)[2])index->places + super;
    int count = index->count - super;
    #define SECTOR(place) (t->data + 256 * (size_t)zb_format_block(t->format, (place)[0], (place)[1]))
    for (int i = 0; i < index->count; i++) memset(SECTOR(index->places[i]), 0, 256);
    if (super) {
        uint8_t *data = SECTOR(index->places[0]);
        data[0] = places[0][0]; data[1] = places[0][1]; data[2] = SUPER_INDEX;
        for (int group = 0; group * INDEXES_PER_GROUP < count; group++) memcpy(data + 3 + 2 * group, places[group * INDEXES_PER_GROUP], 2);
    }
    for (int i = 0; i < count; i++) {
        uint8_t *data = SECTOR(places[i]);
        int first = i * SECTORS_PER_INDEX, here = records->count - first < SECTORS_PER_INDEX ? records->count - first : SECTORS_PER_INDEX;
        int group = i - i % INDEXES_PER_GROUP;
        if (i + 1 < count) memcpy(data, places[i + 1], 2);
        else data[1] = (uint8_t)(15 + 2 * here);                /* the last byte in use */
        data[2] = (uint8_t)(i % INDEXES_PER_GROUP); data[3] = (uint8_t)record_length;
        for (int k = 0; k < INDEXES_PER_GROUP && group + k < count; k++) memcpy(data + 4 + 2 * k, places[group + k], 2);
        for (int k = 0; k < here; k++) memcpy(data + 16 + 2 * k, records->places[first + k], 2);
    }
    #undef SECTOR
}

zb_result zb_join_relative(zb_disk_transfer *t, const zb_new_file *file, const char *index_name, bool super, bool *differs)
{
    zb_directory *directory = malloc(sizeof *directory);
    size_t room = (size_t)zb_format_blocks(t->format) + 1, size = 0;
    index_list records = { calloc(room, 2), 0 }, index = { calloc(room, 2), 0 };
    const zb_directory_entry *main_entry = NULL, *index_entry = NULL;
    char problem[160] = "";
    uint8_t *data = NULL;
    bool ready = directory && records.places && index.places, fast = t->allow_fast;
    zb_result result = ready ? zb_start_sectors(t) : ZB_OUT_OF_MEMORY;
    *differs = false;
    if (result == ZB_OK) result = zb_read_directory(t, directory);
    if (result == ZB_OK) {
        main_entry = zb_find_entry(directory, (const uint8_t *)file->name, (int)strlen(file->name));
        index_entry = zb_find_entry(directory, (const uint8_t *)index_name, (int)strlen(index_name));
        if (!main_entry || !index_entry || !main_entry->closed || !index_entry->closed) snprintf(problem, sizeof problem, "the directory is not as it should be");
        else result = zb_read_file(t, main_entry, &data, &size, problem, sizeof problem, NULL, NULL);
    }
    /* Everything has been read now, so this is the moment to compare it. */
    if (result == ZB_OK && !problem[0] && (size != file->size - (file->size % BLOCK == 0) || memcmp(data, file->data, size))) snprintf(problem, sizeof problem, "the records are not right on the disk");
    if (result == ZB_OK && !problem[0]) result = collect(t, main_entry, &records, problem, sizeof problem);
    if (result == ZB_OK && !problem[0]) result = collect(t, index_entry, &index, problem, sizeof problem);
    if (result == ZB_OK && !problem[0] && index.count != zb_index_blocks(file->size, super)) snprintf(problem, sizeof problem, "the index has %d blocks", index.count);
    if (ready) result = zb_end_sectors(t, result);
    free(data);
    if (result == ZB_OK && problem[0]) { zb_log("\"%s\": %s", file->name, problem); *differs = true; }
    else if (result == ZB_OK) {
        uint8_t *line = t->data + 256 * (size_t)zb_format_block(t->format, main_entry->at_track, main_entry->at_sector) + main_entry->at_byte;
        uint8_t *index_line = t->data + 256 * (size_t)zb_format_block(t->format, index_entry->at_track, index_entry->at_sector) + index_entry->at_byte;
        int blocks = records.count + index.count;
        build_index(t, &records, &index, super, file->record_length);
        if (file->size % BLOCK == 0) {                          /* its last byte is still missing */
            const uint8_t *last = records.places[records.count - 1];
            uint8_t *sector = t->data + 256 * (size_t)zb_format_block(t->format, last[0], last[1]);
            sector[1] = 255; sector[255] = file->data[file->size - 1];
            memcpy(index.places[index.count++], last, 2);
        }
        result = zb_write_sectors(t, (const uint8_t (*)[2])index.places, index.count, NULL, NULL);
        /* Only now that the index is there, the directory may point to it. */
        line[2] = 0x80 | ZB_TYPE_REL; memcpy(line + 21, index.places[0], 2); line[23] = (uint8_t)file->record_length;
        line[30] = (uint8_t)blocks; line[31] = (uint8_t)(blocks >> 8);
        index_line[2] = 0;
        t->allow_fast = false;
        if (result == ZB_OK) result = zb_write_one_sector(t, main_entry->at_track, main_entry->at_sector);
        if (result == ZB_OK && (main_entry->at_track != index_entry->at_track || main_entry->at_sector != index_entry->at_sector))
            result = zb_write_one_sector(t, index_entry->at_track, index_entry->at_sector);
        t->allow_fast = fast;
    }
    free(records.places); free(index.places); free(directory);
    return result;
}
