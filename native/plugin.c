/* WDModManager.asi, the mod manager: a plugin Ultimate ASI Loader (dinput8.dll) loads into Watch Dogs 2, which builds
   the mods folder into one archive the game reads and serves the list of mods on the bus, from which the SDK's host
   runs the mods' code. Windows only; built for Watch Dogs 2 on PC and refusing any other executable.

   A mod is one of, anywhere under mods\ (scan_mods):
     package   <name>.wcmod (native/package.h): mod.json, the code mod.wasm, game files stored as game.fat and game.dat
     archives  a folder holding <name>.fat with <name>.dat, as mods not made with the SDK come; its folders are not
               searched further
   A folder holding neither .fat files nor mod.json is searched for more mods. A folder with mod.json and no .fat is a
   mod of the SDK before packages, whose program no longer runs: it is refused, as is every .exe of a mod.

   At launch, from InitializeASI at the game's entry point, before the engine opens an archive:
     1. find the game by bin\WatchDogs2.exe; open mods\modmanager.log
     2. read the SDK's version from the version resource of its plugin, bin\WD2WrenchcoreSDK.asi, without loading it;
        without it, packages with code are refused
     3. move a patch3 this manager did not write into mods\patch3_previous, where it loads as a mod
     4. scan the mods, sorted by their path: a ! in front of a file's or a folder's name, or a file disabled in an
        archives folder, turns the mods there off; each package's mod.json is checked (manifest/native), then
        mods_order refuses broken dependencies and orders the rest
     5. collect archives in load order, later wins: the SDK's bridge bin\WD2WrenchcoreSDK\game.fat first, then each
        package's game files, read in place inside it, or every <name>.fat with its <name>.dat of an archives folder
     6. build data_win64\patch3.fat and .dat from them with fat_merge (disrupt's native/fat.h), unless the
        fingerprint in patch3.modmanager, one line per archive, matches; with none, remove the slot
     7. with the SDK: scan again every second (launch_watch) and join the bus (bus_start), serving modmanager and
        publishing the mods on the topic modmanager whenever they change

   The game's files stay consistent if it stops at any step: the slot is written to .tmp files, the marker set to
   pending, the .dat swapped in, then the .fat; a failure after the .dat leaves no slot and the next launch builds it.
   Game files change only at a launch; a package's code may come, go and change while the game runs.

   The service, msgpack bodies as package service reads them:

     List        {}                                the mods as the last scan saw them (take_snapshot)
     SetEnabled  {"path": string, "enabled": bool}  switch_mod, then the mods once the next scan ran

   A mod is {"path" (from mods\, with \), "manifest" (left out without a readable mod.json), "enabled", "refused",
   "archive", "loaded", "code", "order", "stamp" (a package's last write time, 0 for a folder)}. The topic modmanager carries the same list. Logs: mods\modmanager.log for
   players, rewritten each launch; modmanager-bus.log in the SDK's folder for the bus's steps. */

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
#include "native/package.h"

#ifndef WDMODMANAGER_VERSION
#error "build with -DWDMODMANAGER_VERSION from VERSION"
#endif

#define PATH_LEN 1024
#define SDK_VERSION_LEN 32
#define FINGERPRINT_HEADER "wdmodmanager 2\n"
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
/* The topic the mods are published on whenever a scan finds them changed. */
#define TOPIC "modmanager"

/* A file or folder whose name starts with ! is off, with every mod inside; so is an archives folder holding
   DISABLED_FILE, which set_enabled writes to turn one off without renaming it. */
#define OFF_PREFIX L'!'
#define DISABLED_FILE L"disabled"
/* Why scan_mods refuses a mod that is off; the service reports such a mod as off, not refused. */
#define TURNED_OFF "turned off"

typedef struct {
    /* The index's and the .dat's file, the same one for a package, and where in it each lies. */
    wchar_t fat[PATH_LEN];
    wchar_t dat[PATH_LEN];
    uint64_t fat_offset, fat_size, dat_offset, dat_size;
    char name[PATH_LEN];
    char line[PATH_LEN + 128];
} mod_pair;

