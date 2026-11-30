/* WDModManager.asi, the mod manager: a plugin Ultimate ASI Loader (dinput8.dll) loads into Watch Dogs 2, which builds
   the mods folder into one archive the game reads, runs the mods' programs and serves the modmanager service on the
   bus. Windows only; built for Watch Dogs 2 on PC and refusing any other executable.

   At launch, from InitializeASI at the game's entry point, before the engine opens an archive:
     1. find the game by bin\WatchDogs2.exe; set WDMODMANAGER_GAME_DIR for the programs; open mods\modmanager.log
     2. read the SDK's version from the version resource of its plugin, bin\WD2WrenchcoreSDK.asi, without loading it;
        without it, mods with mod.json are refused
     3. move a patch3 this manager did not write into mods\patch3_previous, where it loads as a mod
     4. scan mods\<folder> in name order: ! in front or a file disabled turns a mod off; mod.json is read and checked
        (manifest/native), then mods_order refuses broken dependencies and orders the rest
     5. collect archives in load order, later wins: the SDK's bridge bin\WD2WrenchcoreSDK\game.fat first, then
        game.fat of a mod with mod.json, or every <name>.fat with its <name>.dat of a folder without
     6. build data_win64\patch3.fat and .dat from them with fat_merge (disrupt's native/fat.h), unless the
        fingerprint in patch3.modmanager, one line per archive, matches; with none, remove the slot
     7. with the SDK: start each loading mod's <id>.exe, watch them every second (launch.h) and join the bus
        (bus_start), serving modmanager

   The game's files stay consistent if it stops at any step: the slot is written to .tmp files, the marker set to
   pending, the .dat swapped in, then the .fat; a failure after the .dat leaves no slot and the next launch builds it.

   The service, msgpack bodies as package service reads them:

     List        {}                                  the mods as the last scan saw them (take_snapshot)
     SetEnabled  {"folder": string, "enabled": bool}  switch_mod, then the mods once the watcher ran a round

   A mod is {"folder", "manifest" (left out without a readable mod.json), "enabled", "refused", "archive", "loaded",
   "running"}. Logs: mods\modmanager.log for players, rewritten each launch; modmanager-bus.log in the SDK's folder for
   the bus's steps. */

#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "manifest/native/manifest.h"
#include "native/bus.h"
#include "native/fat.h"
#include "native/launch.h"

#ifndef WDMODMANAGER_VERSION
#error "build with -DWDMODMANAGER_VERSION from VERSION"
#endif

#define PATH_LEN 1024
#define SDK_VERSION_LEN 32
#define FINGERPRINT_HEADER "wdmodmanager 1\n"
/* The marker while the slot is being written, so a crash midway still marks the slot as the manager's and forces a
   rebuild. */
#define FINGERPRINT_PENDING "pending\n"

/* The game's executable in <game>\bin. */
#define GAME_EXE L"WatchDogs2.exe"
/* The archive the mods go into in data_win64: the game reads patch2, patch3, ... as long as each exists in turn
   ("patch%i%s" in its engine), so the mods get one of their own. */
#define SLOT L"patch3"
/* Wrenchcore SDK's folder in bin, holding its Lua bridge in game.fat; its plugin, which carries its version, is
   <folder>.asi beside it. */
#define SDK_FOLDER L"WD2WrenchcoreSDK"

/* A mod whose folder's name starts with ! is off, as is one whose folder holds DISABLED_FILE. */
#define OFF_PREFIX L'!'
/* A mod's folder holding this file is off: its program stops at once, its archives leave at the next launch.
   set_enabled writes it. */
#define DISABLED_FILE L"disabled"
/* Why scan_mods refuses a mod that is off; the service reports such a mod as off, not refused. */
#define TURNED_OFF "turned off"

typedef struct {
    wchar_t fat[PATH_LEN];
    wchar_t dat[PATH_LEN];
    char name[PATH_LEN];
    char line[PATH_LEN + 128];
} mod_pair;

typedef struct {
    mod_pair *items;
    size_t count;
    size_t capacity;
} pair_list;

/* A folder of mods; manifest is filled when node.manifest points at it. */
typedef struct {
    wchar_t name[PATH_LEN];
    char name_utf8[PATH_LEN];
    int has_manifest;
    manifest manifest;
    /* What collect_pairs found: the archives it took, and what the player should know about the folder. */
    size_t archives;
    char note[MANIFEST_REASON_LEN];
} mod_folder;

/* Every folder of mods, sorted by name, and the indices of those that load, in load order. */
typedef struct {
    mod_folder *folders;
    mod_node *nodes;
    size_t *order;
    size_t count;
    size_t loaded;
} mod_set;

/* mods\modmanager.log, for players: a report of the launch, then what happens while the game runs. The bus's steps go
   to modmanager-bus.log in the SDK's folder, beside the router's log, for developers. */
static FILE *log_file, *bus_log_file;
static wchar_t mods_dir[PATH_LEN];
static wchar_t sdk_dir[PATH_LEN];
/* The plugin's name without .asi, for the log and the message box. */
static char manager_name[PATH_LEN];
/* The installed Wrenchcore SDK's MAJOR.MINOR.PATCH, empty when there is none. */
static char sdk_version[SDK_VERSION_LEN];
/* The slot's files in data_win64, and the marker holding the fingerprint of what was built into it. */
static wchar_t slot_fat[PATH_LEN], slot_dat[PATH_LEN], marker[PATH_LEN];
/* The folders whose archives went into this launch's slot. */
static wchar_t **loaded_folders;
static size_t loaded_count;
/* The mods as the last scan found them, msgpack of the service's answer to List; under snapshot_lock. */
static char *snapshot;
static size_t snapshot_len;
static SRWLOCK snapshot_lock = SRWLOCK_INIT;

