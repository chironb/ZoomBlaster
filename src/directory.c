/* ZoomBlaster: the files on a Commodore disk.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "directory.h"
#include "disk_formatter.h"
#include "log.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *zb_type_name(int type)
{
    static const char *const names[] = { "DEL", "SEQ", "PRG", "USR", "REL", "CBM" };
    return type >= 0 && type <= ZB_TYPE_CBM ? names[type] : "???";
}

static bool exists(const zb_disk_transfer *t, int track, int sector)
{ return track >= 1 && track <= t->format->tracks && sector < zb_format_sectors(t->format, track); }

static void first_directory_sector(const zb_disk_format *format, int *track, int *sector)
{
    *track = 18; *sector = 1;
    if (!strcmp(format->extension, "d81")) { *track = 40; *sector = 3; }
    else if (!strcmp(format->extension, "d80") || !strcmp(format->extension, "d82")) *track = 39;
}

static void take_entry(zb_directory_entry *e, const uint8_t *raw, int track, int sector, int at)
{
    memset(e, 0, sizeof *e);
    e->type = raw[2] & 7; e->closed = raw[2] & 0x80; e->locked = raw[2] & 0x40;
    e->track = raw[3]; e->sector = raw[4];
    while (e->name_length < ZB_NAME_LENGTH && raw[5 + e->name_length] != 0xa0) e->name_length++;
    memcpy(e->name, raw + 5, (size_t)e->name_length);
    zb_disk_text(e->text, e->name, e->name_length);
    e->record_length = e->type == ZB_TYPE_REL ? raw[23] : 0;
    if (e->type == ZB_TYPE_REL) { e->index_track = raw[21]; e->index_sector = raw[22]; }
    /* GEOS files have more parts than the one the directory points to. */
    e->is_geos = e->type != ZB_TYPE_REL && raw[21] && raw[24] && (raw[23] == 1 || e->type == ZB_TYPE_USR);
    e->blocks = raw[30] | raw[31] << 8;
    e->at_track = track; e->at_sector = sector; e->at_byte = at;
}

zb_result zb_read_directory(zb_disk_transfer *t, zb_directory *directory)
{
    int track, sector;
    directory->count = 0; directory->damaged = false;
    first_directory_sector(t->format, &track, &sector);
    /* Never more sectors than there is room for, so a directory that bites its
     * own tail ends as well. */
    for (int visited = 0; visited < ZB_MAX_FILES / 8; visited++) {
        int block = zb_format_block(t->format, track, sector);
        const uint8_t *data = t->data + 256 * (size_t)block;
        zb_result result = zb_need_sector(t, track, sector);
        if (result != ZB_OK) return result;
        if (t->codes[block] != ZB_SECTOR_OK) { zb_log("directory sector %d/%d is bad", track, sector); directory->damaged = true; return ZB_OK; }
        for (int at = 0; at < 256; at += 32)
            if (data[at + 2]) take_entry(&directory->entries[directory->count++], data + at, track, sector, at);
        track = data[0]; sector = data[1];
        if (!track) break;
        if (!exists(t, track, sector)) { zb_log("the directory goes on at %d/%d, which does not exist", track, sector); directory->damaged = true; break; }
    }
    zb_log("%d files in the directory", directory->count);
    return ZB_OK;
}

zb_directory_entry *zb_find_entry(zb_directory *directory, const uint8_t *name, int length)
{
    for (int i = 0; i < directory->count; i++)
        if (directory->entries[i].name_length == length && !memcmp(directory->entries[i].name, name, (size_t)length)) return &directory->entries[i];
    return NULL;
}

bool zb_name_matches(const char *pattern, const char *name)
{
    const char *star = NULL, *resume = NULL;
    while (*name) {
        if (*pattern == '*') { star = ++pattern; resume = name; }
        else if (*pattern == '?' || (*pattern && tolower((unsigned char)*pattern) == tolower((unsigned char)*name))) { pattern++; name++; }
        else if (star) { pattern = star; name = ++resume; }
        else return false;
    }
    while (*pattern == '*') pattern++;
    return !*pattern;
}

zb_result zb_read_file(zb_disk_transfer *t, const zb_directory_entry *entry, uint8_t **data, size_t *size,
                       char *problem, size_t problem_size, zb_block_counter on_block, void *context)
{
    int track = entry->track, sector = entry->sector, total = zb_format_blocks(t->format), blocks = 0;
    uint8_t *seen = calloc(1, (size_t)total);
    size_t room = 0;
    zb_result result = ZB_OK;
    *data = NULL; *size = 0; problem[0] = 0;
    if (!seen) return ZB_OUT_OF_MEMORY;
    while (track) {
        const uint8_t *content;
        int block, used;
        if (!exists(t, track, sector)) { snprintf(problem, problem_size, "it goes on at track %d sector %d, which does not exist", track, sector); break; }
        block = zb_format_block(t->format, track, sector);
        if (seen[block]) { snprintf(problem, problem_size, "it runs in a circle at track %d sector %d", track, sector); break; }
        seen[block] = 1;
        if ((result = zb_need_sector(t, track, sector)) != ZB_OK) break;
        if (t->codes[block] != ZB_SECTOR_OK) {
            int dos = zb_dos_error_from_code(t->codes[block]);
            snprintf(problem, problem_size, "track %d sector %d: %s (error %d)", track, sector, zb_dos_error_meaning(dos), dos);
            break;
        }
        content = t->data + 256 * (size_t)block;
        if (*size + 254 > room) {
            uint8_t *more = realloc(*data, room = room * 2 + 65024);
            if (!more) { result = ZB_OUT_OF_MEMORY; break; }
            *data = more;
        }
        /* In the last sector, the second byte tells which byte is the last one. */
        used = content[0] ? 254 : content[1] > 1 ? content[1] - 1 : 0;
        memcpy(*data + *size, content + 2, (size_t)used);
        *size += (size_t)used;
        track = content[0]; sector = content[1];
        blocks++;
        if (on_block) on_block(context, blocks);
    }
    free(seen);
    zb_log("\"%s\": %d blocks, %lu bytes%s%s", entry->text, blocks, (unsigned long)*size, problem[0] ? "; " : "", problem);
    return result;
}
