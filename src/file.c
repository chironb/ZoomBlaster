/* ZoomBlaster "zbfile": single files to and from a Commodore disk.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "common.h"
#include "directory.h"
#include "disk_formatter.h"
#include "file_writer.h"
#include "log.h"
#include "relative.h"
#include "system.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct options {
    common_options common;
    char **names;
    int name_count, retries;
    const char *folder, *new_name;
    int type;                            /* -1: from the file name */
    int record_length;
    bool standard_speed, no_compare;
} options;

static const char help[] =
"ZoomBlaster zbfile " ZOOMBLASTER_VERSION " - single files to and from Commodore disks,\n"
"with a ZoomFloppy\n"
"\n"
"  zbfile list                           Show what is on the disk\n"
"  zbfile read \"MY GAME\"                 Copy a file from the disk to this folder\n"
"  zbfile read \"*\"                       Copy all files from the disk\n"
"  zbfile write mygame.prg               Copy a file to the disk and check it\n"
"  zbfile delete \"MY GAME\"               Delete a file from the disk. Asks first\n"
"  zbfile rename \"OLD NAME\" \"NEW NAME\"   Give a file on the disk another name\n"
"  zbfile detect                         Show the drives that are connected\n"
"  zbfile reset                          Free a stuck ZoomFloppy and reset the drives\n"
"\n"
"You can give several names. In a name, * stands for anything and ? for one\n"
"character. Capital letters do not matter. Put names in quotes.\n"
"\n"
"Options:\n"
"  --device N       Device number of the drive, usually 8 to 11. You can leave it\n"
"                   out if only one drive is connected\n"
"  --drive N        Dual drives only: 0 (the default) or 1\n"
"  --log FILE       Save a log of everything that was sent and received\n"
"  --verbose        Show that log on the screen while working\n"
"  --adapter N      With several ZoomFloppies: 0 (the default), 1, ...\n"
"\n"
"Options for read and write:\n"
"  --force          Replace files that already exist\n"
"  --speed S        auto (the default: fast when possible) or standard\n"
"  --retries N      read: extra tries for bad sectors, 0 to 20 (default 2)\n"
"\n"
"Options for read:\n"
"  --to FOLDER      Put the files into this folder\n"
"\n"
"Options for write:\n"
"  --name NAME      Name on the disk, up to 16 characters. One file only\n"
"  --type T         prg, seq, usr or rel. Normally the end of the file name tells:\n"
"                   .prg, .seq, .usr or .rel\n"
"  --record-length N  For .rel files, which do not say how long their records are.\n"
"                   Files ending in .R00 do, so use those if you can\n"
"  --no-compare     Faster, but does not read the file back to check it\n"
"\n"
"REL files are saved as .R00 files, which also hold the exact name and the record\n"
"length. VICE knows them too. Files ending in .P00, .S00 or .U00 can be written\n"
"as well.\n"
"\n"
"Options for delete:\n"
"  --force          Do not ask before deleting\n"
"\n"
"Options for reset:\n"
"  --end-stuck      First close hung OpenCBM and nibtools programs\n"
"\n"
"Press Ctrl+C at any time to stop cleanly.\n"
"Exit codes: 0 perfect, 1 some files are missing or wrong, 2 wrong command line,\n"
"            3 failed, 4 cancelled\n";

static bool same_text(const char *a, const char *b)
{
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
    return !*a && !*b;
}

static int type_from(const char *text)
{ return same_text(text, "prg") ? ZB_TYPE_PRG : same_text(text, "seq") ? ZB_TYPE_SEQ : same_text(text, "usr") ? ZB_TYPE_USR : same_text(text, "rel") ? ZB_TYPE_REL : -1; }

/* Returns -1 to carry on, or an exit code. */
static int parse(int count, char **words, options *o)
{
    for (int i = 1; i < count; i++) {
        const char *word = words[i], *value = i + 1 < count ? words[i + 1] : NULL;
        int used = zb_parse_common_option(&o->common, word, value);
        if (used < 0) return EXIT_USAGE;
        if (used) { i += used - 1; continue; }
        if (!strcmp(word, "--help") || !strcmp(word, "-h") || !strcmp(word, "/?")) { fputs(help, stdout); return EXIT_PERFECT; }
        if (!strcmp(word, "--version")) { puts("ZoomBlaster " ZOOMBLASTER_VERSION); return EXIT_PERFECT; }
        if (!strcmp(word, "--no-compare")) { o->no_compare = true; continue; }
        if (word[0] == '-' && word[1]) {
            bool good = value != NULL, known = true;
            if (!strcmp(word, "--to")) o->folder = value;
            else if (!strcmp(word, "--name")) o->new_name = value;
            else if (!strcmp(word, "--retries")) good = good && zb_parse_number(value, 0, 20, &o->retries);
            else if (!strcmp(word, "--record-length")) good = good && zb_parse_number(value, 1, 254, &o->record_length);
            else if (!strcmp(word, "--type")) good = good && (o->type = type_from(value)) >= 0;
            else if (!strcmp(word, "--speed")) { good = good && (!strcmp(value, "auto") || !strcmp(value, "standard")); o->standard_speed = good && value[0] == 's'; }
            else known = false;
            if (!known) return zb_usage_error(&o->common, "Unknown option", word);
            if (!good) return zb_usage_error(&o->common, "Missing or wrong value after", word);
            i++;
            continue;
        }
        if (!o->common.verb) o->common.verb = word;
        else o->names[o->name_count++] = words[i];
    }
    if (!o->common.verb) { fputs(help, stdout); return EXIT_USAGE; }
    return -1;
}