/* Writes one line, with the time first when stamped; one write per line, so threads do not mix their lines. */
static void write_line(FILE *f, int stamped, const char *fmt, va_list ap) {
    if (!f) return;
    char line[2048];
    int used = 0;
    if (stamped) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        used = snprintf(line, sizeof line, "%02u:%02u:%02u  ", t.wHour, t.wMinute, t.wSecond);
    }
    vsnprintf(line + used, sizeof line - (size_t)used - 1, fmt, ap);
    strcat(line, "\n");
    fputs(line, f);
    fflush(f);
}

/* A line of the launch's report. */
static void report(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write_line(log_file, 0, fmt, ap);
    va_end(ap);
}

/* Something that happened, with its time. */
static void log_line(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write_line(log_file, 1, fmt, ap);
    va_end(ap);
}

static void bus_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    write_line(bus_log_file, 1, fmt, ap);
    va_end(ap);
}

static void to_utf8(const wchar_t *in, char *out, int len) {
    if (!WideCharToMultiByte(CP_UTF8, 0, in, -1, out, len, NULL, NULL)) out[0] = 0;
}

static int exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static void report_error(const char *reason) {
    log_line("ERROR: %s", reason);
    char text[2048];
    snprintf(text, sizeof text,
             "Mods from the mods folder could not be loaded: %s\n\n"
             "%s Fix or remove the mod named above and start the game again.",
             reason,
             slot_fat[0] && exists(slot_fat) && exists(slot_dat)
                 ? "The game starts with the mods from the last successful launch."
                 : "The game starts without mods.");
    wchar_t wide[2048], title[PATH_LEN];
    if (!MultiByteToWideChar(CP_UTF8, 0, manager_name[0] ? manager_name : "Mod Manager", -1, title, PATH_LEN))
        title[0] = 0;
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, 2048)) MessageBoxW(NULL, wide, title, MB_OK | MB_ICONWARNING);
}


