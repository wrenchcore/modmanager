#include "native/fat.h"

#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                           \
        }                                                                         \
    } while (0)

#define FLAGS (FAT_PLATFORM_WIN64 | FAT_COMPRESSION << 8 | (uint32_t)FAT_NAME_HASH << 16)

typedef struct {
    uint64_t hash;
    uint64_t offset;
    const char *data;
    uint8_t scheme;
} spec;

/* Writes each spec's bytes at its offset into dat and returns the index of them. */
static fat_archive make_archive(FILE *dat, const spec *specs, uint32_t n) {
    fat_entry *entries = calloc(n, sizeof *entries);
    for (uint32_t i = 0; i < n; i++) {
        size_t len = strlen(specs[i].data);
        fseek(dat, (long)specs[i].offset, SEEK_SET);
        fwrite(specs[i].data, 1, len, dat);
        entries[i] = (fat_entry){specs[i].hash, specs[i].offset, (uint32_t)len,
                                 specs[i].scheme ? (uint32_t)len * 2 : 0, specs[i].scheme};
    }
    return (fat_archive){FLAGS, 0x1234, entries, n};
}

static fat_source make_source(const char *name, const spec *specs, uint32_t n) {
    FILE *dat = tmpfile();
    fat_archive a = make_archive(dat, specs, n);
    FILE *fat = tmpfile();
    fat_write(fat, &a);
    rewind(fat);
    free(a.entries);
    return (fat_source){name, fat, dat};
}

static void close_source(fat_source s) {
    fclose(s.fat);
    fclose(s.dat);
}

static void read_back(FILE *dat, const fat_entry *e, char *out) {
    fseek(dat, (long)e->offset, SEEK_SET);
    size_t n = fread(out, 1, e->compressed_size, dat);
    out[n] = 0;
}

static void test_entry_bit_packing(void) {
    fat_entry in = {0xA012855CE105BD68ull, (1ull << 33) + 7, (1u << 30) - 1, 12345, 2};
    fat_archive a = {FLAGS, 42, &in, 1};
    FILE *f = tmpfile();
    CHECK(fat_write(f, &a) == 0);
    rewind(f);
    fat_archive out;
    char err[256];
    CHECK(fat_read(f, &out, err, sizeof err) == 0);
    CHECK(out.count == 1 && out.flags == a.flags && out.archive_hash == 42);
    if (out.count == 1) {
        CHECK(out.entries[0].hash == in.hash);
        CHECK(out.entries[0].offset == in.offset);
        CHECK(out.entries[0].compressed_size == in.compressed_size);
        CHECK(out.entries[0].uncompressed_size == in.uncompressed_size);
        CHECK(out.entries[0].scheme == in.scheme);
    }
    fat_free(&out);
    fclose(f);

    fat_entry too_far = {0x1, 1ull << 34, 1, 0, 0};
    fat_archive far = {FLAGS, 0, &too_far, 1};
    f = tmpfile();
    CHECK(fat_write(f, &far) != 0);
    fclose(f);
}

static void test_later_source_wins(void) {
    spec base[] = {{0x30, 0, "base-shared", 0}, {0x10, 16, "base-only", 1}};
    spec top[] = {{0x30, 0, "top-shared", 0}, {0x20, 32, "top-only", 0}};
    fat_source sources[] = {make_source("base", base, 2), make_source("top", top, 2)};

    FILE *out_fat = tmpfile(), *out_dat = tmpfile();
    fat_merge_stats stats;
    char err[256];
    CHECK(fat_merge(sources, 2, out_fat, out_dat, &stats, err, sizeof err) == 0);
    CHECK(stats.entries == 3 && stats.overridden == 1);

    rewind(out_fat);
    fat_archive merged;
    CHECK(fat_read(out_fat, &merged, err, sizeof err) == 0);
    CHECK(merged.count == 3);
    CHECK(merged.entries[0].hash == 0x10 && merged.entries[1].hash == 0x20 && merged.entries[2].hash == 0x30);

    char text[64];
    read_back(out_dat, &merged.entries[0], text);
    CHECK(strcmp(text, "base-only") == 0);
    CHECK(merged.entries[0].scheme == 1 && merged.entries[0].uncompressed_size == 18);
    read_back(out_dat, &merged.entries[1], text);
    CHECK(strcmp(text, "top-only") == 0);
    read_back(out_dat, &merged.entries[2], text);
    CHECK(strcmp(text, "top-shared") == 0);

    fat_free(&merged);
    fclose(out_fat);
    fclose(out_dat);
    close_source(sources[0]);
    close_source(sources[1]);
}