static const char *plural(int count) { return count == 1 ? "" : "s"; }

/* ---- progress on one line ---- */
typedef struct progress { char label[160]; int blocks, shown; bool live; } progress;

static void show_blocks(void *context, int blocks)
{
    progress *p = context;
    p->shown = blocks;
    if (p->live && (blocks % 4 == 0 || blocks == p->blocks)) { printf("\r%s %d of %d blocks ", p->label, blocks, p->blocks); fflush(stdout); }
}

static void show_result(const progress *p, const char *result)
{
    if (p->live) printf("\r%s %s                    \n", p->label, result);
    else printf("%s %s\n", p->label, result);
    fflush(stdout);
}

static void show_notice(zb_disk_transfer *transfer, const char *text) { (void)transfer; printf("%s  %s\n", zb_system_is_screen() ? "\n" : "", text); fflush(stdout); }

/* ---- the drive ---- */
/* Everything the programs here need to look at a disk sector by sector. */
typedef struct session { zb_drive drive; zb_disk_transfer transfer; zb_directory directory; uint64_t started; } session;

static uint64_t now(const session *s) { return s->drive.adapter->transport->now_ms(s->drive.adapter->transport); }

static void session_close(session *s) { if (s) { free(s->transfer.data); free(s->transfer.codes); free(s); } }

/* Connects. Returns NULL with an exit code if that does not work. */
static session *session_open(zb_adapter *adapter, const options *o, int *exit_code)
{
    session *s = calloc(1, sizeof *s);
    size_t blocks;
    *exit_code = EXIT_FAILED;
    if (!s) { fputs("Out of memory.\n", stderr); return NULL; }
    *exit_code = zb_connect(adapter, &o->common, &s->drive);
    if (*exit_code >= 0) { free(s); return NULL; }
    *exit_code = EXIT_FAILED;
    printf("Device %d: %s\n", s->drive.device, s->drive.model);
    fflush(stdout);
    s->started = now(s);
    s->transfer.drive = &s->drive;
    s->transfer.format = zb_format_usual_for(s->drive.family);
    if (s->drive.family == ZB_FAMILY_157X && s->drive.sides == 2) s->transfer.format = zb_format_from_filename("1571.d71");
    s->transfer.allow_fast = !o->standard_speed; s->transfer.retries = o->retries; s->transfer.on_notice = show_notice;
    blocks = (size_t)zb_format_blocks(s->transfer.format);
    s->transfer.data = malloc(blocks * 256); s->transfer.codes = malloc(blocks);
    if (!s->transfer.data || !s->transfer.codes) { fputs("Out of memory.\n", stderr); session_close(s); return NULL; }
    return s;
}

/* Reading, writing and deleting need to know where this drive keeps things. */
static bool known_drive(const session *s)
{
    if (s->drive.family != ZB_FAMILY_UNKNOWN || s->drive.is_msd) return true;     /* the MSD has a 1541 kind of DOS */
    fputs("ZoomBlaster does not know this kind of drive, so it can only list its disks.\n", stderr);
    return false;
}

static int stopped(const session *s, zb_result result)
{ return zb_explain_stop(&s->drive, result, "Is there a formatted disk in it, with the door closed?"); }

static void report_jams(const session *s)
{ if (s->transfer.jams) printf("The drive got stuck %d time%s and was freed each time.\n", s->transfer.jams, plural(s->transfer.jams)); }

/* ---- list ---- */
typedef struct listing { zb_disk_title title; int files; } listing;

static void list_heading(const listing *l) { printf("\"%s\" (ID %s)\n\n", l->title.name, l->title.id); }

static void list_line(void *context, int blocks, const uint8_t *text, int length)
{
    listing *l = context;
    char line[64];
    while (length > 0 && *text == ' ') { text++; length--; }
    zb_disk_text(line, text, length < 60 ? length : 60);
    if (!l->files++) list_heading(l);
    printf("%5d  %s\n", blocks, line);
}

static int list_files(zb_adapter *adapter, const options *o)
{
    listing l = { 0 };
    zb_result result;
    int exit_code;
    session *s = session_open(adapter, o, &exit_code);
    if (!s) return exit_code;
    for (int attempt = 0; ; attempt++) {
        result = zb_list_disk(&s->drive, &l.title, true, list_line, &l);
        if ((result != ZB_TIMEOUT && result != ZB_STALLED && result != ZB_USB_ERROR && result != ZB_DRIVE_SILENT) || attempt == 2) break;
        puts("The drive stopped answering. Resetting it and trying again.");
        if (zb_adapter_recover(adapter, "the drive stopped answering") != ZB_OK || zb_drive_wait_until_ready(&s->drive, 15000) != ZB_OK) break;
    }
    if (result == ZB_OK) {
        if (!l.files) list_heading(&l);
        printf("%s%d file%s, %d blocks free\n", l.files ? "\n" : "", l.files, plural(l.files), l.title.blocks_free);
    }
    exit_code = result == ZB_OK ? EXIT_PERFECT : stopped(s, result);
    session_close(s);
    return exit_code;
}

/* ---- choosing files on the disk ---- */
static zb_result load_directory(session *s)
{
    zb_result result = zb_start_sectors(&s->transfer);
    if (result == ZB_OK) result = zb_read_directory(&s->transfer, &s->directory);
    if (result == ZB_OK && s->directory.damaged) puts("Part of the directory cannot be read. Some files may be missing here.");
    return result;
}

/* Marks the files that fit one of the names. Returns how many, and tells about
 * names that fit nothing. */
