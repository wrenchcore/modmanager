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
/* The game's largest index, Legion's patch.fat, has 2.5 MB. */
#define MAX_INDEX (256u << 20)
#define EXTENSION_SIZE 28
/* Table 13 marks an entry kept in the extension table with all-ones offset and compressed size. */
#define EXTENDED_OFFSET ((1ull << 34) - 1)
#define EXTENDED_SIZE ((1u << 30) - 1)

const fat_format fat_wd1 = {"Watch Dogs", FAT3_MAGIC, 8, 4, 5, 50};
const fat_format fat_wd2 = {"Watch Dogs 2", FAT5_MAGIC, 11, 1, 6, 70};
const fat_format fat_wdl = {"Watch Dogs: Legion", FAT5_MAGIC, 13, 1, 8, 70};

/* How a table version lays out an entry: the 64-bit word of offset and compressed size sits at byte 8; the 32-bit
   word of uncompressed size and scheme follows a 32-bit hash or a 64-bit one. */
typedef struct {
    size_t size;
    int wide_hash;
    int scheme_bits;
    int size_bits;
} layout;

static layout layout_of(uint32_t table) {
    return table == 8 ? (layout){16, 0, 3, 29} : (layout){20, 1, 2, 30};
}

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

static uint32_t format_flags(const fat_format *format) {
    return format->platform | (uint32_t)format->compression << 8 | (uint32_t)format->name_hash << 16;
}

static const char *magic_name(uint32_t magic) {
    return magic == FAT3_MAGIC ? "FAT3" : magic == FAT5_MAGIC ? "FAT5" : "no FAT";
}

static int parse(const uint8_t *d, size_t size, const fat_format *format, fat_archive *out, char *err, size_t errlen) {
    if (size < 12) return fail(err, errlen, "truncated header");
    uint32_t magic = le32(d), table = le32(d + 4), flags = le32(d + 8);
    if (magic != format->magic || table != format->table)
        return fail(err, errlen, "not a %s .fat file (%s, table %u)", format->game, magic_name(magic), table);
    uint32_t platform = flags & 0xFF, compression = flags >> 8 & 0xFF, name_hash = flags >> 16 & 0xFF;
    if (flags >> 24 || (platform != FAT_PLATFORM_ANY && platform != format->platform) ||
        (compression != FAT_COMPRESSION_NONE && compression != format->compression) ||
        (name_hash != FAT_NAME_HASH_UNSET && name_hash != format->name_hash))
        return fail(err, errlen, "archive is not built for %s on PC (flags 0x%08X)", format->game, flags);
    out->flags = flags;
    out->archive_hash = UINT64_MAX;
    size_t at = 12;
    if (magic == FAT5_MAGIC) {
        if (size < 24) return fail(err, errlen, "truncated header");
        out->archive_hash = le64(d + 12);
        if (le32(d + 20)) return fail(err, errlen, "archive dependencies are not supported");
        at = 24;
    }
    if (size - at < 4) return fail(err, errlen, "truncated header");
    uint32_t count = le32(d + at);
    at += 4;
    layout l = layout_of(table);
    if ((size - at) / l.size < count) return fail(err, errlen, "entry count exceeds file size");
    const uint8_t *entries = d + at;
    at += (size_t)count * l.size;

    /* Game archives end with their trailer; community packers omit it. */
    const uint8_t *extension = NULL;
    uint32_t extended = 0;
    if (table == 13 && size - at >= 4) {
        extended = le32(d + at);
        at += 4;
        if ((size - at) / EXTENSION_SIZE < extended) return fail(err, errlen, "truncated extension table");
        extension = d + at;
        at += (size_t)extended * EXTENSION_SIZE;
    }
    if (size - at >= 4 && le32(d + at)) return fail(err, errlen, "localized archives are not supported");

    out->entries = count ? calloc(count, sizeof *out->entries) : NULL;
    if (count && !out->entries) return fail(err, errlen, "out of memory");
    out->count = count;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *p = entries + (size_t)i * l.size;
        uint64_t offset_word = le64(p + 8);
        uint32_t size_word = le32(p + (l.wide_hash ? 16 : 4));
        fat_entry *e = &out->entries[i];
        e->hash = l.wide_hash ? le64(p) : le32(p);
        e->offset = offset_word >> l.size_bits;
        e->compressed_size = (uint32_t)(offset_word & ((1ull << l.size_bits) - 1));
        e->uncompressed_size = size_word >> l.scheme_bits;
        e->scheme = (uint8_t)(size_word & ((1u << l.scheme_bits) - 1));
        if (table == 13 && e->offset == EXTENDED_OFFSET && e->compressed_size == EXTENDED_SIZE) {
            if (size_word >= extended) return fail(err, errlen, "entry %u points past the extension table", i);
            const uint8_t *x = extension + (size_t)size_word * EXTENSION_SIZE;
            uint32_t scheme = le32(x + 24);
            if (le64(x) != e->hash || scheme > 0xFF)
                return fail(err, errlen, "extension entry %u does not match its entry", size_word);
            e->compressed_size = le32(x + 8);
            e->uncompressed_size = le32(x + 12);
            e->offset = le64(x + 16);
            e->scheme = (uint8_t)scheme;
        }
        if (compression == FAT_COMPRESSION_NONE && e->scheme)
            return fail(err, errlen, "compressed entry in an archive declared uncompressed");
    }
    return 0;
}