static int is_dir(const wchar_t *path) {
    DWORD attrs = GetFileAttributesW(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static uint64_t join64(DWORD high, DWORD low) { return (uint64_t)high << 32 | low; }

static int by_name(const void *a, const void *b) { return _wcsicmp(*(wchar_t *const *)a, *(wchar_t *const *)b); }

/* Lists entries of `dir` matching `pattern`, sorted case-insensitively, keeping only directories or only files. */
static size_t list_sorted(const wchar_t *dir, const wchar_t *pattern, int want_dirs, wchar_t ***out) {
    wchar_t query[PATH_LEN];
    swprintf(query, PATH_LEN, L"%ls\\%ls", dir, pattern);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(query, &fd);
    size_t count = 0, capacity = 0;
    wchar_t **names = NULL;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            int dir_entry = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (dir_entry != want_dirs || fd.cFileName[0] == L'.') continue;
            if (count == capacity) {
                size_t grown_capacity = capacity ? capacity * 2 : 16;
                wchar_t **grown = realloc(names, grown_capacity * sizeof *names);
                if (!grown) break;
                names = grown;
                capacity = grown_capacity;
            }
            wchar_t *name = _wcsdup(fd.cFileName);
            if (!name) break;
            names[count++] = name;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (count) qsort(names, count, sizeof *names, by_name);
    *out = names;
    return count;
}

/* Whether a name list_sorted gave for *.fat really ends in .fat: the pattern also matches the 8.3 short name of a
   file such as x.fatbak. */
static int is_fat_name(const wchar_t *name) {
    size_t len = wcslen(name);
    return len >= 4 && _wcsicmp(name + len - 4, L".fat") == 0;
}

static void free_names(wchar_t **names, size_t count) {
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
}

static int stat_file(const wchar_t *path, uint64_t *size, uint64_t *mtime) {
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return -1;
    *size = join64(data.nFileSizeHigh, data.nFileSizeLow);
    *mtime = join64(data.ftLastWriteTime.dwHighDateTime, data.ftLastWriteTime.dwLowDateTime);
    return 0;
}

/* Adds fat and its matching .dat as one source, named by relative in errors and the fingerprint. Returns 0, or -1
   with why in err. */
static int add_pair(pair_list *pairs, const wchar_t *fat, const wchar_t *relative, char *err, size_t errlen) {
    mod_pair p;
    wcscpy(p.fat, fat);
    wcscpy(p.dat, p.fat);
    wcscpy(p.dat + wcslen(p.dat) - 3, L"dat");
    to_utf8(relative, p.name, PATH_LEN);

    uint64_t fat_size, fat_time, dat_size, dat_time;
    if (stat_file(p.fat, &fat_size, &fat_time) || stat_file(p.dat, &dat_size, &dat_time)) {
        snprintf(err, errlen, "%.200s has no .dat file of the same name beside it", p.name);
        return -1;
    }
    snprintf(p.line, sizeof p.line, "%s\t%llu\t%llu\t%llu\t%llu\n", p.name, (unsigned long long)fat_size,
             (unsigned long long)fat_time, (unsigned long long)dat_size, (unsigned long long)dat_time);
    if (pairs->count == pairs->capacity) {
        size_t capacity = pairs->capacity ? pairs->capacity * 2 : 16;
        mod_pair *grown = realloc(pairs->items, capacity * sizeof *pairs->items);
        if (!grown) {
            snprintf(err, errlen, "out of memory");
            return -1;
        }
        pairs->items = grown;
        pairs->capacity = capacity;
    }
    pairs->items[pairs->count++] = p;
    return 0;
}

static char *read_text(const wchar_t *path) {
    FILE *f = _wfopen(path, L"rb");
    if (!f) return NULL;
    long size = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    char *text = size < 0 ? NULL : malloc((size_t)size + 1);
    if (!text) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    size_t n = fread(text, 1, (size_t)size, f);
    text[n] = 0;
    fclose(f);
    return text;
}

static int write_text(const wchar_t *path, const char *text) {
    FILE *f = _wfopen(path, L"wb");
    if (!f) return -1;
    int ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}

/* What the last scan refused, one "<folder>\t<reason>\n" each, so the scans the program watcher runs every second
   log only a refusal that is new. The first scan's go into the launch's report instead. Turning a mod off is logged
   where it happens. */
static char *last_refusals;

/* Whether text holds line as one of its whole lines. */
static int has_line(const char *text, const char *line) {
    for (const char *at = strstr(text, line); at; at = strstr(at + 1, line))
        if (at == text || at[-1] == '\n') return 1;
    return 0;
}

static void report_refusals(const mod_set *set) {
    size_t size = 1;
    for (size_t i = 0; i < set->count; i++)
        if (set->nodes[i].refused[0]) size += strlen(set->nodes[i].folder) + strlen(set->nodes[i].refused) + 2;
    char *text = malloc(size);
    if (!text) return;
    size_t used = 0;
    for (size_t i = 0; i < set->count; i++) {
        const mod_node *node = &set->nodes[i];
        if (!node->refused[0]) continue;
        int line = snprintf(text + used, size - used, "%s\t%s\n", node->folder, node->refused);
        text[used + (size_t)line] = 0;
        if (last_refusals && strcmp(node->refused, TURNED_OFF) != 0 && !has_line(last_refusals, text + used))
            log_line("%s is not loaded: %s", node->folder, node->refused);
        used += (size_t)line;
    }
    text[used] = 0;
    free(last_refusals);
    last_refusals = text;
}

static int turned_off(const wchar_t *folder) {
    wchar_t path[PATH_LEN];
    swprintf(path, PATH_LEN, L"%ls\\%ls\\%ls", mods_dir, folder, DISABLED_FILE);
    return folder[0] == OFF_PREFIX || exists(path);
}

/* Reads every mods\<folder> with its mod.json, refuses the mods that cannot load and orders the rest. */
static void scan_mods(mod_set *set) {
    wchar_t **names;
    size_t count = list_sorted(mods_dir, L"*", 1, &names);
    *set = (mod_set){0};
    set->folders = calloc(count + 1, sizeof *set->folders);
    set->nodes = calloc(count + 1, sizeof *set->nodes);
    set->order = calloc(count + 1, sizeof *set->order);
    if (!set->folders || !set->nodes || !set->order) {
        log_line("ERROR: the mods folder could not be read: out of memory");
        free_names(names, count);
        return;
    }
    set->count = count;
    for (size_t i = 0; i < count; i++) {
        mod_folder *folder = &set->folders[i];
        mod_node *node = &set->nodes[i];
        wcsncpy(folder->name, names[i], PATH_LEN - 1);
        to_utf8(folder->name, folder->name_utf8, PATH_LEN);
        node->folder = folder->name_utf8;
        wchar_t path[PATH_LEN];
        if (turned_off(folder->name)) snprintf(node->refused, MANIFEST_REASON_LEN, TURNED_OFF);
        swprintf(path, PATH_LEN, L"%ls\\%ls\\mod.json", mods_dir, folder->name);
        if (!exists(path)) continue;
        folder->has_manifest = 1;
        char *text = read_text(path);
        char err[MANIFEST_REASON_LEN];
        /* A mod turned off stays reported as off, whatever its mod.json holds. */
        int off = node->refused[0] != 0;
        if (!text) {
            if (!off) snprintf(node->refused, MANIFEST_REASON_LEN, "mod.json cannot be read");
        } else if (manifest_parse(text, &folder->manifest, err, sizeof err)) {
            if (!off) snprintf(node->refused, MANIFEST_REASON_LEN, "mod.json: %.200s", err);
        } else {
            node->manifest = &folder->manifest;
            if (node->refused[0])
                ;
            else if (!sdk_version[0])
                snprintf(node->refused, MANIFEST_REASON_LEN, "needs Wrenchcore SDK %s, which is not installed",
                         folder->manifest.sdk);
            else if (manifest_compatible(folder->manifest.sdk, sdk_version, err, sizeof err))
                snprintf(node->refused, MANIFEST_REASON_LEN, "mod.json: %.200s", err);
        }
        free(text);
    }
    free_names(names, count);
    set->loaded = mods_order(set->nodes, count, set->order);
    report_refusals(set);
}

static void free_mods(mod_set *set) {
    for (size_t i = 0; i < set->count; i++)
        if (set->nodes[i].manifest) manifest_free(&set->folders[i].manifest);
    free(set->folders);
    free(set->nodes);
    free(set->order);
}

/* In load order, later wins: a mod with mod.json gives its game.fat; a folder without, such as a third-party archive
   mod or patch3_previous, gives every <name>.fat with a matching <name>.dat. */
static void collect_pairs(mod_set *set, pair_list *pairs) {
    for (size_t k = 0; k < set->loaded; k++) {
        mod_folder *mod = &set->folders[set->order[k]];
        wchar_t folder[PATH_LEN];
        swprintf(folder, PATH_LEN, L"%ls\\%ls", mods_dir, mod->name);
        size_t pairs_before = pairs->count;
        char err[MANIFEST_REASON_LEN];
        if (mod->has_manifest) {
            wchar_t fat[PATH_LEN], relative[PATH_LEN];
            swprintf(fat, PATH_LEN, L"%ls\\game.fat", folder);
            swprintf(relative, PATH_LEN, L"%ls\\game.fat", mod->name);
            if (exists(fat) && add_pair(pairs, fat, relative, err, sizeof err))
                snprintf(mod->note, sizeof mod->note, "%s", err);
        } else {
            wchar_t **fats;
            size_t fat_count = list_sorted(folder, L"*.fat", 0, &fats);
            wchar_t **programs;
            size_t program_count = list_sorted(folder, L"*.exe", 0, &programs);
            free_names(programs, program_count);
            if (!fat_count)
                snprintf(mod->note, sizeof mod->note, "no .fat archive and no mod.json inside");
            else if (program_count)
                snprintf(mod->note, sizeof mod->note, "its .exe does not run: a program needs mod.json");
            for (size_t i = 0; i < fat_count; i++) {
                if (!is_fat_name(fats[i])) continue;
                wchar_t fat[PATH_LEN], relative[PATH_LEN];
                swprintf(fat, PATH_LEN, L"%ls\\%ls", folder, fats[i]);
                swprintf(relative, PATH_LEN, L"%ls\\%ls", mod->name, fats[i]);
                if (add_pair(pairs, fat, relative, err, sizeof err)) snprintf(mod->note, sizeof mod->note, "%s", err);
            }
            free_names(fats, fat_count);
        }
        mod->archives = pairs->count - pairs_before;
        if (pairs->count > pairs_before) {
            wchar_t **grown = realloc(loaded_folders, (loaded_count + 1) * sizeof *loaded_folders);
            wchar_t *name = grown ? _wcsdup(mod->name) : NULL;
            if (grown) loaded_folders = grown;
            if (name) loaded_folders[loaded_count++] = name;
        }
    }
}

static int archive_loaded(const wchar_t *folder) {
    for (size_t i = 0; i < loaded_count; i++)
        if (_wcsicmp(loaded_folders[i], folder) == 0) return 1;
    return 0;
}

/* Whether mods\<folder> brings game files: game.fat for a mod with mod.json, any .fat for one without. */
static int has_archive_folder(const wchar_t *folder) {
    wchar_t pattern[PATH_LEN];
    swprintf(pattern, PATH_LEN, L"%ls\\%ls\\mod.json", mods_dir, folder);
    int has_manifest = exists(pattern);
    if (has_manifest) {
        swprintf(pattern, PATH_LEN, L"%ls\\%ls\\game.fat", mods_dir, folder);
        return exists(pattern);
    }
    swprintf(pattern, PATH_LEN, L"%ls\\%ls", mods_dir, folder);
    wchar_t **fats;
    size_t count = list_sorted(pattern, L"*.fat", 0, &fats);
    int found = 0;
    for (size_t i = 0; i < count && !found; i++) found = is_fat_name(fats[i]);
    free_names(fats, count);
    return found;
}

/* Writes m as service.Mod's manifest field, manifest.Manifest. */
static void write_manifest(mpack_writer_t *w, const manifest *m) {
    mpack_start_map(w, 5);
    mpack_write_cstr(w, "id");
    mpack_write_cstr(w, m->id);
    mpack_write_cstr(w, "name");
    mpack_write_cstr(w, m->name);
    mpack_write_cstr(w, "version");
    mpack_write_cstr(w, m->version);
    mpack_write_cstr(w, "sdk");
    mpack_write_cstr(w, m->sdk);
    mpack_write_cstr(w, "dependencies");
    mpack_start_array(w, (uint32_t)m->dependency_count);
    for (size_t i = 0; i < m->dependency_count; i++) mpack_write_cstr(w, m->dependencies[i]);
    mpack_finish_array(w);
    mpack_finish_map(w);
}

static void write_bool(mpack_writer_t *w, const char *key, int value) {
    mpack_write_cstr(w, key);
    mpack_write_bool(w, value != 0);
}

static int program_of(const mod_folder *mod, const mod_node *node, wchar_t *folder, wchar_t *program);

/* Replaces the snapshot with what set holds, as the list of service.Mod the service answers List with. Runs where
   launch_programs does: once on the starting thread, then on the watcher's, which launch_running needs. */
static void take_snapshot(const mod_set *set) {
    char *data = NULL;
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, &data, &size);
    mpack_start_array(&w, (uint32_t)set->count);
    for (size_t i = 0; i < set->count; i++) {
        const mod_folder *folder = &set->folders[i];
        const mod_node *node = &set->nodes[i];
        wchar_t path[PATH_LEN], program[MANIFEST_ID_MAX + 5], exe[PATH_LEN];
        int enabled = !turned_off(folder->name);
        int running = 0;
        if (!program_of(folder, node, path, program)) {
            swprintf(exe, PATH_LEN, L"%ls\\%ls", path, program);
            running = launch_running(exe);
        }
        mpack_start_map(&w, node->manifest ? 7 : 6);
        mpack_write_cstr(&w, "folder");
        mpack_write_cstr(&w, folder->name_utf8);
        if (node->manifest) {
            mpack_write_cstr(&w, "manifest");
            write_manifest(&w, node->manifest);
        }
        write_bool(&w, "enabled", enabled);
        mpack_write_cstr(&w, "refused");
        mpack_write_cstr(&w, strcmp(node->refused, TURNED_OFF) == 0 ? "" : node->refused);
        write_bool(&w, "archive", has_archive_folder(folder->name));
        write_bool(&w, "loaded", archive_loaded(folder->name));
        write_bool(&w, "running", running);
        mpack_finish_map(&w);
    }
    mpack_finish_array(&w);
    if (mpack_writer_destroy(&w) != mpack_ok) {
        log_line("ERROR: the list of mods for the in-game menu could not be written");
        return;
    }
    AcquireSRWLockExclusive(&snapshot_lock);
    free(snapshot);
    snapshot = data;
    snapshot_len = size;
    ReleaseSRWLockExclusive(&snapshot_lock);
}

/* Calls come in on several bus workers at once; one switch at a time, so two calls never rename the same folder. */
static SRWLOCK switch_lock = SRWLOCK_INIT;

/* Turns a mod off by its file disabled, which keeps the choice across launches, or on by removing the ! in front of
   its folder's name and then that file. */
static int switch_mod(const char *folder_utf8, int on, char *err, size_t errlen) {
    wchar_t folder[PATH_LEN];
    if (!folder_utf8[0] || folder_utf8[0] == '.' || strpbrk(folder_utf8, "\\/:") ||
        !MultiByteToWideChar(CP_UTF8, 0, folder_utf8, -1, folder, PATH_LEN)) {
        snprintf(err, errlen, "%.200s is not a folder of the mods folder", folder_utf8);
        return -1;
    }
    wchar_t path[PATH_LEN];
    swprintf(path, PATH_LEN, L"%ls\\%ls", mods_dir, folder);
    if (!is_dir(path)) {
        snprintf(err, errlen, "no mod in %.200s", folder_utf8);
        return -1;
    }
    if (on && folder[0] == OFF_PREFIX && folder[1]) {
        wchar_t to[PATH_LEN];
        swprintf(to, PATH_LEN, L"%ls\\%ls", mods_dir, folder + 1);
        if (!MoveFileW(path, to)) {
            snprintf(err, errlen, "cannot turn %.200s on: renaming it failed (error %lu)", folder_utf8, GetLastError());
            return -1;
        }
        memmove(folder, folder + 1, wcslen(folder) * sizeof *folder);
    }
    swprintf(path, PATH_LEN, L"%ls\\%ls\\%ls", mods_dir, folder, DISABLED_FILE);
    if (on ? !DeleteFileW(path) && GetLastError() != ERROR_FILE_NOT_FOUND : write_text(path, "") != 0) {
        snprintf(err, errlen, "cannot turn %.200s %s (error %lu)", folder_utf8, on ? "on" : "off", GetLastError());
        return -1;
    }
    log_line("%s turned %s%s", folder_utf8, on ? "on" : "off",
             has_archive_folder(folder) ? "; its game files change at the next launch" : "");
    return 0;
}

/* Switches a mod and returns once the watcher started or stopped its program. */
static int set_enabled(const char *folder_utf8, int on, char *err, size_t errlen) {
    AcquireSRWLockExclusive(&switch_lock);
    int rc = switch_mod(folder_utf8, on, err, errlen);
    ReleaseSRWLockExclusive(&switch_lock);
    if (!rc) launch_rescan_now();
    return rc;
}

static void write_snapshot(mpack_writer_t *result) {
    AcquireSRWLockShared(&snapshot_lock);
    if (snapshot)
        mpack_write_object_bytes(result, snapshot, snapshot_len);
    else
        mpack_start_array(result, 0), mpack_finish_array(result);
    ReleaseSRWLockShared(&snapshot_lock);
}

/* The service modmanager on the bus, which the Go package service calls: List, and SetEnabled with
   {"folder", "enabled"}; both answer the mods as List does. */
static int serve_modmanager(const char *caller, const char *method, mpack_node_t args, mpack_writer_t *result,
                            char *err, size_t errlen) {
    (void)caller;
    if (strcmp(method, "SetEnabled") == 0) {
        char folder[PATH_LEN];
        mpack_node_t name = mpack_node_map_cstr_optional(args, "folder");
        mpack_node_t on = mpack_node_map_cstr_optional(args, "enabled");
        if (mpack_node_type(name) != mpack_type_str || mpack_node_type(on) != mpack_type_bool) {
            snprintf(err, errlen, "SetEnabled takes a string folder and a bool enabled");
            return -1;
        }
        mpack_node_copy_utf8_cstr(name, folder, sizeof folder);
        if (set_enabled(folder, mpack_node_bool(on), err, errlen)) return -1;
    } else if (strcmp(method, "List") != 0) {
        snprintf(err, errlen, "modmanager has no method %.64s", method);
        return -1;
    }
    write_snapshot(result);
    return 0;
}

static const bus_service bus_services[] = {{"modmanager", serve_modmanager}};
static const bus_config bus = {.services = bus_services, .service_count = 1, .log_line = bus_log};

/* An archive in the slot left by a manual install or another manager becomes an ordinary mod instead of
   being overwritten. */
static int adopt_foreign_slot(void) {
    if (exists(marker) || !exists(slot_fat) || !exists(slot_dat)) return 0;
    wchar_t target[PATH_LEN];
    swprintf(target, PATH_LEN, L"%ls\\%ls_previous", mods_dir, SLOT);
    for (int i = 2; exists(target); i++) swprintf(target, PATH_LEN, L"%ls\\%ls_previous_%d", mods_dir, SLOT, i);
    wchar_t to_fat[PATH_LEN], to_dat[PATH_LEN];
    swprintf(to_fat, PATH_LEN, L"%ls\\%ls.fat", target, SLOT);
    swprintf(to_dat, PATH_LEN, L"%ls\\%ls.dat", target, SLOT);
    if (!CreateDirectoryW(target, NULL) || !MoveFileExW(slot_fat, to_fat, MOVEFILE_COPY_ALLOWED)) return -1;
    /* The pair moves whole or not at all: an index left alone would be overwritten by the next build. */
    if (!MoveFileExW(slot_dat, to_dat, MOVEFILE_COPY_ALLOWED)) {
        MoveFileExW(to_fat, slot_fat, MOVEFILE_COPY_ALLOWED);
        return -1;
    }
    char name[PATH_LEN];
    to_utf8(target, name, PATH_LEN);
    report("Moved the %ls archive installed before into %s; it loads as a mod of its own.", SLOT, name);
    return 0;
}

/* Merges the mods in pairs into out_fat and out_dat. */
static int merge_mods(const pair_list *pairs, FILE *out_fat, FILE *out_dat, char *err, size_t errlen) {
    int rc = -1;
    fat_source *sources = calloc(pairs->count, sizeof *sources);
    if (!sources) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < pairs->count; i++) {
        sources[i].name = pairs->items[i].name;
        sources[i].fat = _wfopen(pairs->items[i].fat, L"rb");
        sources[i].dat = _wfopen(pairs->items[i].dat, L"rb");
        if (!sources[i].fat || !sources[i].dat) {
            snprintf(err, errlen, "%s: cannot open the file", pairs->items[i].name);
            goto done;
        }
    }
    fat_merge_stats stats;
    if (fat_merge(sources, pairs->count, out_fat, out_dat, &stats, err, errlen)) goto done;
    report("Game files: rebuilt %ls from %zu archives: %u files, %u of them replaced by a later mod, %.1f MiB of "
           "mods.",
           SLOT, pairs->count, stats.entries, stats.overridden, stats.bytes / 1048576.0);
    rc = 0;
done:
    for (size_t i = 0; i < pairs->count; i++) {
        if (sources[i].fat) fclose(sources[i].fat);
        if (sources[i].dat) fclose(sources[i].dat);
    }
    free(sources);
    return rc;
}