static int choose_files(const session *s, const options *o, bool *chosen, int *without)
{
    int count = 0;
    *without = 0;
    for (int n = 0; n < o->name_count; n++) {
        int fits = 0;
        for (int i = 0; i < s->directory.count; i++)
            if (zb_name_matches(o->names[n], s->directory.entries[i].text)) { fits++; if (!chosen[i]) { chosen[i] = true; count++; } }
        if (!fits) { fprintf(stderr, "No file on the disk is called %s\n", o->names[n]); ++*without; }
    }
    return count;
}

/* ---- read ---- */
/* A name for the PC that Windows accepts as well. *changed: it does not hold
 * the Commodore name exactly. */
static void name_for_pc(const zb_directory_entry *entry, char *name, bool *changed)
{
    static const char *const reserved[] = { "CON", "PRN", "AUX", "NUL" };
    int length = 0;
    *changed = false;
    for (int i = 0; entry->text[i]; i++) {
        uint8_t original = entry->name[i];
        char c = entry->text[i];
        if (strchr("<>:\"/\\|?*", c)) c = '_';
        if (original < 32 || original > 0x5f || c != entry->text[i]) *changed = true;
        name[length++] = c;
    }
    name[length] = 0;
    if (!length) { strcpy(name, "unnamed"); *changed = true; }
    for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; i++) if (same_text(name, reserved[i])) { strcat(name, "_"); *changed = true; }
    if (length == 4 && name[3] >= '0' && name[3] <= '9' && (!strncmp(name, "COM", 3) || !strncmp(name, "LPT", 3))) { strcat(name, "_"); *changed = true; }
}

static bool save_file(const char *filename, const uint8_t *data, size_t size)
{
    char temporary[1300];
    FILE *file;
    bool good;
    if (snprintf(temporary, sizeof temporary, "%s.tmp", filename) >= (int)sizeof temporary) return false;
    file = fopen(temporary, "wb");
    if (!file) return false;
    good = !size || fwrite(data, 1, size, file) == size;
    good = fclose(file) == 0 && good;
    good = good && zb_system_replace_file(temporary, filename);
    if (!good) remove(temporary);
    return good;
}

/* Why a file cannot be copied on its own, or NULL. */
static const char *reason_to_skip(const zb_directory_entry *e)
{
    if (e->type == ZB_TYPE_DEL) return "skipped: it is only a line in the directory";
    if (e->type > ZB_TYPE_REL) return "skipped: not a normal file. Copy the whole disk with image instead";
    if (e->is_geos) return "skipped: a GEOS file. Copy the whole disk with image instead";
    if (!e->closed) return "skipped: it was never finished (*)";
    return NULL;
}

/* The file format of the emulators PC64 and VICE: a heading with the exact name
 * and the record length, then the contents. Also used for .P00, .S00, .U00. */
enum { HEADER_SIZE = 26, HEADER_NAME = 8, HEADER_RECORD_LENGTH = 25 };
static const char header_magic[8] = "C64File";

static bool add_header(const zb_directory_entry *entry, uint8_t **data, size_t *size)
{
    uint8_t *more = realloc(*data, *size + HEADER_SIZE);
    if (!more) return false;
    memmove(more + HEADER_SIZE, more, *size);
    memset(more, 0, HEADER_SIZE);
    memcpy(more, header_magic, sizeof header_magic);
    memcpy(more + HEADER_NAME, entry->name, (size_t)entry->name_length);
    more[HEADER_RECORD_LENGTH] = (uint8_t)entry->record_length;
    *data = more; *size += HEADER_SIZE;
    return true;
}