int fat_read(FILE *f, const fat_format *format, fat_archive *out, char *err, size_t errlen) {
    memset(out, 0, sizeof *out);
    uint64_t size;
    if (file_size(f, &size)) return fail(err, errlen, "cannot read the file");
    if (size > MAX_INDEX) return fail(err, errlen, "index of %llu bytes is too large", (unsigned long long)size);
    uint8_t *data = malloc(size ? (size_t)size : 1);
    if (!data) return fail(err, errlen, "out of memory");
    int rc = fread(data, 1, (size_t)size, f) == size ? parse(data, (size_t)size, format, out, err, errlen)
                                                      : fail(err, errlen, "cannot read the file");
    free(data);
    if (rc) fat_free(out);
    return rc;
}

/* Whether table 13 keeps e in its extension table. */
static int extended(const fat_format *format, const fat_entry *e) {
    return format->table == 13 && (e->offset >= EXTENDED_OFFSET || e->compressed_size >= EXTENDED_SIZE ||
                                   e->uncompressed_size >= 1u << 30 || e->scheme > 3);
}

static int write_entry(FILE *f, const layout *l, uint64_t hash, uint64_t offset_word, uint32_t size_word) {
    if (l->wide_hash) return put64(f, hash) || put64(f, offset_word) || put32(f, size_word) ? -1 : 0;
    return put32(f, (uint32_t)hash) || put32(f, size_word) || put64(f, offset_word) ? -1 : 0;
}