/* The slot is built anew beside the old one and swapped in. */
static int build_slot(const pair_list *pairs, const char *fingerprint, char *err, size_t errlen) {
    wchar_t fat_tmp[PATH_LEN], dat_tmp[PATH_LEN];
    swprintf(fat_tmp, PATH_LEN, L"%ls.tmp", slot_fat);
    swprintf(dat_tmp, PATH_LEN, L"%ls.tmp", slot_dat);
    int rc = -1;
    FILE *out_fat = _wfopen(fat_tmp, L"wb"), *out_dat = _wfopen(dat_tmp, L"wb");
    if (!out_fat || !out_dat) {
        snprintf(err, errlen, "cannot write to the data_win64 folder");
        goto done;
    }
    if (merge_mods(pairs, out_fat, out_dat, err, errlen)) goto done;
    int fat_closed = fclose(out_fat) == 0, dat_closed = fclose(out_dat) == 0;
    out_fat = out_dat = NULL;
    if (!fat_closed || !dat_closed || write_text(marker, FINGERPRINT_PENDING) ||
        !MoveFileExW(dat_tmp, slot_dat, MOVEFILE_REPLACE_EXISTING)) {
        snprintf(err, errlen, "cannot replace the mods' archive in the data_win64 folder (error %lu)", GetLastError());
        goto done;
    }
    /* The new .dat is in; an old index beside it would point into the wrong data, so a failure from here on leaves no
       slot at all, and the pending marker makes the next launch build it again. */
    if (!MoveFileExW(fat_tmp, slot_fat, MOVEFILE_REPLACE_EXISTING) || write_text(marker, fingerprint)) {
        snprintf(err, errlen, "cannot replace the mods' archive in the data_win64 folder (error %lu)", GetLastError());
        DeleteFileW(slot_fat);
        DeleteFileW(slot_dat);
        goto done;
    }
    rc = 0;
done:
    if (out_fat) fclose(out_fat);
    if (out_dat) fclose(out_dat);
    DeleteFileW(fat_tmp);
    DeleteFileW(dat_tmp);
    return rc;
}