static int read_files(zb_adapter *adapter, const options *o)
{
    bool chosen[ZB_MAX_FILES] = { false };
    char (*used)[32] = calloc(ZB_MAX_FILES, sizeof *used);      /* names given out so far */
    const char *folder = o->folder ? o->folder : "";
    const char *slash = folder[0] && !strchr("/\\:", folder[strlen(folder) - 1]) ? "/" : "";
    int exit_code, copied = 0, failed = 0, changed_names = 0, without = 0, given = 0;
    zb_result result = ZB_OK;
    unsigned long seconds;
    session *s = used ? session_open(adapter, o, &exit_code) : NULL;
    if (!s) { free(used); return used ? exit_code : EXIT_FAILED; }
    if (!known_drive(s)) { session_close(s); free(used); return EXIT_FAILED; }

    result = load_directory(s);
    if (result == ZB_OK) choose_files(s, o, chosen, &without);
    for (int i = 0; result == ZB_OK && i < s->directory.count; i++) {
        const zb_directory_entry *entry = &s->directory.entries[i];
        char name[32], path[1200], problem[160], text[300];
        const char *skip = reason_to_skip(entry);
        progress p = { .blocks = entry->blocks, .live = zb_system_is_screen() && !o->common.verbose };
        uint8_t *data;
        size_t size;
        int blocks;
        bool changed;
        if (!chosen[i]) continue;
        snprintf(p.label, sizeof p.label, "\"%s\" %s", entry->text, zb_type_name(entry->type));
        if (skip) { show_result(&p, skip); if (entry->type != ZB_TYPE_DEL) failed++; continue; }

        name_for_pc(entry, name, &changed);
        for (int again = 2, k = 0; k < given; k++)               /* two names may look the same here */
            if (same_text(used[k], name)) { char *end = strchr(name, '~'); if (end) *end = 0; snprintf(name + strlen(name), 5, "~%d", again++); changed = true; k = -1; }
        strcpy(used[given++], name);
        for (char *c = strcpy(text, entry->type == ZB_TYPE_REL ? "R00" : zb_type_name(entry->type)); *c; c++) if (entry->type != ZB_TYPE_REL) *c = (char)tolower((unsigned char)*c);
        if (snprintf(path, sizeof path, "%s%s%s.%s", folder, slash, name, text) >= (int)sizeof path) path[0] = 0;
        if (!o->common.force && zb_file_exists(path)) {
            snprintf(text, sizeof text, "skipped: %.200s already exists. Add --force to replace it", path);
            show_result(&p, text); failed++; continue;
        }

        result = zb_read_file(&s->transfer, entry, &data, &size, problem, sizeof problem, show_blocks, &p);
        blocks = zb_blocks_needed(size);
        if (result == ZB_OK && entry->type == ZB_TYPE_REL && !add_header(entry, &data, &size)) result = ZB_OUT_OF_MEMORY;
        if (result == ZB_OK && !problem[0]) {
            if (save_file(path, data, size)) {
                snprintf(text, sizeof text, "-> %.200s, %d block%s", path, entry->type == ZB_TYPE_REL ? entry->blocks : blocks, plural(blocks));
                if (entry->type == ZB_TYPE_REL) snprintf(text + strlen(text), sizeof text - strlen(text), ", records of %d bytes", entry->record_length);
                show_result(&p, text); copied++; changed_names += changed;
            } else { snprintf(text, sizeof text, "could not be saved as %.200s", path); show_result(&p, text); failed++; }
        } else if (result == ZB_OK) {
            failed++;
            snprintf(text, sizeof text, "FAILED: %s", problem);
            show_result(&p, text);
            if (size) {
                strcat(path, ".partial");
                if (save_file(path, data, size)) printf("  The first %d blocks are in %s\n", blocks, path);
            }
        } else if (p.live) putchar('\n');
        free(data);
    }
    result = zb_end_sectors(&s->transfer, result);
    seconds = (unsigned long)((now(s) - s->started) / 1000);
    if (result == ZB_OK) {
        printf("\n%d file%s copied (%lu:%02lu)\n", copied, plural(copied), seconds / 60, seconds % 60);
        if (failed) printf("%d file%s NOT copied; see above.\n", failed, plural(failed));
        if (changed_names) printf("%d name%s could not be kept exactly, because of shifted letters or special characters.\n", changed_names, plural(changed_names));
        report_jams(s);
        exit_code = failed || without || s->directory.damaged ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    } else {
        exit_code = stopped(s, result);
        if (copied) printf("%d file%s copied before that.\n", copied, plural(copied));
    }
    session_close(s); free(used);
    return exit_code;
}

/* ---- write ---- */
typedef struct outgoing {
    char *path, name[ZB_NAME_LENGTH + 1], text[ZB_NAME_LENGTH + 1];   /* text: the name, to show */
    int type, blocks, record_length;
    uint8_t *data;
    size_t size;
    const char *state;                   /* NULL until it is clear what happened */
    bool good;
} outgoing;

/* Reads the whole file into memory. */
static bool load_outgoing(outgoing *f)
{
    FILE *file;
    long size;
    if (zb_system_is_folder(f->path)) { fprintf(stderr, "%s is a folder.\n", f->path); return false; }
    file = fopen(f->path, "rb");
    if (!file) { fprintf(stderr, "There is no file called %s\n", f->path); return false; }
    size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    if (size > 4166 * 254L) { fprintf(stderr, "%s is too big for any Commodore disk.\n", f->path); fclose(file); return false; }
    f->size = size < 0 ? 0 : (size_t)size;
    f->data = malloc(f->size + 600);                 /* and room to fill up the last record and block */
    if (size < 0 || !f->data || fseek(file, 0, SEEK_SET) || fread(f->data, 1, f->size, file) != f->size) { fprintf(stderr, "Cannot read %s\n", f->path); fclose(file); return false; }
    fclose(file);
    return true;
}

/* .P00, .S01, .U00, .R00 ...: returns the type, or -1 for another ending. */
static int type_from_header_file(const char *ending)
{
    static const char letters[] = "SPUR";
    const char *letter = ending[0] ? strchr(letters, toupper((unsigned char)ending[0])) : NULL;
    return letter && isdigit((unsigned char)ending[1]) && isdigit((unsigned char)ending[2]) && !ending[3] ? ZB_TYPE_SEQ + (int)(letter - letters) : -1;
}