int fat_write(FILE *f, const fat_format *format, const fat_archive *a) {
    if (put32(f, format->magic) || put32(f, format->table) || put32(f, a->flags)) return -1;
    if (format->magic == FAT5_MAGIC && (put64(f, a->archive_hash) || put32(f, 0))) return -1;
    if (put32(f, a->count)) return -1;
    layout l = layout_of(format->table);
    uint32_t extensions = 0;
    for (uint32_t i = 0; i < a->count; i++) {
        const fat_entry *e = &a->entries[i];
        uint64_t offset_word;
        uint32_t size_word;
        if (extended(format, e)) {
            offset_word = EXTENDED_OFFSET << l.size_bits | EXTENDED_SIZE;
            size_word = extensions++;
        } else {
            if (!l.wide_hash && e->hash >> 32) return -1;
            if (e->offset >> (64 - l.size_bits) || e->compressed_size >> l.size_bits ||
                e->uncompressed_size >> (32 - l.scheme_bits) || e->scheme >> l.scheme_bits)
                return -1;
            offset_word = e->offset << l.size_bits | e->compressed_size;
            size_word = e->uncompressed_size << l.scheme_bits | e->scheme;
        }
        if (write_entry(f, &l, e->hash, offset_word, size_word)) return -1;
    }
    if (format->table == 13) {
        if (put32(f, extensions)) return -1;
        for (uint32_t i = 0; i < a->count; i++) {
            const fat_entry *e = &a->entries[i];
            if (extended(format, e) && (put64(f, e->hash) || put32(f, e->compressed_size) ||
                                        put32(f, e->uncompressed_size) || put64(f, e->offset) || put32(f, e->scheme)))
                return -1;
        }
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

/* The largest offset an entry of format holds. */
static uint64_t max_offset(const fat_format *format) {
    if (format->table == 13) return UINT64_MAX;
    layout l = layout_of(format->table);
    return (1ull << (64 - l.size_bits)) - 1;
}

int fat_merge(const fat_format *format, const fat_archive *base, const fat_source *sources, size_t count,
              FILE *out_fat, FILE *out_dat, fat_merge_stats *stats, char *err, size_t errlen) {
    int rc = -1;
    /* With base, archive 0 is base, whose data stays where it is. */
    size_t first = base ? 1 : 0, n = first + count;
    fat_archive *archives = calloc(n ? n : 1, sizeof *archives);
    uint64_t *dat_sizes = calloc(n ? n : 1, sizeof *dat_sizes);
    ref *refs = NULL;
    uint8_t *buf = malloc(COPY_CHUNK);
    fat_archive merged = {.flags = format_flags(format), .archive_hash = base ? base->archive_hash : UINT64_MAX};
    memset(stats, 0, sizeof *stats);
    if (!archives || !dat_sizes || !buf) {
        fail(err, errlen, "out of memory");
        goto done;
    }

    int64_t end = fat_seek(out_dat, 0, SEEK_END) ? -1 : fat_tell(out_dat);
    if (end < 0) {
        fail(err, errlen, "cannot read the merged .dat file");
        goto done;
    }
    uint64_t start = (uint64_t)end;
    if (base) archives[0] = *base;
    size_t total = base ? base->count : 0;
    for (size_t s = 0; s < count; s++) {
        fat_archive *a = &archives[first + s];
        char reason[256];
        if (fat_read(sources[s].fat, format, a, reason, sizeof reason)) {
            fail(err, errlen, "%s: %s", sources[s].name, reason);
            goto done;
        }
        if (file_size(sources[s].dat, &dat_sizes[first + s])) {
            fail(err, errlen, "%s: cannot read the .dat file", sources[s].name);
            goto done;
        }
        for (uint32_t i = 0; i < a->count; i++) {
            const fat_entry *e = &a->entries[i];
            /* Written so a 64-bit offset from Legion's extension table cannot wrap past the check. */
            if (e->offset > dat_sizes[first + s] || e->compressed_size > dat_sizes[first + s] - e->offset) {
                fail(err, errlen, "%s: file %016llX points past the end of the .dat file", sources[s].name,
                     (unsigned long long)e->hash);
                goto done;
            }
        }
        total += a->count;
        if (!base) merged.archive_hash = a->archive_hash;
    }

    refs = malloc((total ? total : 1) * sizeof *refs);
    merged.entries = malloc((total ? total : 1) * sizeof *merged.entries);
    if (!refs || !merged.entries) {
        fail(err, errlen, "out of memory");
        goto done;
    }
    size_t r = 0;
    for (size_t s = 0; s < n; s++)
        for (uint32_t i = 0; i < archives[s].count; i++)
            refs[r++] = (ref){archives[s].entries[i].hash, archives[s].entries[i].offset, (uint32_t)s, i};
    qsort(refs, total, sizeof *refs, by_hash_then_priority);

    size_t winners = 0;
    for (size_t i = 0; i < total; i++)
        if (i + 1 == total || refs[i + 1].hash != refs[i].hash) refs[winners++] = refs[i];
    stats->overridden = (uint32_t)(total - winners);

    /* Copy in source order so each .dat is read front to back. */
    qsort(refs, winners, sizeof *refs, by_source_offset);
    uint64_t position = start;
    for (size_t i = 0; i < winners; i++) {
        fat_entry e = archives[refs[i].source].entries[refs[i].index];
        if (!(base && refs[i].source == 0)) {
            const fat_source *from = &sources[refs[i].source - first];
            uint64_t align = alignment_of(e.offset);
            uint64_t pad = (align - position % align) % align;
            if (position + pad > max_offset(format)) {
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
        }
        merged.entries[merged.count++] = e;
    }

    qsort(merged.entries, merged.count, sizeof *merged.entries, by_entry_hash);
    if (fat_write(out_fat, format, &merged) || fflush(out_fat) || fflush(out_dat)) {
        fail(err, errlen, "writing the merged archive failed");
        goto done;
    }
    stats->entries = merged.count;
    stats->bytes = position - start;
    rc = 0;

done:
    for (size_t s = first; archives && s < n; s++) fat_free(&archives[s]);
    free(archives);
    free(dat_sizes);
    free(refs);
    free(merged.entries);
    free(buf);
    return rc;
}
