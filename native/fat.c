/* glibc declares fseeko and ftello under -std=c11 only for POSIX code; the native tests build fat.c on Linux too. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "native/fat.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define fat_seek _fseeki64
#define fat_tell _ftelli64
#else
#define fat_seek fseeko
#define fat_tell ftello
#endif

#define MAX_ALIGNMENT 4096u
#define COPY_CHUNK (1u << 20)
#define MAX_INDEX (256u << 20)
#define HEADER_SIZE 24
#define ENTRY_SIZE 20
/* An entry packs the offset above a 30-bit compressed size in 64 bits, and the uncompressed size above a 2-bit
   scheme in 32. */
#define SIZE_BITS 30
#define SCHEME_BITS 2
#define MAX_OFFSET ((1ull << (64 - SIZE_BITS)) - 1)

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return -1;
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

static int put32(FILE *f, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    return fwrite(b, 1, 4, f) == 4 ? 0 : -1;
}

static int put64(FILE *f, uint64_t v) { return put32(f, (uint32_t)v) || put32(f, (uint32_t)(v >> 32)) ? -1 : 0; }

static int file_size(FILE *f, uint64_t *size) {
    if (fat_seek(f, 0, SEEK_END)) return -1;
    int64_t end = fat_tell(f);
    if (end < 0 || fat_seek(f, 0, SEEK_SET)) return -1;
    *size = (uint64_t)end;
    return 0;
}

static int parse(const uint8_t *d, size_t size, fat_archive *out, char *err, size_t errlen) {
    if (size < HEADER_SIZE + 4) return fail(err, errlen, "truncated header");
    uint32_t magic = le32(d), table = le32(d + 4), flags = le32(d + 8);
    if (magic != FAT_MAGIC || table != FAT_TABLE)
        return fail(err, errlen, "not a Watch Dogs 2 .fat file (%s, table %u)", magic == FAT_MAGIC ? "FAT5" : "no FAT5",
                    table);
    uint32_t platform = flags & 0xFF, compression = flags >> 8 & 0xFF, name_hash = flags >> 16 & 0xFF;
    if (flags >> 24 || (platform != FAT_PLATFORM_ANY && platform != FAT_PLATFORM_WIN64) ||
        (compression != FAT_COMPRESSION_NONE && compression != FAT_COMPRESSION) ||
        (name_hash != FAT_NAME_HASH_UNSET && name_hash != FAT_NAME_HASH))
        return fail(err, errlen, "archive is not built for Watch Dogs 2 on PC (flags 0x%08X)", flags);
    out->flags = flags;
    out->archive_hash = le64(d + 12);
    if (le32(d + 20)) return fail(err, errlen, "archive dependencies are not supported");
    uint32_t count = le32(d + HEADER_SIZE);
    size_t at = HEADER_SIZE + 4;
    if ((size - at) / ENTRY_SIZE < count) return fail(err, errlen, "entry count exceeds file size");
    const uint8_t *entries = d + at;
    at += (size_t)count * ENTRY_SIZE;
    /* Game archives end with their localized count; community packers omit it. */
    if (size - at >= 4 && le32(d + at)) return fail(err, errlen, "localized archives are not supported");

    out->entries = count ? calloc(count, sizeof *out->entries) : NULL;
    if (count && !out->entries) return fail(err, errlen, "out of memory");
    out->count = count;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *p = entries + (size_t)i * ENTRY_SIZE;
        uint64_t offset_word = le64(p + 8);
        uint32_t size_word = le32(p + 16);
        fat_entry *e = &out->entries[i];
        e->hash = le64(p);
        e->offset = offset_word >> SIZE_BITS;
        e->compressed_size = (uint32_t)(offset_word & ((1ull << SIZE_BITS) - 1));
        e->uncompressed_size = size_word >> SCHEME_BITS;
        e->scheme = (uint8_t)(size_word & ((1u << SCHEME_BITS) - 1));
        if (compression == FAT_COMPRESSION_NONE && e->scheme)
            return fail(err, errlen, "compressed entry in an archive declared uncompressed");
    }
    return 0;
}