/* Builds the mods in pairs into the slot, or removes the slot when there are none. */
static void update_slot(const pair_list *pairs) {
    if (!pairs->count) {
        if (exists(marker)) {
            DeleteFileW(slot_fat);
            DeleteFileW(slot_dat);
            DeleteFileW(marker);
        }
        report("Game files: no mod changes them; the game runs with its own.");
        return;
    }

    size_t size = sizeof FINGERPRINT_HEADER;
    for (size_t i = 0; i < pairs->count; i++) size += strlen(pairs->items[i].line);
    char *fingerprint = malloc(size);
    if (!fingerprint) {
        report_error("out of memory");
        return;
    }
    snprintf(fingerprint, size, "%s", FINGERPRINT_HEADER);
    for (size_t i = 0; i < pairs->count; i++) strcat(fingerprint, pairs->items[i].line);

    char *previous = read_text(marker);
    int unchanged = previous && strcmp(previous, fingerprint) == 0 && exists(slot_fat) && exists(slot_dat);
    char err[1024] = "";
    if (unchanged)
        report("Game files: %zu archives, unchanged since the last launch.", pairs->count);
    else if (build_slot(pairs, fingerprint, err, sizeof err))
        report_error(err);
    free(fingerprint);
    free(previous);
}

/* The program's name as the log shows it, without .exe. */
static void program_name(const wchar_t *program, char *name) {
    wchar_t stem[PATH_LEN];
    swprintf(stem, PATH_LEN, L"%.*ls", (int)(wcslen(program) - 4), program);
    to_utf8(stem, name, PATH_LEN);
}

