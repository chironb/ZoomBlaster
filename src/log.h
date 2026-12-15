/* ZoomBlaster: a running diary of everything said to the adapter and drive.
 * It is kept in memory and saved when something goes wrong, so a jam can be
 * explained afterwards instead of guessed at.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_LOG_H
#define ZB_LOG_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

void zb_log_start(bool also_to_screen);
void zb_log_set_clock(uint64_t (*now_ms)(void *), void *context);
#ifdef __GNUC__
#ifdef __MINGW32__
__attribute__((format(__MINGW_PRINTF_FORMAT, 1, 2)))
#else
__attribute__((format(printf, 1, 2)))
#endif
#endif
void zb_log(const char *format, ...);
void zb_log_bytes(const char *what, const uint8_t *data, int length);
bool zb_log_save(const char *filename);
void zb_log_end(void);
#endif