/* Loads one file and works out its name and type on the disk. */
static bool prepare_outgoing(const options *o, outgoing *f)
{
    char name[300];
    const char *base = f->path, *problem;
    char *dot;
    bool named = false;
    if (!load_outgoing(f)) return false;
    for (const char *c = f->path; *c; c++) if (strchr("/\\:", *c)) base = c + 1;
    snprintf(name, sizeof name, "%s", base);
    dot = strrchr(name, '.');
    f->type = dot ? type_from(dot + 1) : ZB_TYPE_PRG;
    if (dot && f->type < 0 && (f->type = type_from_header_file(dot + 1)) >= 0) {
        const uint8_t *inside = f->data + HEADER_NAME;
        int length = 0;
        if (f->size < HEADER_SIZE || memcmp(f->data, header_magic, sizeof header_magic)) { fprintf(stderr, "%s is not a real %s file: its heading is missing.\n", f->path, dot); return false; }
        while (length < ZB_NAME_LENGTH && inside[length] && inside[length] != 0xa0) length++;
        if (zb_is_plain_name(inside, length)) { memcpy(f->name, inside, (size_t)length); f->name[length] = 0; named = true; }
        f->record_length = f->type == ZB_TYPE_REL ? f->data[HEADER_RECORD_LENGTH] : 0;
        f->size -= HEADER_SIZE;
        memmove(f->data, f->data + HEADER_SIZE, f->size);
    }
    if (dot && f->type >= 0) *dot = 0;
    if (o->type >= 0) f->type = o->type;
    if (f->type < 0) { fprintf(stderr, "Cannot tell what type of file %s should become. Add --type prg, --type seq or --type usr.\n", f->path); return false; }
    if (o->new_name || !named) {
        if ((problem = zb_prepare_file_name(o->new_name ? o->new_name : name, f->name)) != NULL) {
            fprintf(stderr, "The name \"%s\" %s.\nUse --name to give the file another name on the disk.\n", o->new_name ? o->new_name : name, problem);
            return false;
        }
    }
    zb_disk_text(f->text, (const uint8_t *)f->name, (int)strlen(f->name));
    f->blocks = zb_blocks_needed(f->size);
    if (f->type == ZB_TYPE_REL) {
        if (o->record_length) f->record_length = o->record_length;
        if (f->record_length < 1 || f->record_length > 254) {
            fprintf(stderr, "%s does not tell how long the records of this REL file are. Add --record-length\nwith a number from 1 to 254. The program that uses the file determines it.\n", f->path);
            return false;
        }
        {
            size_t full;
            while (f->size % (size_t)f->record_length) f->data[f->size++] = 0;
            full = zb_relative_size(f->size, f->record_length);
            zb_add_empty_records(f->data, f->size, full, f->record_length);
            f->size = full;
        }
        f->blocks = zb_blocks_needed(f->size) + zb_index_blocks(f->size, false);
    } else f->record_length = 0;
    return true;
}

static void label_outgoing(progress *p, const options *o, const outgoing *f, const char *doing)
{
    memset(p, 0, sizeof *p);
    snprintf(p->label, sizeof p->label, "%s \"%s\" %s", doing, f->text, zb_type_name(f->type));
    p->blocks = f->blocks; p->live = zb_system_is_screen() && !o->common.verbose;
}

static zb_result write_one(session *s, const options *o, outgoing *f, const char *doing)
{
    const zb_new_file file = { f->name, "DSPUL"[f->type], f->record_length, f->data, f->size };
    progress p;
    char text[120];
    zb_result result;
    label_outgoing(&p, o, f, doing);
    result = zb_write_file(&s->transfer, &file, show_blocks, &p);
    if (result == ZB_OK) snprintf(text, sizeof text, "%d block%s", f->blocks, plural(f->blocks));
    else if (result == ZB_DRIVE_ERROR) snprintf(text, sizeof text, "FAILED. The drive says: %s", s->drive.status_text);
    else snprintf(text, sizeof text, "%s", result == ZB_CANCELLED ? "cancelled, and removed from the disk" : "FAILED");
    show_result(&p, text);
    f->state = result == ZB_OK ? "written" : "FAILED";
    return result;
}

/* Reads the files back. *wrong: how many are not right. */
static zb_result compare_files(session *s, const options *o, outgoing *files, int count, int *wrong)
{
    zb_result result = load_directory(s);
    *wrong = 0;
    for (int i = 0; result == ZB_OK && i < count; i++) {
        outgoing *f = &files[i];
        const zb_directory_entry *entry = zb_find_entry(&s->directory, (const uint8_t *)f->name, (int)strlen(f->name));
        uint8_t *data = NULL;
        size_t size = 0;
        char problem[160] = "", text[200];
        progress p;
        if (f->good || !f->state || f->state[0] != 'w') continue;
        label_outgoing(&p, o, f, "Comparing");
        if (!entry || !entry->closed || entry->type != f->type) snprintf(problem, sizeof problem, "it is not in the directory as it should be");
        else if (f->type == ZB_TYPE_REL && entry->record_length != f->record_length) snprintf(problem, sizeof problem, "its records are %d bytes long", entry->record_length);
        /* The records were compared before the index was made. */
        else if (f->type == ZB_TYPE_REL) {
            result = zb_check_index(&s->transfer, entry, false, problem, sizeof problem);
            if (result == ZB_OK && !problem[0] && entry->blocks != f->blocks && entry->blocks != f->blocks + 1) snprintf(problem, sizeof problem, "it has %d blocks instead of %d", entry->blocks, f->blocks);
        } else result = zb_read_file(&s->transfer, entry, &data, &size, problem, sizeof problem, show_blocks, &p);
        if (result == ZB_OK) {
            /* An empty file gets one byte from some versions of the DOS. */
            f->good = f->type == ZB_TYPE_REL ? !problem[0] : !problem[0] && ((size == f->size && !memcmp(data ? data : f->data, f->data, size)) || (!f->size && size <= 1));
            if (!f->good) ++*wrong;
            snprintf(text, sizeof text, "%s%s", f->good ? "matches" : "DOES NOT MATCH", "");
            if (problem[0]) snprintf(text, sizeof text, "DOES NOT MATCH: %.170s", problem);
            show_result(&p, text);
        } else if (p.live) putchar('\n');
        free(data);
    }
    return zb_end_sectors(&s->transfer, result);
}

/* The MSD on IEEE-488: its DOS's listing stops now and then, a second or two
 * each time, but the BAM came with the directory track, so it says it all. */