/* Starts folder\program with its output in <program without .exe>.log next to it. */
static void launch_one(const wchar_t *folder, const wchar_t *program) {
    wchar_t exe[PATH_LEN], log_path[PATH_LEN];
    swprintf(exe, PATH_LEN, L"%ls\\%ls", folder, program);
    swprintf(log_path, PATH_LEN, L"%ls\\%.*ls.log", folder, (int)(wcslen(program) - 4), program);
    char name[PATH_LEN];
    program_name(program, name);
    int rc = launch_program(exe, folder, log_path);
    if (rc < 0)
        log_line("ERROR: %s could not start (Windows error %lu)", name, GetLastError());
    else if (rc == 0)
        log_line("%s started", name);
}

/* Writes the folder and the program <id>.exe of a mod with a readable mod.json; returns -1 for any other. */
static int program_of(const mod_folder *mod, const mod_node *node, wchar_t *folder, wchar_t *program) {
    if (!node->manifest) return -1;
    swprintf(folder, PATH_LEN, L"%ls\\%ls", mods_dir, mod->name);
    if (!MultiByteToWideChar(CP_UTF8, 0, mod->manifest.id, -1, program, MANIFEST_ID_MAX + 1)) return -1;
    wcscat(program, L".exe");
    return 0;
}

static void log_stopped(const wchar_t *exe) {
    const wchar_t *program = wcsrchr(exe, L'\\');
    char name[PATH_LEN];
    program_name(program ? program + 1 : exe, name);
    log_line("%s stopped", name);
}

