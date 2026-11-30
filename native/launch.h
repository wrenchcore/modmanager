/* The mods' programs, started by the plugin and kept running for as long as the game: one <id>.exe per mod that
   loads, in its folder, with stdout and stderr in the log the caller names (plugin.c: <id>.log beside it) and the
   game's folder in LAUNCH_GAME_DIR_VARIABLE, which the plugin sets in the game's environment they inherit. Windows only. The Wrenchcore SDK's plugin builds launch.c too, to start the bus's router.

     job      every program is in one kill-on-close job, so it ends when the game does, however the game exits
     watch    a thread runs the caller's rescan every second, which keeps the programs that should run
              (launch_program) and stops the rest (launch_retain); then each program whose file changed and stayed
              unchanged for a whole round is restarted, and one that exited with LAUNCH_RESTART_CODE starts again
     rescan   launch_rescan_now lets another thread wait for a round that began after it asked, as SetEnabled does

   Every call that starts or stops a program comes from rescan, on the watcher's thread; launch_program before
   launch_watch is the one exception, at launch. */

#ifndef LAUNCH_H
#define LAUNCH_H

#include <wchar.h>

/* A program that exits with this code is started again within a second, its log kept. The bus's package pipe exits
   so when opening a pipe hung, which under Wine leaves every later open in the process hanging too. */
#define LAUNCH_RESTART_CODE 75

/* Programs find the game's folder in this environment variable, as service.GameDirVariable names it. */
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
