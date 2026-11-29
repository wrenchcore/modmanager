#ifndef LAUNCH_H
#define LAUNCH_H

#include <wchar.h>

/* A program that exits with this code is started again within a second, its log kept. Package pipe exits so when
   opening a pipe hung, which under Wine leaves every later open in the process hanging too. */
#define LAUNCH_RESTART_CODE 75

/* Programs find the game's folder in this environment variable, as modmanager.GameDirVariable names it. */
#define LAUNCH_GAME_DIR_VARIABLE L"WDMODMANAGER_GAME_DIR"

/* Starts exe in work_dir with stdout and stderr in log_path; the program is killed when the game exits.
   Returns 0 when started, 1 when launch_program had it already, -1 when it could not start, in which case the
   watcher starts it once its file changes. */
int launch_program(const wchar_t *exe, const wchar_t *work_dir, const wchar_t *log_path);
/* Ends and forgets every program launch_program started whose exe is not one of keep, so a later launch_program
   starts it again, and calls stopped with the exe of each that was running; from rescan. */
void launch_retain(const wchar_t *const *keep, size_t count, void (*stopped)(const wchar_t *exe));
/* Starts a thread that calls rescan every second, then restarts each launched program whose file was replaced,
   so new and rebuilt programs run without restarting the game. Every later launch_program call must come from
   rescan, on that thread. Returns 0, or -1 when the thread did not start. */
int launch_watch(void (*rescan)(void));
/* Wakes the watcher and returns once it ran a whole round that began after the call; from any thread but the
   watcher's, after launch_watch. */
void launch_rescan_now(void);
/* Whether exe, started by launch_program, runs now; from rescan. */
int launch_running(const wchar_t *exe);

#endif
