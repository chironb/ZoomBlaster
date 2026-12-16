/* ZoomBlaster: the few things that differ between Windows and the rest.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "system.h"
#include "transport.h"
#include <stdio.h>
#include <string.h>

volatile int zb_cancel_requested;
void (*zb_on_wait)(void);

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <io.h>
#include <mmsystem.h>

static volatile LONG finished;

static BOOL WINAPI on_console_event(DWORD event)
{
    zb_cancel_requested = 1;
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT) return TRUE;
    /* The window is closing and Windows ends us when this returns. Leaving in
     * mid-command is what gets an adapter stuck, so first let the main part
     * of the program tidy up. Windows allows about five seconds. */
    for (int i = 0; i < 90 && !finished; i++) Sleep(50);
    return TRUE;
}

void zb_system_catch_cancel(void) { SetConsoleCtrlHandler(on_console_event, TRUE); }
void zb_system_finished(void) { finished = 1; }
void zb_system_stay_awake(void)
{
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    timeBeginPeriod(1);         /* so that a pause of 2 ms is not 16; ends with the program */
}
bool zb_system_is_screen(void) { return _isatty(_fileno(stdout)); }
bool zb_system_can_ask(void) { return _isatty(_fileno(stdin)) && _isatty(_fileno(stdout)); }
bool zb_system_replace_file(const char *from, const char *to) { return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }

int zb_system_stuck_programs(char *names, int size, bool end_them)
{
    /* Command line programs only. Nothing here can hold unsaved work. */
    static const char *const known[] = { "cbmctrl.exe", "cbmcopy.exe", "cbmread.exe", "cbmwrite.exe", "cbmformat.exe",
        "cbmforng.exe", "cbmrpm41.exe", "cbmlinetester.exe", "d64copy.exe", "d82copy.exe", "imgcopy.exe",
        "nibread.exe", "nibwrite.exe", "nibscan.exe", "nibsrqtest.exe" };
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32 entry;
    int count = 0;
    names[0] = 0;
    if (list == INVALID_HANDLE_VALUE) return 0;
    memset(&entry, 0, sizeof entry);
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32First(list, &entry); more; more = Process32Next(list, &entry)) {
        for (size_t i = 0; i < sizeof known / sizeof known[0]; i++) {
            if (_stricmp(entry.szExeFile, known[i])) continue;
            if (end_them) {
                HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
                if (!process) continue;
                if (TerminateProcess(process, 1)) WaitForSingleObject(process, 3000);
                CloseHandle(process);
            }
            count++;
            snprintf(names + strlen(names), (size_t)size - strlen(names), "%s%s", names[0] ? ", " : "", known[i]);
        }
    }
    CloseHandle(list);
    return count;
}
#else
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

static void on_signal(int number) { (void)number; zb_cancel_requested = 1; }
void zb_system_catch_cancel(void)
{
    struct sigaction action = { .sa_handler = on_signal };      /* no SA_RESTART: questions end too */
    sigaction(SIGINT, &action, NULL); sigaction(SIGTERM, &action, NULL); sigaction(SIGHUP, &action, NULL);
}
void zb_system_finished(void) { }
void zb_system_stay_awake(void) { }
bool zb_system_is_screen(void) { return isatty(1); }
bool zb_system_can_ask(void) { return getenv("ZB_TEST_ANSWERS") || (isatty(0) && isatty(1)); }
bool zb_system_replace_file(const char *from, const char *to) { return rename(from, to) == 0; }
int zb_system_stuck_programs(char *names, int size, bool end_them) { (void)size; (void)end_them; names[0] = 0; return 0; }
#endif
