/* Tests of manifest/native, built for the host with AddressSanitizer and UndefinedBehaviorSanitizer by make test, so
   any read or write out of bounds fails the run. The shared cases come from the file named on the command line,
   manifest/testdata/manifests.json, which the Go package's tests read too; the folders of the load-order cases are
   made on the spot as mod.json texts:

     shared cases      each manifest gives exactly its case's error, none when valid; each sdk and SDK version pair
                       gives its compatibility error
     parse             a valid mod.json fills every field, dependencies included; an unknown field is named
     order             folders without dependencies keep their order; a mod loads after the mods it needs, ids
                       compared without case
     refusals          a missing dependency refuses the whole chain above it; two folders with one id, in any case,
                       refuse both; a cycle refuses its mods and a mod needing one of them; a mod the caller refused
                       stays out and refuses those needing it */

#include "manifest/native/manifest.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static int failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        }                                                               \
    } while (0)

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    char *text = malloc(size + 1);
    size_t n = fread(text, 1, size, f);
    text[n] = 0;
    fclose(f);
    return text;
}

/* The cases the Go package manifest's tests pass too. */
static void test_shared_cases(const char *path) {
    char *text = read_file(path);
    CHECK(text != NULL);
    if (!text) return;
    cJSON *cases = cJSON_Parse(text);
    free(text);
    CHECK(cases != NULL);
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(cases, "manifests")) {
        const char *about = cJSON_GetObjectItemCaseSensitive(item, "about")->valuestring;
        const cJSON *want = cJSON_GetObjectItemCaseSensitive(item, "error");
        const char *wanted = cJSON_IsString(want) ? want->valuestring : "";
        manifest m;
        char err[MANIFEST_REASON_LEN] = "";
        int rc = manifest_parse(cJSON_GetObjectItemCaseSensitive(item, "text")->valuestring, &m, err, sizeof err);
        if ((rc == 0) != !wanted[0] || strcmp(rc ? err : "", wanted) != 0) {
            fprintf(stderr, "%s: got \"%s\", want \"%s\"\n", about, rc ? err : "", wanted);
            failures++;
        }
        if (rc == 0) manifest_free(&m);
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(cases, "compatibility")) {
        const char *sdk = cJSON_GetObjectItemCaseSensitive(item, "sdk")->valuestring;
        const char *on = cJSON_GetObjectItemCaseSensitive(item, "on")->valuestring;
        const cJSON *want = cJSON_GetObjectItemCaseSensitive(item, "error");
        const char *wanted = cJSON_IsString(want) ? want->valuestring : "";
        char err[MANIFEST_REASON_LEN] = "";
        int rc = manifest_compatible(sdk, on, err, sizeof err);
        if (strcmp(rc ? err : "", wanted) != 0) {
            fprintf(stderr, "sdk %s on %s: got \"%s\", want \"%s\"\n", sdk, on, rc ? err : "", wanted);
            failures++;
        }
    }
    cJSON_Delete(cases);
}

static void test_parse_fills_fields(void) {
    manifest m;
    char err[MANIFEST_REASON_LEN];
    CHECK(manifest_parse("{\"id\": \"TrafficTweaks\", \"name\": \"Traffic Tweaks\", \"version\": \"1.2.0\", "
                         "\"sdk\": \"0.1\", \"dependencies\": [\"CityLights\", \"Other\"]}",
                         &m, err, sizeof err) == 0);
    CHECK(strcmp(m.id, "TrafficTweaks") == 0);
    CHECK(strcmp(m.name, "Traffic Tweaks") == 0);
    CHECK(strcmp(m.version, "1.2.0") == 0);
    CHECK(strcmp(m.sdk, "0.1") == 0);
    CHECK(m.dependency_count == 2);
    CHECK(strcmp(m.dependencies[1], "Other") == 0);
    manifest_free(&m);

    CHECK(manifest_parse("{\"id\": \"A\", \"name\": \"A\", \"version\": \"1.0.0\", \"sdk\": \"0.1\", \"x\": 1}", &m, err,
                         sizeof err) != 0);
    CHECK(strncmp(err, "x: unknown field", 16) == 0);
}

#define MAX_MODS 8

typedef struct {
    manifest manifests[MAX_MODS];
    mod_node nodes[MAX_MODS];
    size_t order[MAX_MODS];
    size_t count;
    size_t loaded;
} scene;