static bool title_from_bam(session *s, zb_disk_title *title)
{
    zb_disk_transfer *t = &s->transfer;
    int block = zb_format_block(t->format, 18, 0), free_blocks = 0;
    const uint8_t *bam = t->data + 256 * (size_t)block;
    if (!zb_streams_single_sectors(t) || strcmp(t->format->extension, "d64") || t->codes[block] != ZB_SECTOR_OK || bam[0] != 18 || bam[2] != 0x41) return false;
    for (int track = 1; track <= 35; track++) if (track != 18) free_blocks += bam[4 * track];
    zb_disk_text(title->name, bam + 0x90, 16);
    zb_disk_text(title->id, bam + 0xa2, 2);
    title->blocks_free = free_blocks;
    zb_log("disk \"%s\", ID \"%s\", %d blocks free, from the BAM", title->name, title->id, title->blocks_free);
    return true;
}

/* Checks everything that can be checked before the disk is changed. Returns -1
 * to carry on, or an exit code. */
static int check_disk(session *s, const options *o, outgoing *files, int count)
{
    zb_disk_title title;
    zb_result result;
    int protected_disk = zb_drive_is_write_protected(&s->drive), needed = 0, freed = 0, clashes = 0;
    if (protected_disk == 1) return zb_explain_write_protected("Nothing was written.");
    result = protected_disk < 0 ? (zb_result)protected_disk : zb_end_sectors(&s->transfer, load_directory(s));
    if (result == ZB_OK && !title_from_bam(s, &title)) result = zb_read_disk_title(&s->drive, &title, true);
    if (result != ZB_OK) return stopped(s, result);
    if (s->directory.damaged) { fputs("Nothing was written, because this disk is damaged.\n", stderr); return EXIT_FAILED; }
    for (int i = 0; i < count; i++) {
        const zb_directory_entry *old = zb_find_entry(&s->directory, (const uint8_t *)files[i].name, (int)strlen(files[i].name));
        needed += files[i].blocks + (files[i].type == ZB_TYPE_REL);       /* some drives need one more */
        if (!old) continue;
        freed += old->blocks;
        if (!o->common.force) { fprintf(stderr, "\"%s\" is already on the disk.\n", files[i].text); clashes++; }
        else if (old->locked || !old->closed) { fprintf(stderr, "\"%s\" on the disk is %s, so it cannot be replaced.\n", files[i].text, old->locked ? "locked" : "unfinished (*)"); return EXIT_FAILED; }
    }
    if (clashes) { fputs("Nothing was written. Add --force to replace what is there.\n", stderr); return EXIT_FAILED; }
    if (title.blocks_free >= 0 && needed > title.blocks_free + freed) {
        fprintf(stderr, "That does not fit: %d blocks are needed, and %d are free on \"%s\". Nothing was written.\n", needed, title.blocks_free + freed, title.name);
        return EXIT_FAILED;
    }
    printf("Writing %d file%s to \"%s\"\n", count, plural(count), title.name);
    fflush(stdout);
    return -1;
}

/* Deletes the file that is to be replaced, if there is one. */
static zb_result make_way(session *s, const outgoing *f)
{
    int count;
    if (!zb_find_entry(&s->directory, (const uint8_t *)f->name, (int)strlen(f->name))) return ZB_OK;
    return zb_delete_file(&s->drive, (const uint8_t *)f->name, (int)strlen(f->name), &count);
}

static int write_files(zb_adapter *adapter, const options *o, outgoing *files, int count)
{
    int exit_code, wrong = 0, good = 0;
    zb_result result = ZB_OK;
    unsigned long seconds;
    session *s = session_open(adapter, o, &exit_code);
    if (!s) return exit_code;
    exit_code = known_drive(s) ? check_disk(s, o, files, count) : EXIT_FAILED;
    if (exit_code >= 0) { session_close(s); return exit_code; }

    for (int i = 0; result == ZB_OK && i < count; i++) {
        result = make_way(s, &files[i]);
        if (result == ZB_OK) result = write_one(s, o, &files[i], "Writing");
        if (result == ZB_DRIVE_ERROR && atoi(s->drive.status_text) == 26) break;
    }
    if (result == ZB_OK && !o->no_compare) {
        result = compare_files(s, o, files, count, &wrong);
        if (result == ZB_OK && wrong) {
            for (int i = 0; result == ZB_OK && i < count; i++) {
                int deleted;
                if (files[i].good) continue;
                result = zb_delete_file(&s->drive, (const uint8_t *)files[i].name, (int)strlen(files[i].name), &deleted);
                if (result == ZB_OK) result = write_one(s, o, &files[i], "Writing again:");
            }
            if (result == ZB_OK) result = compare_files(s, o, files, count, &wrong);
        }
    }
    for (int i = 0; i < count; i++) good += files[i].good || (o->no_compare && files[i].state && files[i].state[0] == 'w');
    seconds = (unsigned long)((now(s) - s->started) / 1000);
    if (result == ZB_OK) {
        if (o->no_compare) printf("\n%d file%s written, but not checked (%lu:%02lu)\n", good, plural(good), seconds / 60, seconds % 60);
        else if (!wrong) printf("\nDone: %d file%s on the disk match%s (%lu:%02lu)\n", good, plural(good), good == 1 ? "es" : "", seconds / 60, seconds % 60);
        else printf("\nFinished, but %d file%s on the disk %s not right. The disk may be worn out or damaged.\n", wrong, plural(wrong), wrong == 1 ? "is" : "are");
        report_jams(s);
        exit_code = wrong ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    } else {
        if (result == ZB_DRIVE_ERROR && atoi(s->drive.status_text) == 26) exit_code = zb_explain_write_protected("The rest was not written.");
        else exit_code = zb_explain_stop(&s->drive, result, "Is the disk still in it, with the door closed?");
        for (int i = 0; i < count; i++)
            printf("  \"%s\": %s\n", files[i].text, files[i].good ? "on the disk, and checked" : !files[i].state ? "not written" : files[i].state[0] == 'w' ? "written, but not checked" : "not written");
    }
    session_close(s);
    return exit_code;
}