/* The program <id>.exe of every mod that loads, in load order, runs for as long as the game; any other stops, such
   as the program of a mod turned off, refused or taken out of the mods folder. Runs at launch and then every second,
   so programs added or turned on while the game runs start too. */
static void launch_programs(void) {
    mod_set set;
    scan_mods(&set);
    wchar_t folder[PATH_LEN], program[MANIFEST_ID_MAX + 5];
    wchar_t(*exes)[PATH_LEN] = calloc(set.loaded + 1, sizeof *exes);
    const wchar_t **keep = calloc(set.loaded + 1, sizeof *keep);
    size_t kept = 0;
    for (size_t k = 0; exes && keep && k < set.loaded; k++) {
        size_t i = set.order[k];
        if (program_of(&set.folders[i], &set.nodes[i], folder, program)) continue;
        swprintf(exes[kept], PATH_LEN, L"%ls\\%ls", folder, program);
        if (!exists(exes[kept])) continue;
        keep[kept] = exes[kept];
        kept++;
        launch_one(folder, program);
    }
    if (exes && keep)
        launch_retain(keep, kept, log_stopped);
    else
        log_line("ERROR: the mods' programs could not be checked: out of memory");
    free(keep);
    free(exes);
    take_snapshot(&set);
    free_mods(&set);
}

/* Reads the installed SDK's version into sdk_version as MAJOR.MINOR.PATCH, from the product version of its plugin's
   version resource, which the SDK's build writes from its VERSION: the version is the one of the plugin that runs, and
   reading the resource does not load the plugin. Leaves it empty without the plugin or a version in it. */
static void read_sdk_version(void) {
    wchar_t plugin[PATH_LEN];
    swprintf(plugin, PATH_LEN, L"%ls.asi", sdk_dir);
    DWORD handle = 0, size = GetFileVersionInfoSizeW(plugin, &handle);
    void *info = size ? malloc(size) : NULL;
    VS_FIXEDFILEINFO *fixed = NULL;
    UINT len = 0;
    if (info && GetFileVersionInfoW(plugin, 0, size, info) && VerQueryValueW(info, L"\\", (void **)&fixed, &len) &&
        len >= sizeof *fixed)
        snprintf(sdk_version, SDK_VERSION_LEN, "%u.%u.%u", (unsigned)HIWORD(fixed->dwProductVersionMS),
                 (unsigned)LOWORD(fixed->dwProductVersionMS), (unsigned)HIWORD(fixed->dwProductVersionLS));
    free(info);
}

/* Whether mods\<folder>\<id>.exe exists for a mod with a readable mod.json. */
static int has_program(const mod_folder *mod, const mod_node *node) {
    wchar_t folder[PATH_LEN], program[MANIFEST_ID_MAX + 5], exe[PATH_LEN];
    if (program_of(mod, node, folder, program)) return 0;
    swprintf(exe, PATH_LEN, L"%ls\\%ls", folder, program);
    return exists(exe);
}

static const char *display_name(const mod_folder *mod, const mod_node *node) {
    return node->manifest ? node->manifest->name : mod->name_utf8;
}

/* A folder that loads but brings nothing: no mod.json and no archive. */
static int empty_folder(const mod_folder *mod) { return !mod->has_manifest && !mod->archives; }

/* The launch's report of the mods: what loads, in which order and with what, what is off, and why the rest is not
   loaded. */
static void report_mods(const mod_set *set) {
    size_t off = 0, refused = 0, empty = 0;
    for (size_t i = 0; i < set->count; i++) {
        if (strcmp(set->nodes[i].refused, TURNED_OFF) == 0)
            off++;
        else if (set->nodes[i].refused[0])
            refused++;
    }
    for (size_t k = 0; k < set->loaded; k++) empty += empty_folder(&set->folders[set->order[k]]);
    report("Mods: %zu loaded, %zu turned off, %zu not loaded", set->loaded - empty, off, refused + empty);
    if (!set->count) {
        report("  The mods folder is empty: put each mod into a folder of its own inside it.");
        return;
    }
    if (set->loaded > empty) report("  Loaded, in this order; where two mods change the same file, the later one wins:");
    for (size_t k = 0, n = 0; k < set->loaded; k++) {
        const mod_folder *mod = &set->folders[set->order[k]];
        const mod_node *node = &set->nodes[set->order[k]];
        if (empty_folder(mod)) continue;
        char what[128];
        if (mod->has_manifest)
            snprintf(what, sizeof what, "%s%s%s", mod->manifest.version, mod->archives ? ", game files" : "",
                     has_program(mod, node) ? ", program" : "");
        else
            snprintf(what, sizeof what, "%zu archive%s", mod->archives, mod->archives == 1 ? "" : "s");
        report("  %3zu. %-30s %-28s mods\\%s%s%s", ++n, display_name(mod, node), what, mod->name_utf8,
               mod->note[0] ? " - " : "", mod->note);
    }
    if (off)
        report("  Turned off; to turn one on, remove the ! at the start of its folder's name or the file named disabled "
               "in it:");
    for (size_t i = 0; i < set->count; i++)
        if (strcmp(set->nodes[i].refused, TURNED_OFF) == 0)
            report("     - %-30s mods\\%s", display_name(&set->folders[i], &set->nodes[i]), set->folders[i].name_utf8);
    if (refused + empty) report("  Not loaded:");
    for (size_t i = 0; i < set->count; i++)
        if (set->nodes[i].refused[0] && strcmp(set->nodes[i].refused, TURNED_OFF) != 0)
            report("     ! mods\\%s: %s", set->folders[i].name_utf8, set->nodes[i].refused);
    for (size_t k = 0; k < set->loaded; k++)
        if (empty_folder(&set->folders[set->order[k]]))
            report("     ! mods\\%s: %s", set->folders[set->order[k]].name_utf8, set->folders[set->order[k]].note);
}