/* Adds a folder; id NULL makes it one without mod.json, deps is a space-separated list. */
static void add(scene *s, const char *folder, const char *id, const char *deps) {
    mod_node *node = &s->nodes[s->count];
    memset(node, 0, sizeof *node);
    node->folder = folder;
    if (id) {
        manifest *m = &s->manifests[s->count];
        char text[512];
        char list[256] = "";
        if (deps) {
            char copy[128];
            strcpy(copy, deps);
            for (char *dep = strtok(copy, " "); dep; dep = strtok(NULL, " ")) {
                strcat(list, list[0] ? ", \"" : "\"");
                strcat(list, dep);
                strcat(list, "\"");
            }
        }
        snprintf(text, sizeof text,
                 "{\"id\": \"%s\", \"name\": \"%s\", \"version\": \"1.0.0\", \"sdk\": \"0.1\", \"dependencies\": [%s]}",
                 id, id, list);
        char err[MANIFEST_REASON_LEN];
        CHECK(manifest_parse(text, m, err, sizeof err) == 0);
        node->manifest = m;
    }
    s->count++;
}

static void run(scene *s) { s->loaded = mods_order(s->nodes, s->count, s->order); }

static void finish(scene *s) {
    for (size_t i = 0; i < s->count; i++)
        if (s->nodes[i].manifest) manifest_free(&s->manifests[i]);
}

/* The folders in load order, space-separated. */
static const char *loaded(const scene *s) {
    static char out[256];
    out[0] = 0;
    for (size_t i = 0; i < s->loaded; i++) {
        if (i) strcat(out, " ");
        strcat(out, s->nodes[s->order[i]].folder);
    }
    return out;
}

static void test_order_keeps_folders_without_dependencies(void) {
    scene s = {0};
    add(&s, "a", "A", NULL);
    add(&s, "b", NULL, NULL);
    add(&s, "c", "C", NULL);
    run(&s);
    CHECK(strcmp(loaded(&s), "a b c") == 0);
    finish(&s);
}

static void test_dependencies_load_first(void) {
    scene s = {0};
    add(&s, "a", "A", "D");
    add(&s, "b", "B", NULL);
    add(&s, "c", NULL, NULL);
    add(&s, "d", "D", "b");
    run(&s);
    /* d needs B (ids compare without case), a needs D; b and c have no ties and keep their place. */
    CHECK(strcmp(loaded(&s), "b c d a") == 0);
    finish(&s);
}

static void test_missing_dependency_refuses_the_chain(void) {
    scene s = {0};
    add(&s, "a", "A", "Missing");
    add(&s, "b", "B", "A");
    add(&s, "c", "C", NULL);
    run(&s);
    CHECK(strcmp(loaded(&s), "c") == 0);
    CHECK(strcmp(s.nodes[0].refused, "needs Missing, which is not installed") == 0);
    CHECK(strcmp(s.nodes[1].refused, "needs A, which was refused") == 0);
    finish(&s);
}

static void test_duplicate_ids_refuse_both(void) {
    scene s = {0};
    add(&s, "a", "Same", NULL);
    add(&s, "b", "same", NULL);
    add(&s, "c", "C", NULL);
    run(&s);
    CHECK(strcmp(loaded(&s), "c") == 0);
    CHECK(strcmp(s.nodes[0].refused, "id Same is also used by the mod in b") == 0);
    CHECK(strcmp(s.nodes[1].refused, "id same is also used by the mod in a") == 0);
    finish(&s);
}

static void test_cycle_refuses_its_mods(void) {
    scene s = {0};
    add(&s, "a", "A", "B");
    add(&s, "b", "B", "A");
    add(&s, "c", "C", "A");
    add(&s, "d", "D", NULL);
    run(&s);
    CHECK(strcmp(loaded(&s), "d") == 0);
    CHECK(strcmp(s.nodes[0].refused, "its dependencies form a cycle") == 0);
    CHECK(strcmp(s.nodes[1].refused, "its dependencies form a cycle") == 0);
    CHECK(strcmp(s.nodes[2].refused, "its dependencies form a cycle") == 0);
    finish(&s);
}

static void test_mods_refused_by_the_caller_stay_out(void) {
    scene s = {0};
    add(&s, "a", "A", NULL);
    add(&s, "b", "B", "A");
    strcpy(s.nodes[0].refused, "sdk: made for Wrenchcore SDK 9.0");
    run(&s);
    CHECK(s.loaded == 0);
    CHECK(strcmp(s.nodes[1].refused, "needs A, which was refused") == 0);
    finish(&s);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: manifest_test <manifests.json>\n");
        return 2;
    }
    test_shared_cases(argv[1]);
    test_parse_fills_fields();
    test_order_keeps_folders_without_dependencies();
    test_dependencies_load_first();
    test_missing_dependency_refuses_the_chain();
    test_duplicate_ids_refuse_both();
    test_cycle_refuses_its_mods();
    test_mods_refused_by_the_caller_stay_out();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("manifest: all tests passed");
    return 0;
}