static int write_command(zb_adapter *adapter, const options *o)
{
    outgoing *files = NULL;
    int count = 0, exit_code = EXIT_PERFECT;
    for (int i = 0; i < o->name_count && exit_code == EXIT_PERFECT; i++) {
        int found;
        char **paths = zb_system_find_files(o->names[i], &found);
        outgoing *more = realloc(files, (size_t)(count + found + 1) * sizeof *files);
        if (!found) { fprintf(stderr, "There is no file called %s\n", o->names[i]); exit_code = EXIT_USAGE; }
        if (!more) { exit_code = EXIT_FAILED; found = 0; } else files = more;
        for (int k = 0; k < found; k++) {
            memset(&files[count], 0, sizeof *files);
            files[count++].path = paths[k];
        }
        free(paths);
    }
    if (exit_code == EXIT_PERFECT && o->new_name && count > 1) exit_code = zb_usage_error(&o->common, "--name works with one file at a time", NULL);
    for (int i = 0; i < count && exit_code == EXIT_PERFECT; i++) {
        if (!prepare_outgoing(o, &files[i])) exit_code = EXIT_USAGE;
        for (int k = 0; k < i && exit_code == EXIT_PERFECT; k++)
            if (!strcmp(files[k].name, files[i].name)) { fprintf(stderr, "%s and %s would both be called \"%s\" on the disk.\n", files[k].path, files[i].path, files[i].text); exit_code = EXIT_USAGE; }
    }
    if (exit_code == EXIT_PERFECT) exit_code = write_files(adapter, o, files, count);
    for (int i = 0; i < count; i++) { free(files[i].path); free(files[i].data); }
    free(files);
    return exit_code;
}

/* ---- delete ---- */
static int delete_files(zb_adapter *adapter, const options *o)
{
    bool chosen[ZB_MAX_FILES] = { false };
    int exit_code, count = 0, without = 0, deleted = 0, failed = 0;
    zb_result result;
    session *s = session_open(adapter, o, &exit_code);
    if (!s) return exit_code;
    if (!known_drive(s)) { session_close(s); return EXIT_FAILED; }
    if (zb_drive_is_write_protected(&s->drive) == 1) { session_close(s); return zb_explain_write_protected("Nothing was deleted."); }
    result = zb_end_sectors(&s->transfer, load_directory(s));
    if (result != ZB_OK) { exit_code = stopped(s, result); session_close(s); return exit_code; }
    if (choose_files(s, o, chosen, &without))
        for (int i = 0; i < s->directory.count; i++) {
            const zb_directory_entry *e = &s->directory.entries[i];
            const char *reason = e->locked ? "is locked" : !e->closed ? "was never finished (*); deleting it could damage other files"
                : e->type == ZB_TYPE_CBM ? "is not a normal file" : !zb_is_plain_name(e->name, e->name_length) ? "has special characters in its name" : NULL;
            if (!chosen[i]) continue;
            if (reason) { printf("  \"%s\" %s. It stays.\n", e->text, reason); chosen[i] = false; failed++; continue; }
            printf("%5d  \"%s\" %s\n", e->blocks, e->text, zb_type_name(e->type));
            count++;
        }
    if (!count) { puts("Nothing was deleted."); session_close(s); return EXIT_BAD_SECTORS; }
    if (!o->common.force) {
        char question[80];
        snprintf(question, sizeof question, "This DELETES %s from the disk.", count == 1 ? "this file" : "these files");
        if (!zb_ask_for_yes(question)) { puts("Nothing was deleted."); session_close(s); return EXIT_CANCELLED; }
    }
    for (int i = 0; result == ZB_OK && i < s->directory.count; i++) {
        const zb_directory_entry *e = &s->directory.entries[i];
        int gone;
        if (!chosen[i]) continue;
        if (zb_cancel_requested) { result = ZB_CANCELLED; break; }
        zb_cancel_postponed = true;               /* the free space map must be finished */
        result = zb_delete_file(&s->drive, e->name, e->name_length, &gone);
        zb_cancel_postponed = false;
        if (result != ZB_OK) break;
        for (int k = i + 1; k < s->directory.count; k++)         /* all of the same name go at once */
            if (zb_find_entry(&s->directory, s->directory.entries[k].name, s->directory.entries[k].name_length) == e) chosen[k] = false;
        deleted += gone;
        if (!gone) { printf("  \"%s\" could not be deleted.\n", e->text); failed++; }
    }
    if (result == ZB_OK) exit_code = failed || without ? EXIT_BAD_SECTORS : EXIT_PERFECT;
    else if (result == ZB_DRIVE_ERROR && atoi(s->drive.status_text) == 26) exit_code = zb_explain_write_protected("The rest stays.");
    else exit_code = zb_explain_stop(&s->drive, result, "Is the disk still in it, with the door closed?");
    printf("%d file%s deleted.\n", deleted, plural(deleted));
    session_close(s);
    return exit_code;
}

