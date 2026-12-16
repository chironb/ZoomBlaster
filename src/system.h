/* ZoomBlaster: the few things that differ between Windows and the rest.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_SYSTEM_H
#define ZB_SYSTEM_H
#include <stdbool.h>

void zb_system_catch_cancel(void);      /* Ctrl+C, and closing the window */
void zb_system_finished(void);          /* tidied up: the window may close now */
void zb_system_stay_awake(void);        /* no sleep while this program runs, and exact pauses */
bool zb_system_is_screen(void);         /* false when output goes to a file */
bool zb_system_can_ask(void);           /* someone is there to answer a question */
/* Puts a finished file in place, replacing an older one of that name. */
bool zb_system_replace_file(const char *from, const char *to);

bool zb_system_is_folder(const char *name);
/* The files on the PC that fit a name with * or ? in it. A name without those
 * is returned as it is, whether the file exists or not. Free each, and the list. */
char **zb_system_find_files(const char *pattern, int *count);

/* Programs known to hold on to a ZoomFloppy when they hang. Writes their names
 * to `names`; returns how many run. With `end_them`, closes them as well. */
int zb_system_stuck_programs(char *names, int size, bool end_them);
#endif