int fat_read(FILE *f, fat_archive *out, char *err, size_t errlen) {
    memset(out, 0, sizeof *out);
    uint64_t size;
    if (file_size(f, &size)) return fail(err, errlen, "cannot read the file");
    if (size > MAX_INDEX) return fail(err, errlen, "index of %llu bytes is too large", (unsigned long long)size);
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data) return fail(err, errlen, "out of memory");
    int rc = fread(data, 1, (size_t)size, f) == size ? parse(data, (size_t)size, out, err, errlen)
                                                      : fail(err, errlen, "cannot read the file");
    free(data);
    if (rc) fat_free(out);
    return rc;
}

int fat_write(FILE *f, const fat_archive *a) {
    if (put32(f, FAT_MAGIC) || put32(f, FAT_TABLE) || put32(f, a->flags) || put64(f, a->archive_hash) || put32(f, 0) ||
        put32(f, a->count))
        return -1;
    for (uint32_t i = 0; i < a->count; i++) {
        const fat_entry *e = &a->entries[i];
        if (e->offset > MAX_OFFSET || e->compressed_size >> SIZE_BITS ||
            e->uncompressed_size >> (32 - SCHEME_BITS) || e->scheme >> SCHEME_BITS)
            return -1;
        if (put64(f, e->hash) || put64(f, e->offset << SIZE_BITS | e->compressed_size) ||
            put32(f, e->uncompressed_size << SCHEME_BITS | e->scheme))
            return -1;
    }
    return put32(f, 0);
}

void fat_free(fat_archive *a) {
    free(a->entries);
    a->entries = NULL;
    a->count = 0;
}

typedef struct {
    uint64_t hash;
    uint64_t offset;
    uint32_t source;
    uint32_t index;
} ref;

static int by_hash_then_priority(const void *pa, const void *pb) {
    const ref *a = pa, *b = pb;
    if (a->hash != b->hash) return a->hash < b->hash ? -1 : 1;
    if (a->source != b->source) return a->source < b->source ? -1 : 1;
    return a->index < b->index ? -1 : a->index > b->index;
}

static int by_source_offset(const void *pa, const void *pb) {
    const ref *a = pa, *b = pb;
    if (a->source != b->source) return a->source < b->source ? -1 : 1;
    return a->offset < b->offset ? -1 : a->offset > b->offset;
}

static int by_entry_hash(const void *pa, const void *pb) {
    const fat_entry *a = pa, *b = pb;
    return a->hash < b->hash ? -1 : a->hash > b->hash;
}

/* Keeps each entry at the alignment it had in its source, so engine reads that rely on it still line up. */
static uint64_t alignment_of(uint64_t offset) {
    uint64_t low = offset & (~offset + 1);
    return low == 0 || low > MAX_ALIGNMENT ? MAX_ALIGNMENT : low;
}

static int write_zeros(FILE *f, uint64_t n) {
    static const uint8_t zeros[MAX_ALIGNMENT];
    return fwrite(zeros, 1, (size_t)n, f) == n ? 0 : -1;
}

static int copy_range(FILE *from, uint64_t offset, uint64_t length, FILE *to, uint8_t *buf) {
    if (fat_seek(from, (int64_t)offset, SEEK_SET)) return -1;
    while (length) {
        size_t n = length < COPY_CHUNK ? (size_t)length : COPY_CHUNK;
        if (fread(buf, 1, n, from) != n || fwrite(buf, 1, n, to) != n) return -1;
        length -= n;
    }
    return 0;
}

