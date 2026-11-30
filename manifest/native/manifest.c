/* The functions manifest.h declares. cJSON keeps every field of an object, repeats included, so a field is checked
   only where no later one has its name, matching encoding/json's last-wins. The plugin gives one message where the Go
   package lists every problem, so it gives the Go package's first: an unknown name or a value of another type, the
   first by the byte order of the names, then the values in the order id, name, version, sdk, dependencies. Versions are read digit by digit into ints, at most 9 digits a number, so
   they compare as the Go package's do. */

#include "manifest/native/manifest.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define FIELDS "id, name, version, sdk, dependencies"

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return -1;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static int same_id(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int is_id(const char *s) {
    size_t len = strlen(s);
    if (len < 1 || len > MANIFEST_ID_MAX) return 0;
    for (; *s; s++) {
        char c = *s;
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '_' && c != '-')
            return 0;
    }
    return 1;
}

/* One number of a version: "0", or 1 to 9 digits without a leading zero. Returns what follows it, NULL when none. */
static const char *number(const char *s, int *out) {
    if (*s == '0') {
        *out = 0;
        return s + 1;
    }
    int n = 0, digits = 0;
    for (; *s >= '0' && *s <= '9'; s++) {
        if (++digits > 9) return NULL;
        n = n * 10 + (*s - '0');
    }
    *out = n;
    return digits ? s : NULL;
}

/* Reads s whole as parts numbers joined by dots. */
static int numbers(const char *s, int parts, int *out) {
    for (int i = 0; i < parts; i++) {
        if (i && *s++ != '.') return -1;
        s = number(s, &out[i]);
        if (!s) return -1;
    }
    return *s ? -1 : 0;
}

/* What is wrong with a field before its value is checked: an unknown name or a value of another type. */
static const char *field_problem(const cJSON *field) {
    const char *key = field->string;
    if (!strcmp(key, "id") || !strcmp(key, "name") || !strcmp(key, "version") || !strcmp(key, "sdk"))
        return cJSON_IsString(field) ? NULL : "must be a string";
    if (strcmp(key, "dependencies") != 0) return "unknown field; mod.json holds " FIELDS;
    if (!cJSON_IsArray(field)) return "must be an array of mod ids";
    for (const cJSON *item = field->child; item; item = item->next)
        if (!cJSON_IsString(item)) return "must be an array of mod ids";
    return NULL;
}

/* Whether a later field has the same name: a repeated field keeps its last value, as Go's encoding/json does. */
static int repeated_later(const cJSON *field) {
    for (const cJSON *later = field->next; later; later = later->next)
        if (strcmp(later->string, field->string) == 0) return 1;
    return 0;
}

static int read_fields(const cJSON *root, manifest *m, char *err, size_t errlen) {
    const cJSON *id = NULL, *name = NULL, *version = NULL, *sdk = NULL, *dependencies = NULL;
    /* The Go package reports the fields' problems in the byte order of their names, then the values' in the order
       below; the first of them is the message both give. */
    const cJSON *first = NULL;
    const char *problem = NULL;
    for (const cJSON *field = root->child; field; field = field->next) {
        if (repeated_later(field)) continue;
        const char *why = field_problem(field);
        if (why && (!first || strcmp(field->string, first->string) < 0)) first = field, problem = why;
        if (strcmp(field->string, "id") == 0)
            id = field;
        else if (strcmp(field->string, "name") == 0)
            name = field;
        else if (strcmp(field->string, "version") == 0)
            version = field;
        else if (strcmp(field->string, "sdk") == 0)
            sdk = field;
        else if (strcmp(field->string, "dependencies") == 0)
            dependencies = field;
    }
    if (first) return fail(err, errlen, "%s: %s", first->string, problem);
    int parts[3];
    if (!cJSON_IsString(id) || !is_id(id->valuestring))
        return fail(err, errlen, "id: must be 1 to 64 letters, digits, _ or -");
    strcpy(m->id, id->valuestring);
    if (!cJSON_IsString(name) || !name->valuestring[0]) return fail(err, errlen, "name: must not be empty");
    size_t name_len = strlen(name->valuestring) + 1;
    m->name = malloc(name_len);
    if (!m->name) return fail(err, errlen, "out of memory");
    memcpy(m->name, name->valuestring, name_len);
    if (!cJSON_IsString(version) || numbers(version->valuestring, 3, parts))
        return fail(err, errlen, "version: must be MAJOR.MINOR.PATCH, such as 1.0.0");
    strcpy(m->version, version->valuestring);
    if (!cJSON_IsString(sdk) || numbers(sdk->valuestring, 2, parts))
        return fail(err, errlen, "sdk: must be the MAJOR.MINOR of the SDK, such as 0.1");
    strcpy(m->sdk, sdk->valuestring);
    if (!dependencies) return 0;
    if (!cJSON_IsArray(dependencies)) return fail(err, errlen, "dependencies: must be an array of mod ids");
    int count = cJSON_GetArraySize(dependencies);
    m->dependencies = calloc(count ? (size_t)count : 1, sizeof *m->dependencies);
    if (!m->dependencies) return fail(err, errlen, "out of memory");
    for (const cJSON *item = dependencies->child; item; item = item->next) {
        if (!cJSON_IsString(item)) return fail(err, errlen, "dependencies: must be an array of mod ids");
        const char *dependency = item->valuestring;
        if (!is_id(dependency)) return fail(err, errlen, "dependencies: \"%.80s\" is not a mod id", dependency);
        if (same_id(dependency, m->id)) return fail(err, errlen, "dependencies: a mod cannot need itself");
        for (size_t i = 0; i < m->dependency_count; i++)
            if (same_id(dependency, m->dependencies[i]))
                return fail(err, errlen, "dependencies: %s is listed twice", dependency);
        strcpy(m->dependencies[m->dependency_count++], dependency);
    }
    return 0;
}