/* Checks the game by its executable and finds this plugin's name; fills the folders. Returns -1 for another game. */
static int find_game(wchar_t *game_dir) {
    wchar_t plugin[PATH_LEN];
    HMODULE self = NULL;
    DWORD len = GetModuleFileNameW(NULL, game_dir, PATH_LEN);
    if (!len || len == PATH_LEN ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)(void *)find_game, &self) ||
        !(len = GetModuleFileNameW(self, plugin, PATH_LEN)) || len == PATH_LEN)
        return -1;
    wchar_t *name = wcsrchr(plugin, L'\\'), *dot = wcsrchr(plugin, L'.');
    if (!name) return -1;
    if (dot > name) *dot = 0;
    to_utf8(name + 1, manager_name, PATH_LEN);

    /* The executable lives in <game>\bin. */
    wchar_t *exe = wcsrchr(game_dir, L'\\');
    if (!exe) return -1;
    *exe++ = 0;
    if (_wcsicmp(exe, GAME_EXE) != 0) return -1;
    swprintf(sdk_dir, PATH_LEN, L"%ls\\%ls", game_dir, SDK_FOLDER);
    wchar_t *bin = wcsrchr(game_dir, L'\\');
    if (!bin) return -1;
    *bin = 0;
    return 0;
}

static void start(void) {
    wchar_t game_dir[PATH_LEN];
    if (find_game(game_dir)) {
        report_error("this game is not supported; the mod manager runs in Watch Dogs 2");
        return;
    }
    /* Programs inherit the game's environment. */
    SetEnvironmentVariableW(LAUNCH_GAME_DIR_VARIABLE, game_dir);

    wchar_t data_dir[PATH_LEN], log_path[PATH_LEN];
    swprintf(mods_dir, PATH_LEN, L"%ls\\mods", game_dir);
    swprintf(data_dir, PATH_LEN, L"%ls\\data_win64", game_dir);
    swprintf(slot_fat, PATH_LEN, L"%ls\\%ls.fat", data_dir, SLOT);
    swprintf(slot_dat, PATH_LEN, L"%ls\\%ls.dat", data_dir, SLOT);
    swprintf(marker, PATH_LEN, L"%ls\\%ls.modmanager", data_dir, SLOT);
    swprintf(log_path, PATH_LEN, L"%ls\\modmanager.log", mods_dir);

    if (!is_dir(data_dir)) {
        report_error("the data_win64 folder was not found next to the bin folder; "
                     "put the mod manager files into the game's bin folder");
        return;
    }
    CreateDirectoryW(mods_dir, NULL);
    log_file = _wfopen(log_path, L"w");
    SYSTEMTIME now;
    GetLocalTime(&now);
    report("%s %s - Watch Dogs 2 - %04u-%02u-%02u %02u:%02u:%02u", manager_name, WDMODMANAGER_VERSION, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    read_sdk_version();
    if (sdk_version[0])
        report("Wrenchcore SDK %s", sdk_version);
    else
        report("Wrenchcore SDK is not installed: mods with mod.json do not load.");
    report("");
    if (sdk_version[0]) {
        swprintf(log_path, PATH_LEN, L"%ls\\modmanager-bus.log", sdk_dir);
        bus_log_file = _wfopen(log_path, L"w");
    }

    /* Game scripts open mod files relative to the working folder, which depends on how the game was started:
       bin when started directly, the game folder otherwise. The game needs it as it is (EasyAntiCheat looks for
       its files there), so it is only recorded. */
    wchar_t working[PATH_LEN];
    char working_utf8[PATH_LEN];
    if (GetCurrentDirectoryW(PATH_LEN, working)) {
        to_utf8(working, working_utf8, PATH_LEN);
        bus_log("the game's working folder: %s", working_utf8);
    }

    if (adopt_foreign_slot()) {
        report_error("the existing archive in the mods' slot could not be moved into the mods folder");
        return;
    }

    /* The SDK's Lua bridge comes first, so a mod that replaces one of its files on purpose wins. */
    pair_list pairs = {0};
    wchar_t bridge[PATH_LEN], relative[PATH_LEN];
    char err[MANIFEST_REASON_LEN];
    swprintf(bridge, PATH_LEN, L"%ls\\game.fat", sdk_dir);
    swprintf(relative, PATH_LEN, L"bin\\%ls\\game.fat", SDK_FOLDER);
    if (exists(bridge) && add_pair(&pairs, bridge, relative, err, sizeof err))
        report("Wrenchcore SDK's game files do not load: %s", err);
    mod_set mods;
    scan_mods(&mods);
    collect_pairs(&mods, &pairs);
    report_mods(&mods);
    free_mods(&mods);
    report("");
    update_slot(&pairs);
    free(pairs.items);
    report("");
    /* Programs and the bus come with the SDK: without it no mod has a program to run and nothing turns a mod on or
       off in game, so no watcher starts. Watch Dogs 2 with the watcher's thread and no SDK closed 4 s after it
       started, under Wine, at 0x17b0159 in its own code (2026-11-30). */
    if (!sdk_version[0]) return;
    launch_programs();
    /* The log stays open: the watcher thread reports programs it starts later. The watcher runs before the bus is
       joined, since SetEnabled waits on it. */
    if (launch_watch(launch_programs)) {
        log_line("ERROR: mods cannot be turned on or off in game: their programs are not watched (Windows error %lu)",
                 GetLastError());
        return;
    }
    if (bus_start(&bus))
        log_line("ERROR: mods cannot talk to the game: wrenchcore-bus could not be joined (Windows error %lu)",
                 GetLastError());
    else
        bus_log("joining the bus");
}

/* Ultimate ASI Loader calls this at the game's entry point, before the engine opens any archive, so the slot is built
   before the game reads it. */
__declspec(dllexport) void InitializeASI(void) {
    static LONG started;
    if (!InterlockedExchange(&started, 1)) start();
}