/* ---- rename ---- */
static int rename_file(zb_adapter *adapter, const options *o)
{
    bool chosen[ZB_MAX_FILES] = { false };
    char name[ZB_NAME_LENGTH + 1], old_text[ZB_NAME_LENGTH + 1];
    zb_directory_entry old, *now_there;
    int exit_code, without, count, length;
    zb_result result;
    session *s = session_open(adapter, o, &exit_code);
    if (!s) return exit_code;
    exit_code = EXIT_FAILED;
    zb_prepare_file_name(o->names[1], name);                     /* checked before, in main */
    length = (int)strlen(name);
    if (!known_drive(s)) goto done;
    if (zb_drive_is_write_protected(&s->drive) == 1) { zb_explain_write_protected("Nothing was renamed."); goto done; }
    result = zb_end_sectors(&s->transfer, load_directory(s));
    if (result != ZB_OK) { exit_code = stopped(s, result); goto done; }
    { options only_old = *o; only_old.name_count = 1; count = choose_files(s, &only_old, chosen, &without); }
    if (!count) { puts("Nothing was renamed."); exit_code = EXIT_BAD_SECTORS; goto done; }
    if (count > 1) { fprintf(stderr, "%d files fit that name. Only one at a time can be renamed. Nothing was renamed.\n", count); goto done; }
    for (int i = 0; i < s->directory.count; i++) if (chosen[i]) old = s->directory.entries[i];
    strcpy(old_text, old.text);
    now_there = zb_find_entry(&s->directory, (const uint8_t *)name, length);
    if (now_there && now_there->at_sector == old.at_sector && now_there->at_track == old.at_track && now_there->at_byte == old.at_byte) { printf("It already is called \"%s\".\n", name); exit_code = EXIT_PERFECT; goto done; }
    if (now_there) { fprintf(stderr, "\"%s\" is already on the disk. Nothing was renamed.\n", name); goto done; }
    if (!zb_is_plain_name(old.name, old.name_length)) { fprintf(stderr, "\"%s\" has special characters in its name, so the drive cannot rename it.\n", old_text); goto done; }

    zb_cancel_postponed = true;                                  /* the directory must be finished */
    result = zb_rename_file(&s->drive, old.name, old.name_length, name);
    zb_cancel_postponed = false;
    if (result == ZB_DRIVE_ERROR) { fprintf(stderr, "The drive says: %s\nNothing was renamed.\n", s->drive.status_text); goto done; }
    /* Look at the disk itself: is the same file there under its new name? */
    if (result == ZB_OK) result = zb_end_sectors(&s->transfer, load_directory(s));
    if (result != ZB_OK) { exit_code = stopped(s, result); goto done; }
    now_there = zb_find_entry(&s->directory, (const uint8_t *)name, length);
    if (!now_there || now_there->track != old.track || now_there->sector != old.sector) { fputs("The drive says it worked, but the new name is not on the disk.\n", stderr); goto done; }
    printf("\"%s\" is now called \"%s\"\n", old_text, name);
    exit_code = EXIT_PERFECT;
done:
    session_close(s);
    return exit_code;
}

static int do_work(zb_adapter *adapter, const void *work_options)
{
    const options *o = work_options;
    if (!strcmp(o->common.verb, "list")) return list_files(adapter, o);
    if (!strcmp(o->common.verb, "read")) return read_files(adapter, o);
    if (!strcmp(o->common.verb, "write")) return write_command(adapter, o);
    if (!strcmp(o->common.verb, "rename")) return rename_file(adapter, o);
    return delete_files(adapter, o);
}

int main(int count, char **words)
{
    options o = { 0 };
    char log_name[64];
    const char *verb;
    int exit_code;
    bool takes_names;
    o.common.program = "zbfile"; o.retries = 2; o.type = -1;
    o.names = calloc((size_t)count + 1, sizeof *o.names);
    if (!o.names) return EXIT_FAILED;
    exit_code = parse(count, words, &o);
    if (exit_code < 0) {
        verb = o.common.verb;
        takes_names = !strcmp(verb, "read") || !strcmp(verb, "write") || !strcmp(verb, "delete") || !strcmp(verb, "rename");
        if (!takes_names && strcmp(verb, "list") && strcmp(verb, "detect") && strcmp(verb, "reset")) exit_code = zb_usage_error(&o.common, "Unknown command", verb);
        else if (!takes_names && o.name_count) exit_code = zb_usage_error(&o.common, "Not understood", o.names[0]);
        else if (takes_names && !o.name_count) exit_code = zb_usage_error(&o.common, !strcmp(verb, "write") ? "Please say which file, for example mygame.prg" : "Please say which files, for example \"MY GAME\", or \"*\" for all of them", NULL);
        else if (!strcmp(verb, "rename")) {
            char prepared[ZB_NAME_LENGTH + 1];
            const char *problem = o.name_count == 2 ? zb_prepare_file_name(o.names[1], prepared) : NULL;
            if (o.name_count != 2) exit_code = zb_usage_error(&o.common, "Please give the old name and the new name, for example \"OLD NAME\" \"NEW NAME\"", NULL);
            else if (problem) { fprintf(stderr, "The name \"%s\" %s.\n", o.names[1], problem); exit_code = EXIT_USAGE; }
        }
        else if (o.folder && strcmp(verb, "read")) exit_code = zb_usage_error(&o.common, "--to is only for read", NULL);
        else if (o.folder && (strlen(o.folder) > 1000 || !zb_system_is_folder(o.folder))) { fprintf(stderr, "There is no folder called %s\n", o.folder); exit_code = EXIT_USAGE; }
        else if (!strcmp(verb, "delete") && !o.common.force && !zb_system_can_ask())
            exit_code = zb_usage_error(&o.common, "Deleting needs your permission, and nobody is here to give it. Add --force to delete without asking", NULL);
    }
    if (exit_code < 0) {
        snprintf(log_name, sizeof log_name, "zbfile-%s.log", o.common.verb);
        exit_code = zb_run(&o.common, do_work, &o, log_name);
    }
    free(o.names);
    return exit_code;
}
