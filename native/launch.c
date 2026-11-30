/* The functions launch.h declares. A program is started suspended, put into the job and resumed, so it never runs
   outside the job; its standard input is NUL. The watcher keeps per program the file time it was built from (built)
   and the one seen in the last round (seen): a new build starts once both rounds agree, so a file still being copied
   never runs, and the old process is terminated and waited for first. A restart for LAUNCH_RESTART_CODE appends to
   the log; any other start rewrites it. rounds_started and rounds_done, under rounds_lock, let launch_rescan_now wait
   for a round that began after it woke the watcher. */

#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "native/launch.h"

#define PATH_LEN 1024
/* How often programs are checked for a new build. */
#define WATCH_MS 1000

typedef struct {
    wchar_t exe[PATH_LEN];
    wchar_t work_dir[PATH_LEN];
    wchar_t log_path[PATH_LEN];
    HANDLE process;
    FILETIME built;
    /* A changed build restarts once it has stayed the same for a whole check, so a half-copied file never runs. */
    FILETIME seen;
} program;

/* Closing the last handle of a kill-on-close job ends its processes, so programs die with the game. */
static HANDLE job;
static program *programs;
static size_t program_count;
static HANDLE watcher;
/* launch_rescan_now wakes the watcher through wake and waits on rounds_done for a round that began after it asked. */
static HANDLE wake;
static SRWLOCK rounds_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE rounds_done_changed = CONDITION_VARIABLE_INIT;
static unsigned long long rounds_started, rounds_done;

static int file_time(const wchar_t *path, FILETIME *time) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return -1;
    *time = data.ftLastWriteTime;
    return 0;
}

/* A program asked to run again, as one that found itself stuck does, keeps its log. */
static int start(program *p, int again) {
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE out = CreateFileW(p->log_path, again ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, &inherit,
                             again ? OPEN_ALWAYS : CREATE_ALWAYS, 0, NULL);
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, 0, &inherit, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = {0};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = out;
    si.hStdError = out;
    si.hStdInput = in;
    PROCESS_INFORMATION pi;
    wchar_t command[PATH_LEN + 2];
    swprintf(command, PATH_LEN + 2, L"\"%ls\"", p->exe);
    BOOL started = CreateProcessW(p->exe, command, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL,
                                  p->work_dir, &si, &pi);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (!started) return -1;
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    p->process = pi.hProcess;
    return 0;
}

static DWORD WINAPI watch(void *param) {
    void (*rescan)(void) = (void (*)(void))param;
    for (;;) {
        WaitForSingleObject(wake, WATCH_MS);
        AcquireSRWLockExclusive(&rounds_lock);
        unsigned long long round = ++rounds_started;
        ReleaseSRWLockExclusive(&rounds_lock);
        rescan();
        for (size_t i = 0; i < program_count; i++) {
            program *p = &programs[i];
            FILETIME now;
            if (file_time(p->exe, &now)) continue;
            int changed = CompareFileTime(&now, &p->built) != 0;
            int settled = CompareFileTime(&now, &p->seen) == 0;
            p->seen = now;
            DWORD code;
            if (p->process && WaitForSingleObject(p->process, 0) == WAIT_OBJECT_0 &&
                GetExitCodeProcess(p->process, &code) && code == LAUNCH_RESTART_CODE) {
                CloseHandle(p->process);
                p->process = NULL;
                start(p, 1);
                continue;
            }
            if (!changed || !settled) continue;
            if (p->process) {
                TerminateProcess(p->process, 0);
                WaitForSingleObject(p->process, INFINITE);
                CloseHandle(p->process);
                p->process = NULL;
            }
            p->built = now;
            start(p, 0);
        }
        AcquireSRWLockExclusive(&rounds_lock);
        rounds_done = round;
        ReleaseSRWLockExclusive(&rounds_lock);
        WakeAllConditionVariable(&rounds_done_changed);
    }
}

void launch_rescan_now(void) {
    AcquireSRWLockExclusive(&rounds_lock);
    unsigned long long target = rounds_started + 1;
    SetEvent(wake);
    while (rounds_done < target) SleepConditionVariableSRW(&rounds_done_changed, &rounds_lock, INFINITE, 0);
    ReleaseSRWLockExclusive(&rounds_lock);
}

int launch_running(const wchar_t *exe) {
    for (size_t i = 0; i < program_count; i++)
        if (_wcsicmp(programs[i].exe, exe) == 0)
            return programs[i].process && WaitForSingleObject(programs[i].process, 0) == WAIT_TIMEOUT;
    return 0;
}

int launch_program(const wchar_t *exe, const wchar_t *work_dir, const wchar_t *log_path) {
    if (!job) {
        job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    }
    for (size_t i = 0; i < program_count; i++)
        if (_wcsicmp(programs[i].exe, exe) == 0) return 1;
    program *grown = realloc(programs, (program_count + 1) * sizeof *programs);
    if (!grown) return -1;
    programs = grown;
    program *p = &programs[program_count];
    *p = (program){0};
    wcsncpy(p->exe, exe, PATH_LEN - 1);
    wcsncpy(p->work_dir, work_dir, PATH_LEN - 1);
    wcsncpy(p->log_path, log_path, PATH_LEN - 1);
    file_time(exe, &p->built);
    p->seen = p->built;
    /* Kept when it failed too, so a broken build is not started again every round, only once its file changes. */
    program_count++;
    return start(p, 0) ? -1 : 0;
}

/* Ends exe if launch_program started it, and forgets it, so a later launch_program starts it again. */
static void launch_stop(const wchar_t *exe) {
    for (size_t i = 0; i < program_count; i++) {
        if (_wcsicmp(programs[i].exe, exe) != 0) continue;
        if (programs[i].process) {
            TerminateProcess(programs[i].process, 0);
            WaitForSingleObject(programs[i].process, INFINITE);
            CloseHandle(programs[i].process);
        }
        programs[i] = programs[--program_count];
        return;
    }
}

void launch_retain(const wchar_t *const *keep, size_t count, void (*stopped)(const wchar_t *exe)) {
    for (size_t i = program_count; i-- > 0;) {
        int kept = 0;
        for (size_t k = 0; k < count && !kept; k++) kept = _wcsicmp(programs[i].exe, keep[k]) == 0;
        if (kept) continue;
        wchar_t exe[PATH_LEN];
        wcscpy(exe, programs[i].exe);
        int running = launch_running(exe);
        launch_stop(exe);
        if (running && stopped) stopped(exe);
    }
}

int launch_watch(void (*rescan)(void)) {
    if (watcher) return 0;
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!wake) return -1;
    watcher = CreateThread(NULL, 0, watch, (void *)rescan, 0, NULL);
    return watcher ? 0 : -1;
}