int fat_merge(const fat_source *sources, size_t count, FILE *out_fat, FILE *out_dat, fat_merge_stats *stats, char *err,
              size_t errlen) {
    int rc = -1;
    fat_archive *archives = calloc(count ? count : 1, sizeof *archives);
    uint64_t *dat_sizes = calloc(count ? count : 1, sizeof *dat_sizes);
    ref *refs = NULL;
    uint8_t *buf = malloc(COPY_CHUNK);
    fat_archive merged = {
        .flags = FAT_PLATFORM_WIN64 | FAT_COMPRESSION << 8 | (uint32_t)FAT_NAME_HASH << 16,
        .archive_hash = UINT64_MAX,
    };
    memset(stats, 0, sizeof *stats);
    if (!archives || !dat_sizes || !buf) {
        fail(err, errlen, "out of memory");
        goto done;
    }

    size_t total = 0;
    for (size_t s = 0; s < count; s++) {
        fat_archive *a = &archives[s];
        char reason[256];
        if (fat_read(sources[s].fat, a, reason, sizeof reason)) {
            fail(err, errlen, "%s: %s", sources[s].name, reason);
            goto done;
        }
        if (file_size(sources[s].dat, &dat_sizes[s])) {
            fail(err, errlen, "%s: cannot read the .dat file", sources[s].name);
            goto done;
        }
        for (uint32_t i = 0; i < a->count; i++) {
            const fat_entry *e = &a->entries[i];
            if (e->offset > dat_sizes[s] || e->compressed_size > dat_sizes[s] - e->offset) {
                fail(err, errlen, "%s: file %016llX points past the end of the .dat file", sources[s].name,
                     (unsigned long long)e->hash);
                goto done;
            }
        }
        total += a->count;
        merged.archive_hash = a->archive_hash;
    }

    refs = malloc((total ? total : 1) * sizeof *refs);
    merged.entries = malloc((total ? total : 1) * sizeof *merged.entries);
    if (!refs || !merged.entries) {
        fail(err, errlen, "out of memory");
        goto done;
    }
    size_t r = 0;
    for (size_t s = 0; s < count; s++)
        for (uint32_t i = 0; i < archives[s].count; i++)
            refs[r++] = (ref){archives[s].entries[i].hash, archives[s].entries[i].offset, (uint32_t)s, i};
    qsort(refs, total, sizeof *refs, by_hash_then_priority);

    size_t winners = 0;
    for (size_t i = 0; i < total; i++)
        if (i + 1 == total || refs[i + 1].hash != refs[i].hash) refs[winners++] = refs[i];
    stats->overridden = (uint32_t)(total - winners);

    /* Copy in source order so each .dat is read front to back. */
    qsort(refs, winners, sizeof *refs, by_source_offset);
    uint64_t position = 0;
    for (size_t i = 0; i < winners; i++) {
        fat_entry e = archives[refs[i].source].entries[refs[i].index];
        const fat_source *from = &sources[refs[i].source];
        uint64_t align = alignment_of(e.offset);
        uint64_t pad = (align - position % align) % align;
        if (position + pad > MAX_OFFSET) {
            fail(err, errlen, "mods add up to more than the archive format holds");
            goto done;
        }
        if (write_zeros(out_dat, pad) || copy_range(from->dat, e.offset, e.compressed_size, out_dat, buf)) {
            fail(err, errlen, "%s: copying file %016llX failed", from->name, (unsigned long long)e.hash);
            goto done;
        }
        position += pad;
        e.offset = position;
        position += e.compressed_size;
        merged.entries[merged.count++] = e;
    }

    qsort(merged.entries, merged.count, sizeof *merged.entries, by_entry_hash);
    if (fat_write(out_fat, &merged) || fflush(out_fat) || fflush(out_dat)) {
        fail(err, errlen, "writing the merged archive failed");
        goto done;
    }
    stats->entries = merged.count;
    stats->bytes = position;
    rc = 0;

done:
    for (size_t s = 0; archives && s < count; s++) fat_free(&archives[s]);
    free(archives);
    free(dat_sizes);
    free(refs);
    free(merged.entries);
    free(buf);
    return rc;
}
