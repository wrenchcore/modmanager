/* Tests of native/package.c, built for the host with AddressSanitizer and UndefinedBehaviorSanitizer by make test.
   Each package is written on the spot into a temporary file with miniz's writer:

     read       a package with mod.json, mod.wasm and stored game files gives mod.json's text, the code's presence,
                and offsets and sizes at which the file holds game.fat's and game.dat's bytes
     game only  a package of mod.json and game files reads, without code
     refused    an .exe beside mod.json, a package without mod.json, game.fat without game.dat, compressed game
                files, and a file that is no ZIP, each with the message that names the entry

   CHECK counts failures instead of stopping, so one run reports every broken case. */

#include "native/package.h"

#include <stdlib.h>
#include <string.h>

#include "miniz.h"

static int failures;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            failures++;                                                       \
        }                                                                     \
    } while (0)

#define MANIFEST "{\"id\": \"Test\", \"name\": \"Test\", \"version\": \"1.0.0\", \"sdk\": \"0.1\"}"

typedef struct {
    const char *name;
    const char *data;
    int stored;
} entry;

/* Writes a package of entries, in order, into a temporary file; its size goes to size. */
static FILE *write_package(const entry *entries, size_t count, uint64_t *size) {
    FILE *f = tmpfile();
    mz_zip_archive zip;
    memset(&zip, 0, sizeof zip);
    mz_zip_writer_init_cfile(&zip, f, 0);
    for (size_t i = 0; i < count; i++)
        mz_zip_writer_add_mem(&zip, entries[i].name, entries[i].data, strlen(entries[i].data),
                              entries[i].stored ? MZ_NO_COMPRESSION : MZ_DEFAULT_LEVEL);
    mz_zip_writer_finalize_archive(&zip);
    mz_zip_writer_end(&zip);
    fflush(f);
    fseek(f, 0, SEEK_END);
    *size = (uint64_t)ftell(f);
    return f;
}

/* Whether f holds text at offset. */
static int holds(FILE *f, uint64_t offset, uint64_t size, const char *text) {
    char buf[64] = {0};
    return size == strlen(text) && size < sizeof buf && fseek(f, (long)offset, SEEK_SET) == 0 &&
           fread(buf, 1, (size_t)size, f) == size && strcmp(buf, text) == 0;
}

static void test_read(void) {
    entry entries[] = {{"mod.json", MANIFEST, 0}, {"mod.wasm", "\0asm code", 0},
                       {"game.fat", "the index", 1}, {"game.dat", "the files", 1}};
    uint64_t size;
    FILE *f = write_package(entries, 4, &size);
    package p;
    char err[PACKAGE_REASON_LEN];
    CHECK(package_read(f, size, &p, err, sizeof err) == 0);
    CHECK(p.manifest && strcmp(p.manifest, MANIFEST) == 0);
    CHECK(p.has_code && p.has_game);
    CHECK(holds(f, p.fat_offset, p.fat_size, "the index"));
    CHECK(holds(f, p.dat_offset, p.dat_size, "the files"));
    package_free(&p);
    fclose(f);
}

static void test_game_only(void) {
    entry entries[] = {{"mod.json", MANIFEST, 0}, {"game.fat", "i", 1}, {"game.dat", "d", 1}};
    uint64_t size;
    FILE *f = write_package(entries, 3, &size);
    package p;
    char err[PACKAGE_REASON_LEN];
    CHECK(package_read(f, size, &p, err, sizeof err) == 0);
    CHECK(!p.has_code && p.has_game);
    package_free(&p);
    fclose(f);
}

static void refused(const entry *entries, size_t count, const char *want) {
    uint64_t size;
    FILE *f = write_package(entries, count, &size);
    package p;
    char err[PACKAGE_REASON_LEN] = "";
    CHECK(package_read(f, size, &p, err, sizeof err) != 0);
    if (strncmp(err, want, strlen(want)) != 0) {
        fprintf(stderr, "refused with \"%s\"; want \"%s\"\n", err, want);
        failures++;
    }
    CHECK(p.manifest == NULL);
    fclose(f);
}

static void test_refused(void) {
    refused((entry[]){{"mod.json", MANIFEST, 0}, {"trainer.exe", "MZ", 0}}, 2, "trainer.exe: not part of a package");
    refused((entry[]){{"mod.wasm", "code", 0}}, 1, "mod.json: missing");
    refused((entry[]){{"mod.json", MANIFEST, 0}, {"game.fat", "i", 1}}, 2, "game.fat, game.dat: one without");
    refused((entry[]){{"mod.json", MANIFEST, 0}, {"game.fat", "index index index", 0}, {"game.dat", "d", 1}}, 3,
            "game.fat: compressed");
    refused((entry[]){{"mod.json", MANIFEST, 0}}, 1, "mod.wasm: missing, and no game files");

    FILE *f = tmpfile();
    fputs("not a zip", f);
    package p;
    char err[PACKAGE_REASON_LEN] = "";
    CHECK(package_read(f, 9, &p, err, sizeof err) != 0 && strncmp(err, "not a package", 13) == 0);
    fclose(f);
}

int main(void) {
    test_read();
    test_game_only();
    test_refused();
    if (failures) {
        fprintf(stderr, "package: %d failed\n", failures);
        return 1;
    }
    puts("package: all tests passed");
    return 0;
}