typedef struct {
    mod_pair *items;
    size_t count;
    size_t capacity;
} pair_list;

typedef enum { MOD_PACKAGE, MOD_ARCHIVES, MOD_BEFORE_PACKAGES } mod_kind;

/* One mod; manifest is filled when node.manifest points at it. */
typedef struct {
    /* From mods\, with \. */
    wchar_t path[PATH_LEN];
    char path_utf8[PATH_LEN];
    mod_kind kind;
    int off;
    int has_manifest;
    manifest manifest;
    /* A package's layout, from package_read. */
    int has_code, has_game;
    uint64_t fat_offset, fat_size, dat_offset, dat_size;
    /* The package file's last write time, so a package replaced under the same path changes the list. */
    uint64_t stamp;
    /* What collect_pairs found: the archives it took, and what the player should know about the mod. */
    size_t archives;
    char note[MANIFEST_REASON_LEN];
} mod_entry;

/* Every mod, sorted by path, and the indices of those that load, in load order. */
typedef struct {
    mod_entry *mods;
    mod_node *nodes;
    size_t *order;
    size_t count;
    size_t capacity;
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
/* The mods whose game files went into this launch's slot, by path. */
static wchar_t **loaded_mods;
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

/* Whether name really ends in ext: a pattern such as *.fat also matches the 8.3 short name of a file such as
   x.fatbak. */
static int ends_with(const wchar_t *name, const wchar_t *ext) {
    size_t len = wcslen(name), ext_len = wcslen(ext);
    return len >= ext_len && _wcsicmp(name + len - ext_len, ext) == 0;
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

/* Adds p, its files and spans filled, as one source named by relative in errors and the fingerprint, which holds each
   file's size and time. Returns 0, or -1 with why in err. */
static int add_pair(pair_list *pairs, mod_pair p, const wchar_t *relative, char *err, size_t errlen) {
    to_utf8(relative, p.name, PATH_LEN);
    uint64_t fat_size, fat_time, dat_size, dat_time;
    if (stat_file(p.fat, &fat_size, &fat_time) || stat_file(p.dat, &dat_size, &dat_time)) {
        snprintf(err, errlen, "%.200s cannot be read", p.name);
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

/* Adds fat and the .dat of the same name beside it, each a whole file. */
static int add_archive(pair_list *pairs, const wchar_t *fat, const wchar_t *relative, char *err, size_t errlen) {
    mod_pair p = {0};
    uint64_t time;
    wcscpy(p.fat, fat);
    wcscpy(p.dat, fat);
    wcscpy(p.dat + wcslen(p.dat) - 3, L"dat");
    if (stat_file(p.fat, &p.fat_size, &time) || stat_file(p.dat, &p.dat_size, &time)) {
        char name[PATH_LEN];
        to_utf8(relative, name, PATH_LEN);
        snprintf(err, errlen, "%.200s has no .dat file of the same name beside it", name);
        return -1;
    }
    return add_pair(pairs, p, relative, err, errlen);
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

/* What the last scan refused, one "<path>\t<reason>\n" each, so the scans the watcher runs every second log only a
   refusal that is new. The first scan's go into the launch's report instead. Turning a mod off is logged where it
   happens. */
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

/* Adds a mod at path, from mods\, unless memory runs out. */
static void add_mod(mod_set *set, const wchar_t *path, mod_kind kind, int off) {
    if (set->count == set->capacity) {
        size_t capacity = set->capacity ? set->capacity * 2 : 16;
        mod_entry *grown = realloc(set->mods, capacity * sizeof *set->mods);
        if (!grown) return;
        set->mods = grown;
        set->capacity = capacity;
    }
    mod_entry *mod = &set->mods[set->count++];
    memset(mod, 0, sizeof *mod);
    wcsncpy(mod->path, path, PATH_LEN - 1);
    to_utf8(mod->path, mod->path_utf8, PATH_LEN);
    mod->kind = kind;
    mod->off = off;
}

/* Whether the folder at full holds a <name>.fat. */
static int holds_archives(const wchar_t *full) {
    wchar_t **fats;
    size_t count = list_sorted(full, L"*.fat", 0, &fats);
    int found = 0;
    for (size_t i = 0; i < count && !found; i++) found = ends_with(fats[i], L".fat");
    free_names(fats, count);
    return found;
}

/* Finds the mods in mods\<relative>, which is off when off is set; relative is empty for mods\ itself. */
static void find_mods(mod_set *set, const wchar_t *relative, int off) {
    wchar_t dir[PATH_LEN];
    if (relative[0])
        swprintf(dir, PATH_LEN, L"%ls\\%ls", mods_dir, relative);
    else
        wcscpy(dir, mods_dir);

    wchar_t **names;
    size_t count = list_sorted(dir, L"*" PACKAGE_EXT, 0, &names);
    for (size_t i = 0; i < count; i++) {
        if (!ends_with(names[i], L"" PACKAGE_EXT)) continue;
        wchar_t path[PATH_LEN];
        swprintf(path, PATH_LEN, relative[0] ? L"%ls\\%ls" : L"%ls%ls", relative, names[i]);
        add_mod(set, path, MOD_PACKAGE, off || names[i][0] == OFF_PREFIX);
    }
    free_names(names, count);

    count = list_sorted(dir, L"*", 1, &names);
    for (size_t i = 0; i < count; i++) {
        wchar_t path[PATH_LEN], full[PATH_LEN], disabled[PATH_LEN], manifest_path[PATH_LEN];
        swprintf(path, PATH_LEN, relative[0] ? L"%ls\\%ls" : L"%ls%ls", relative, names[i]);
        swprintf(full, PATH_LEN, L"%ls\\%ls", dir, names[i]);
        swprintf(disabled, PATH_LEN, L"%ls\\%ls", full, DISABLED_FILE);
        swprintf(manifest_path, PATH_LEN, L"%ls\\mod.json", full);
        int folder_off = off || names[i][0] == OFF_PREFIX;
        if (holds_archives(full))
            add_mod(set, path, MOD_ARCHIVES, folder_off || exists(disabled));
        else if (exists(manifest_path))
            add_mod(set, path, MOD_BEFORE_PACKAGES, folder_off);
        else
            find_mods(set, path, folder_off);
    }
    free_names(names, count);
}

static int by_path(const void *a, const void *b) {
    return _wcsicmp(((const mod_entry *)a)->path, ((const mod_entry *)b)->path);
}

/* Reads the package of mod into it and sets why it does not load in node. */
static void read_package(mod_entry *mod, mod_node *node) {
    wchar_t full[PATH_LEN];
    swprintf(full, PATH_LEN, L"%ls\\%ls", mods_dir, mod->path);
    uint64_t size, time;
    FILE *f = stat_file(full, &size, &time) ? NULL : _wfopen(full, L"rb");
    package p;
    char err[MANIFEST_REASON_LEN];
    /* A mod turned off stays reported as off, whatever its package holds. */
    int off = node->refused[0] != 0;
    if (!f) {
        if (!off) snprintf(node->refused, MANIFEST_REASON_LEN, "the package cannot be read");
        return;
    }
    mod->stamp = time;
    int rc = package_read(f, size, &p, err, sizeof err);
    fclose(f);
    if (rc) {
        if (!off) snprintf(node->refused, MANIFEST_REASON_LEN, "%.200s", err);
        return;
    }
    mod->has_manifest = 1;
    mod->has_code = p.has_code;
    mod->has_game = p.has_game;
    mod->fat_offset = p.fat_offset;
    mod->fat_size = p.fat_size;
    mod->dat_offset = p.dat_offset;
    mod->dat_size = p.dat_size;
    if (manifest_parse(p.manifest, &mod->manifest, err, sizeof err)) {
        if (!off) snprintf(node->refused, MANIFEST_REASON_LEN, "mod.json: %.200s", err);
    } else {
        node->manifest = &mod->manifest;
        /* Game files alone need no SDK: only code runs on it. */
        if (off || !mod->has_code)
            ;
        else if (!sdk_version[0])
            snprintf(node->refused, MANIFEST_REASON_LEN, "needs Wrenchcore SDK %s, which is not installed",
                     mod->manifest.sdk);
        else if (manifest_compatible(mod->manifest.sdk, sdk_version, err, sizeof err))
            snprintf(node->refused, MANIFEST_REASON_LEN, "mod.json: %.200s", err);
    }
    package_free(&p);
}

/* Finds every mod under mods\, reads each package, refuses the mods that cannot load and orders the rest. */
static void scan_mods(mod_set *set) {
    *set = (mod_set){0};
    find_mods(set, L"", 0);
    if (set->count) qsort(set->mods, set->count, sizeof *set->mods, by_path);
    set->nodes = calloc(set->count + 1, sizeof *set->nodes);
    set->order = calloc(set->count + 1, sizeof *set->order);
    if (!set->nodes || !set->order) {
        log_line("ERROR: the mods folder could not be read: out of memory");
        set->count = 0;
        return;
    }
    for (size_t i = 0; i < set->count; i++) {
        mod_entry *mod = &set->mods[i];
        mod_node *node = &set->nodes[i];
        node->folder = mod->path_utf8;
        if (mod->off) snprintf(node->refused, MANIFEST_REASON_LEN, TURNED_OFF);
        if (mod->kind == MOD_PACKAGE)
            read_package(mod, node);
        else if (mod->kind == MOD_BEFORE_PACKAGES && !mod->off)
            snprintf(node->refused, MANIFEST_REASON_LEN,
                     "a mod of an older Wrenchcore SDK, a folder with mod.json; mods made with the SDK are .wcmod "
                     "packages now");
    }
    set->loaded = mods_order(set->nodes, set->count, set->order);
    report_refusals(set);
}

static void free_mods(mod_set *set) {
    for (size_t i = 0; i < set->count; i++)
        if (set->nodes[i].manifest) manifest_free(&set->mods[i].manifest);
    free(set->mods);
    free(set->nodes);
    free(set->order);
}

/* In load order, later wins: a package gives its game files, read inside it; an archives folder, such as a
   third-party archive mod or patch3_previous, gives every <name>.fat with a matching <name>.dat. */
static void collect_pairs(mod_set *set, pair_list *pairs) {
    for (size_t k = 0; k < set->loaded; k++) {
        mod_entry *mod = &set->mods[set->order[k]];
        wchar_t full[PATH_LEN];
        swprintf(full, PATH_LEN, L"%ls\\%ls", mods_dir, mod->path);
        size_t pairs_before = pairs->count;
        char err[MANIFEST_REASON_LEN];
        if (mod->kind == MOD_PACKAGE && mod->has_game) {
            mod_pair p = {0};
            wcscpy(p.fat, full);
            wcscpy(p.dat, full);
            p.fat_offset = mod->fat_offset;
            p.fat_size = mod->fat_size;
            p.dat_offset = mod->dat_offset;
            p.dat_size = mod->dat_size;
            if (add_pair(pairs, p, mod->path, err, sizeof err)) snprintf(mod->note, sizeof mod->note, "%s", err);
        } else if (mod->kind == MOD_ARCHIVES) {
            wchar_t **fats;
            size_t fat_count = list_sorted(full, L"*.fat", 0, &fats);
            wchar_t **programs;
            size_t program_count = list_sorted(full, L"*.exe", 0, &programs);
            free_names(programs, program_count);
            if (program_count)
                snprintf(mod->note, sizeof mod->note, "its .exe does not run: mods run only as .wcmod packages");
            for (size_t i = 0; i < fat_count; i++) {
                if (!ends_with(fats[i], L".fat")) continue;
                wchar_t fat[PATH_LEN], relative[PATH_LEN];
                swprintf(fat, PATH_LEN, L"%ls\\%ls", full, fats[i]);
                swprintf(relative, PATH_LEN, L"%ls\\%ls", mod->path, fats[i]);
                if (add_archive(pairs, fat, relative, err, sizeof err))
                    snprintf(mod->note, sizeof mod->note, "%s", err);
            }
            free_names(fats, fat_count);
        }
        mod->archives = pairs->count - pairs_before;
        if (pairs->count > pairs_before) {
            wchar_t **grown = realloc(loaded_mods, (loaded_count + 1) * sizeof *loaded_mods);
            wchar_t *path = grown ? _wcsdup(mod->path) : NULL;
            if (grown) loaded_mods = grown;
            if (path) loaded_mods[loaded_count++] = path;
        }
    }
}

static int archive_loaded(const wchar_t *path) {
    for (size_t i = 0; i < loaded_count; i++)
        if (_wcsicmp(loaded_mods[i], path) == 0) return 1;
    return 0;
}

/* Whether mod brings game files. */
static int has_archive(const mod_entry *mod) {
    return mod->kind == MOD_ARCHIVES || (mod->kind == MOD_PACKAGE && mod->has_game);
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

/* Replaces the snapshot with what set holds, as the list of service.Mod the service answers List with, and returns
   whether it changed. Runs on the starting thread once, then on the watcher's. */
static int take_snapshot(const mod_set *set) {
    size_t *position = calloc(set->count + 1, sizeof *position);
    if (!position) {
        log_line("ERROR: the list of mods could not be written: out of memory");
        return 0;
    }
    for (size_t k = 0; k < set->loaded; k++) position[set->order[k]] = k + 1;
    char *data = NULL;
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, &data, &size);
    mpack_start_array(&w, (uint32_t)set->count);
    for (size_t i = 0; i < set->count; i++) {
        const mod_entry *mod = &set->mods[i];
        const mod_node *node = &set->nodes[i];
        mpack_start_map(&w, node->manifest ? 9 : 8);
        mpack_write_cstr(&w, "path");
        mpack_write_cstr(&w, mod->path_utf8);
        if (node->manifest) {
            mpack_write_cstr(&w, "manifest");
            write_manifest(&w, node->manifest);
        }
        write_bool(&w, "enabled", !mod->off);
        mpack_write_cstr(&w, "refused");
        mpack_write_cstr(&w, strcmp(node->refused, TURNED_OFF) == 0 ? "" : node->refused);
        write_bool(&w, "archive", has_archive(mod));
        write_bool(&w, "loaded", archive_loaded(mod->path));
        write_bool(&w, "code", mod->has_code);
        mpack_write_cstr(&w, "stamp");
        mpack_write_u64(&w, mod->stamp);
        mpack_write_cstr(&w, "order");
        mpack_write_uint(&w, position[i]);
        mpack_finish_map(&w);
    }
    mpack_finish_array(&w);
    free(position);
    if (mpack_writer_destroy(&w) != mpack_ok) {
        log_line("ERROR: the list of mods could not be written");
        return 0;
    }
    AcquireSRWLockExclusive(&snapshot_lock);
    int changed = !snapshot || snapshot_len != size || memcmp(snapshot, data, size) != 0;
    free(snapshot);
    snapshot = data;
    snapshot_len = size;
    ReleaseSRWLockExclusive(&snapshot_lock);
    return changed;
}

/* Calls come in on several bus workers at once; one switch at a time, so two calls never rename the same mod. */
static SRWLOCK switch_lock = SRWLOCK_INIT;

/* Turns the mod at path off or on. A package is renamed with or without the ! in front of its name; an archives
   folder is turned off by its file disabled, which keeps its name, and on by removing that file and a ! in front of
   its name. A mod inside a folder that is off cannot be turned on by itself. */
static int switch_mod(const char *path_utf8, int on, char *err, size_t errlen) {
    wchar_t path[PATH_LEN];
    if (!path_utf8[0] || strstr(path_utf8, "..") || strpbrk(path_utf8, ":/") || path_utf8[0] == '\\' ||
        !MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, path, PATH_LEN)) {
        snprintf(err, errlen, "%.200s is not a mod of the mods folder", path_utf8);
        return -1;
    }
    wchar_t full[PATH_LEN];
    swprintf(full, PATH_LEN, L"%ls\\%ls", mods_dir, path);
    int package = ends_with(path, L"" PACKAGE_EXT);
    if (package ? !exists(full) || is_dir(full) : !is_dir(full)) {
        snprintf(err, errlen, "no mod at %.200s", path_utf8);
        return -1;
    }
    wchar_t *name = wcsrchr(path, L'\\');
    name = name ? name + 1 : path;
    for (const wchar_t *part = path; part < name; part = wcschr(part, L'\\') + 1) {
        if (on && *part == OFF_PREFIX) {
            snprintf(err, errlen, "cannot turn %.200s on: it lies in a folder turned off; turn that folder on",
                     path_utf8);
            return -1;
        }
    }

    wchar_t renamed[PATH_LEN];
    swprintf(renamed, PATH_LEN, L"%ls\\%.*ls%ls%ls", mods_dir, (int)(name - path), path,
             on ? L"" : L"!", name[0] == OFF_PREFIX ? name + 1 : name);
    int rename = package ? (on ? name[0] == OFF_PREFIX : name[0] != OFF_PREFIX) : on && name[0] == OFF_PREFIX;
    if (rename && !MoveFileW(full, renamed)) {
        snprintf(err, errlen, "cannot turn %.200s %s: renaming it failed (error %lu)", path_utf8, on ? "on" : "off",
                 GetLastError());
        return -1;
    }
    if (!package) {
        wchar_t disabled[PATH_LEN];
        swprintf(disabled, PATH_LEN, L"%ls\\%ls", rename ? renamed : full, DISABLED_FILE);
        if (on ? !DeleteFileW(disabled) && GetLastError() != ERROR_FILE_NOT_FOUND : write_text(disabled, "") != 0) {
            snprintf(err, errlen, "cannot turn %.200s %s (error %lu)", path_utf8, on ? "on" : "off", GetLastError());
            return -1;
        }
    }
    log_line("%s turned %s; its game files, if any, change at the next launch", path_utf8, on ? "on" : "off");
    return 0;
}

/* Switches a mod and returns once a scan that began after the switch ran. */
static int set_enabled(const char *path_utf8, int on, char *err, size_t errlen) {
    AcquireSRWLockExclusive(&switch_lock);
    int rc = switch_mod(path_utf8, on, err, errlen);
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
   {"path", "enabled"}; both answer the mods as List does. */
static int serve_modmanager(const char *caller, const char *method, mpack_node_t args, mpack_writer_t *result,
                            char *err, size_t errlen) {
    (void)caller;
    if (strcmp(method, "SetEnabled") == 0) {
        char path[PATH_LEN];
        mpack_node_t name = mpack_node_map_cstr_optional(args, "path");
        mpack_node_t on = mpack_node_map_cstr_optional(args, "enabled");
        if (mpack_node_type(name) != mpack_type_str || mpack_node_type(on) != mpack_type_bool) {
            snprintf(err, errlen, "SetEnabled takes a string path and a bool enabled");
            return -1;
        }
        mpack_node_copy_utf8_cstr(name, path, sizeof path);
        if (set_enabled(path, mpack_node_bool(on), err, errlen)) return -1;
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
        const mod_pair *p = &pairs->items[i];
        sources[i].name = p->name;
        sources[i].fat = (fat_span){_wfopen(p->fat, L"rb"), p->fat_offset, p->fat_size};
        sources[i].dat = (fat_span){_wfopen(p->dat, L"rb"), p->dat_offset, p->dat_size};
        if (!sources[i].fat.file || !sources[i].dat.file) {
            snprintf(err, errlen, "%s: cannot open the file", p->name);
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
        if (sources[i].fat.file) fclose(sources[i].fat.file);
        if (sources[i].dat.file) fclose(sources[i].dat.file);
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

/* Scans the mods and publishes them when they changed. Runs on the watcher's thread every second, and when
   SetEnabled asks. */
static void rescan(void) {
    mod_set set;
    scan_mods(&set);
    int changed = take_snapshot(&set);
    free_mods(&set);
    if (!changed) return;
    AcquireSRWLockShared(&snapshot_lock);
    bus_publish(TOPIC, snapshot, snapshot_len);
    ReleaseSRWLockShared(&snapshot_lock);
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

static const char *display_name(const mod_entry *mod, const mod_node *node) {
    return node->manifest ? node->manifest->name : mod->path_utf8;
}

/* The launch's report of the mods: what loads, in which order and with what, what is off, and why the rest is not
   loaded. */
static void report_mods(const mod_set *set) {
    size_t off = 0, refused = 0;
    for (size_t i = 0; i < set->count; i++) {
        if (strcmp(set->nodes[i].refused, TURNED_OFF) == 0)
            off++;
        else if (set->nodes[i].refused[0])
            refused++;
    }
    report("Mods: %zu loaded, %zu turned off, %zu not loaded", set->loaded, off, refused);
    if (!set->count) {
        report("  The mods folder holds no mods: put each .wcmod anywhere inside it, and each mod of .fat archives "
               "into a folder of its own.");
        return;
    }
    if (set->loaded) report("  Loaded, in this order; where two mods change the same file, the later one wins:");
    for (size_t k = 0; k < set->loaded; k++) {
        const mod_entry *mod = &set->mods[set->order[k]];
        const mod_node *node = &set->nodes[set->order[k]];
        char what[128];
        if (mod->kind == MOD_PACKAGE)
            snprintf(what, sizeof what, "%s%s%s", mod->manifest.version, mod->has_game ? ", game files" : "",
                     mod->has_code ? ", code" : "");
        else
            snprintf(what, sizeof what, "%zu archive%s", mod->archives, mod->archives == 1 ? "" : "s");
        report("  %3zu. %-30s %-28s mods\\%s%s%s", k + 1, display_name(mod, node), what, mod->path_utf8,
               mod->note[0] ? " - " : "", mod->note);
    }
    if (off)
        report("  Turned off; to turn one on, remove the ! at the start of its name or of its folder's, or the file "
               "named disabled in its folder:");
    for (size_t i = 0; i < set->count; i++)
        if (strcmp(set->nodes[i].refused, TURNED_OFF) == 0)
            report("     - %-30s mods\\%s", display_name(&set->mods[i], &set->nodes[i]), set->mods[i].path_utf8);
    if (refused) report("  Not loaded:");
    for (size_t i = 0; i < set->count; i++)
        if (set->nodes[i].refused[0] && strcmp(set->nodes[i].refused, TURNED_OFF) != 0)
            report("     ! mods\\%s: %s", set->mods[i].path_utf8, set->nodes[i].refused);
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
        report("Wrenchcore SDK is not installed: mods with code do not load.");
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
    if (exists(bridge) && add_archive(&pairs, bridge, relative, err, sizeof err))
        report("Wrenchcore SDK's game files do not load: %s", err);
    mod_set mods;
    scan_mods(&mods);
    collect_pairs(&mods, &pairs);
    report_mods(&mods);
    take_snapshot(&mods);
    free_mods(&mods);
    report("");
    update_slot(&pairs);
    free(pairs.items);
    report("");
    /* The watcher and the bus come with the SDK: without it no mod's code runs and nothing turns a mod on or off in
       game. Watch Dogs 2 with the watcher's thread and no SDK closed 4 s after it started, under Wine, at 0x17b0159
       in its own code (2026-11-30). */
    if (!sdk_version[0]) return;
    /* The watcher runs before the bus is joined, since SetEnabled waits on it. */
    if (launch_watch(rescan)) {
        log_line("ERROR: mods cannot be turned on or off in game: the mods folder is not watched (Windows error %lu)",
                 GetLastError());
        return;
    }
    if (bus_start(&bus))
        log_line("ERROR: mods cannot run: wrenchcore-bus could not be joined (Windows error %lu)", GetLastError());
    else
        bus_log("joining the bus");
}

/* Ultimate ASI Loader calls this at the game's entry point, before the engine opens any archive, so the slot is built
   before the game reads it. */
__declspec(dllexport) void InitializeASI(void) {
    static LONG started;
    if (!InterlockedExchange(&started, 1)) start();
}
