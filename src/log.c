/* ZoomBlaster: the diary. SPDX-License-Identifier: GPL-2.0-or-later */
#include "log.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The diary keeps its beginning and its most recent part. A whole disk makes
 * thousands of lines, and the interesting ones are at the two ends. */
enum { LINE_SIZE = 160, FIRST_LINES = 200, RECENT_LINES = 4000 };

static char (*lines)[LINE_SIZE];
static unsigned long line_count;
static bool to_screen;
static uint64_t (*clock_now)(void *);
static void *clock_context;

void zb_log_start(bool also_to_screen)
{
    to_screen = also_to_screen;
    line_count = 0;
    if (!lines) lines = calloc(FIRST_LINES + RECENT_LINES, LINE_SIZE);
}

void zb_log_set_clock(uint64_t (*now_ms)(void *), void *context) { clock_now = now_ms; clock_context = context; }

static char *slot(unsigned long number)
{
    return lines[number < FIRST_LINES ? number : FIRST_LINES + (number - FIRST_LINES) % RECENT_LINES];
}

void zb_log(const char *format, ...)
{
    char *line;
    int used;
    va_list arguments;
    uint64_t now = clock_now ? clock_now(clock_context) : 0;
    if (!lines) return;
    line = slot(line_count++);
    used = snprintf(line, LINE_SIZE, "%7lu.%03lu  ", (unsigned long)(now / 1000), (unsigned long)(now % 1000));
    va_start(arguments, format);
    vsnprintf(line + used, LINE_SIZE - (size_t)used, format, arguments);
    va_end(arguments);
    if (to_screen) fprintf(stderr, "%s\n", line);
}

void zb_log_bytes(const char *what, const uint8_t *data, int length)
{
    char text[100] = "", readable[25] = "";
    int used = 0, shown = length < 24 ? length : 24;
    for (int i = 0; i < shown; i++) {
        used += snprintf(text + used, sizeof text - (size_t)used, "%02x ", data[i]);
        readable[i] = (char)(data[i] >= 32 && data[i] < 127 ? data[i] : '.');
    }
    zb_log("%s %d: %s%s|%s|", what, length, text, shown < length ? "... " : "", readable);
}

bool zb_log_save(const char *filename)
{
    FILE *file = fopen(filename, "w");
    unsigned long from = 0;
    bool good;
    if (!file) return false;
    for (unsigned long i = 0; lines && i < line_count; i++) {
        if (i == FIRST_LINES && line_count > FIRST_LINES + RECENT_LINES) {
            from = line_count - RECENT_LINES;
            fprintf(file, "... %lu uneventful lines left out ...\n", from - i);
            i = from;
        }
        fprintf(file, "%s\n", slot(i));
    }
    good = !ferror(file);
    return fclose(file) == 0 && good;
}

void zb_log_end(void) { free(lines); lines = NULL; clock_now = NULL; }