int manifest_parse(const char *text, manifest *out, char *err, size_t errlen) {
    memset(out, 0, sizeof *out);
    /* Windows editors may save mod.json with a UTF-8 byte order mark. */
    if (strncmp(text, "\xef\xbb\xbf", 3) == 0) text += 3;
    cJSON *root = cJSON_ParseWithOpts(text, NULL, 1);
    int rc = cJSON_IsObject(root) ? read_fields(root, out, err, errlen) : fail(err, errlen, "not a JSON object");
    cJSON_Delete(root);
    if (rc) manifest_free(out);
    return rc;
}

void manifest_free(manifest *m) {
    free(m->name);
    free(m->dependencies);
    m->name = NULL;
    m->dependencies = NULL;
    m->dependency_count = 0;
}

int manifest_compatible(const char *sdk, const char *sdk_version, char *err, size_t errlen) {
    int wanted[2], have[3];
    if (numbers(sdk_version, 3, have))
        return fail(err, errlen, "Wrenchcore SDK version %s is not MAJOR.MINOR.PATCH", sdk_version);
    if (numbers(sdk, 2, wanted)) return fail(err, errlen, "sdk: %s is not MAJOR.MINOR", sdk);
    if (wanted[0] != have[0] || wanted[1] > have[1])
        return fail(err, errlen,
                    "sdk: made for Wrenchcore SDK %s, which Wrenchcore SDK %s does not run; "
                    "it runs mods made for %d.0 to %d.%d",
                    sdk, sdk_version, have[0], have[0], have[1]);
    return 0;
}

static int loads(const mod_node *mod) { return !mod->refused[0]; }

/* The first mod with id that loads (loading 1) or is refused (loading 0); count when there is none. */
static size_t find(const mod_node *mods, size_t count, const char *id, int loading) {
    for (size_t i = 0; i < count; i++)
        if (mods[i].manifest && loads(&mods[i]) == loading && same_id(mods[i].manifest->id, id)) return i;
    return count;
}

static int ready(const mod_node *mods, size_t count, size_t i, const unsigned char *placed) {
    const manifest *m = mods[i].manifest;
    for (size_t d = 0; m && d < m->dependency_count; d++)
        if (!placed[find(mods, count, m->dependencies[d], 1)]) return 0;
    return 1;
}

size_t mods_order(mod_node *mods, size_t count, size_t *order) {
    /* One byte past the mods, so find's "none" indexes it. */
    unsigned char *mark = calloc(count + 1, 1);
    if (!mark) return 0;

    for (size_t i = 0; i < count; i++)
        for (size_t j = 0; mods[i].manifest && loads(&mods[i]) && j < count; j++)
            if (j != i && mods[j].manifest && loads(&mods[j]) && same_id(mods[i].manifest->id, mods[j].manifest->id)) {
                mark[i] = 1;
                break;
            }
    for (size_t i = 0; i < count; i++) {
        if (!mark[i]) continue;
        for (size_t j = 0; j < count; j++)
            if (j != i && mark[j] && same_id(mods[i].manifest->id, mods[j].manifest->id)) {
                snprintf(mods[i].refused, MANIFEST_REASON_LEN, "id %s is also used by the mod in %s",
                         mods[i].manifest->id, mods[j].folder);
                break;
            }
    }

    for (int changed = 1; changed;) {
        changed = 0;
        for (size_t i = 0; i < count; i++) {
            const manifest *m = mods[i].manifest;
            for (size_t d = 0; m && loads(&mods[i]) && d < m->dependency_count; d++) {
                const char *dependency = m->dependencies[d];
                if (find(mods, count, dependency, 1) < count) continue;
                snprintf(mods[i].refused, MANIFEST_REASON_LEN,
                         find(mods, count, dependency, 0) < count ? "needs %s, which was refused"
                                                                   : "needs %s, which is not installed",
                         dependency);
                changed = 1;
            }
        }
    }

    /* Kahn's algorithm, taking the first ready mod in the caller's order each time. */
    memset(mark, 0, count + 1);
    size_t written = 0;
    for (;;) {
        size_t next = count;
        for (size_t i = 0; i < count && next == count; i++)
            if (!mark[i] && loads(&mods[i]) && ready(mods, count, i, mark)) next = i;
        if (next == count) break;
        mark[next] = 1;
        order[written++] = next;
    }
    for (size_t i = 0; i < count; i++)
        if (!mark[i] && loads(&mods[i]))
            snprintf(mods[i].refused, MANIFEST_REASON_LEN, "its dependencies form a cycle");
    free(mark);
    return written;
}