static void test_alignment_is_kept(void) {
    spec a[] = {{0x1, 0, "odd", 0}};
    spec b[] = {{0x2, 2048, "aligned", 0}};
    fat_source sources[] = {make_source("a", a, 1), make_source("b", b, 1)};
    FILE *out_fat = tmpfile(), *out_dat = tmpfile();
    fat_merge_stats stats;
    char err[256];
    CHECK(fat_merge(sources, 2, out_fat, out_dat, &stats, err, sizeof err) == 0);
    rewind(out_fat);
    fat_archive merged;
    CHECK(fat_read(out_fat, &merged, err, sizeof err) == 0);
    CHECK(merged.entries[1].hash == 0x2 && merged.entries[1].offset % 2048 == 0);
    fat_free(&merged);
    fclose(out_fat);
    fclose(out_dat);
    close_source(sources[0]);
    close_source(sources[1]);
}

static void test_uncompressed_pc_archive_is_accepted(uint32_t any_flags) {
    fat_entry e = {0x5, 0, 5, 0, 0};
    fat_archive a = {any_flags, 0, &e, 1};
    FILE *fat = tmpfile(), *dat = tmpfile();
    fat_write(fat, &a);
    fwrite("loose", 1, 5, dat);
    rewind(fat);
    fat_source source = {"any", fat, dat};
    FILE *out_fat = tmpfile(), *out_dat = tmpfile();
    fat_merge_stats stats;
    char err[256];
    CHECK(fat_merge(&source, 1, out_fat, out_dat, &stats, err, sizeof err) == 0);
    rewind(out_fat);
    fat_archive merged;
    CHECK(fat_read(out_fat, &merged, err, sizeof err) == 0);
    CHECK(merged.flags == FLAGS && merged.count == 1);
    fat_free(&merged);
    fclose(out_fat);
    fclose(out_dat);
    close_source(source);
}

static void test_missing_trailer_is_accepted(void) {
    fat_entry e = {0x7, 0, 4, 0, 0};
    fat_archive a = {0, UINT64_MAX, &e, 1};
    FILE *full = tmpfile();
    fat_write(full, &a);
    long size = ftell(full);
    rewind(full);
    char bytes[128];
    size_t n = fread(bytes, 1, (size_t)size - 4, full);
    FILE *f = tmpfile();
    fwrite(bytes, 1, n, f);
    rewind(f);

    fat_archive out;
    char err[256];
    CHECK(fat_read(f, &out, err, sizeof err) == 0);
    CHECK(out.count == 1 && out.entries[0].hash == 0x7);
    fat_free(&out);
    fclose(f);
    fclose(full);
}

static void test_rejects(void) {
    char err[256];
    fat_archive out;

    FILE *f = tmpfile();
    fwrite("not a fat file at all, padding.....", 1, 35, f);
    rewind(f);
    CHECK(fat_read(f, &out, err, sizeof err) != 0);
    fclose(f);

    fat_archive console = {3 | 9 << 8 | 70 << 16, 0, NULL, 0};
    f = tmpfile();
    fat_write(f, &console);
    rewind(f);
    CHECK(fat_read(f, &out, err, sizeof err) != 0);
    CHECK(strstr(err, "on PC") != NULL);
    fclose(f);

    /* Another game's index: FAT5 with table 13. */
    const uint8_t other_game[] = {'5', 'T', 'A', 'F', 13, 0, 0, 0, 1, 8, 70, 0, 0, 0, 0, 0,
                                  0,   0,   0,   0,   0,  0, 0, 0, 0, 0, 0,  0, 0, 0, 0, 0};
    f = tmpfile();
    fwrite(other_game, 1, sizeof other_game, f);
    rewind(f);
    CHECK(fat_read(f, &out, err, sizeof err) != 0);
    CHECK(strstr(err, "not a Watch Dogs 2 .fat file") != NULL);
    fclose(f);

    spec past_end[] = {{0x9, 0, "short", 0}};
    fat_source broken = make_source("broken", past_end, 1);
    fat_entry lying = {0x9, 0, 4096, 0, 0};
    fat_archive a = {FLAGS, 0, &lying, 1};
    rewind(broken.fat);
    fat_write(broken.fat, &a);
    rewind(broken.fat);
    FILE *out_fat = tmpfile(), *out_dat = tmpfile();
    fat_merge_stats stats;
    CHECK(fat_merge(&broken, 1, out_fat, out_dat, &stats, err, sizeof err) != 0);
    CHECK(strncmp(err, "broken: ", 8) == 0);
    fclose(out_fat);
    fclose(out_dat);
    close_source(broken);
}

int main(void) {
    test_entry_bit_packing();
    test_later_source_wins();
    test_alignment_is_kept();
    test_uncompressed_pc_archive_is_accepted(FAT_PLATFORM_ANY | FAT_COMPRESSION_NONE << 8 | 70 << 16);
    test_uncompressed_pc_archive_is_accepted(0);
    test_missing_trailer_is_accepted();
    test_rejects();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("fat: all tests passed");
    return 0;
}
