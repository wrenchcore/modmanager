#ifndef FAT_H
#define FAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The .fat index of a Disrupt engine archive, as each game writes it on PC (layout from Gibbed.Disrupt):
   - FAT3, table 8 (Watch Dogs 1): magic, table version, flags, entry count, 16-byte entries with a 32-bit name
     hash, a u32 trailer.
   - FAT5, table 11 (Watch Dogs 2): the header adds the archive hash and its dependencies; 20-byte entries with a
     64-bit name hash; a u32 count of localized entries.
   - FAT5, table 13 (Watch Dogs: Legion): as table 11, but an entry whose offset or size does not fit its 20 bytes
     is written as all ones there, with its index into an extension table in the size word. The extension table
     follows the entries: a u32 count, then per entry hash u64, compressed size u32, uncompressed size u32, offset
     u64, scheme u32 (read from the game's patch.fat, whose .dat is larger than 2^34 bytes). The localized count
     follows it.
   The flags hold the platform (byte 0), the compression version (byte 1) and the name hash version (byte 2). */

#define FAT3_MAGIC 0x46415433u
#define FAT5_MAGIC 0x46415435u
#define FAT_PLATFORM_ANY 0
#define FAT_COMPRESSION_NONE 0
/* Community packers write all-zero flags; their name hashes still use the game's scheme. */
#define FAT_NAME_HASH_UNSET 0

/* The archive format of one game on PC. */
typedef struct {
    const char *game;
    uint32_t magic;
    uint32_t table;
    uint8_t platform;
    uint8_t compression;
    uint8_t name_hash;
} fat_format;

extern const fat_format fat_wd1, fat_wd2, fat_wdl;

typedef struct {
    uint64_t hash;
    uint64_t offset;
    uint32_t compressed_size;
    /* As stored: an entry without compression may hold 0. */
    uint32_t uncompressed_size;
    /* An index into the schemes of the archive's compression version. */
    uint8_t scheme;
} fat_entry;

typedef struct {
    uint32_t flags;
    uint64_t archive_hash;
    fat_entry *entries;
    uint32_t count;
} fat_archive;

typedef struct {
    const char *name;
    FILE *fat;
    FILE *dat;
} fat_source;

typedef struct {
    uint32_t entries;
    uint32_t overridden;
    /* Bytes written to the .dat. */
    uint64_t bytes;
} fat_merge_stats;

/* Reads an index in format; an archive for another game or platform is refused with why in err. */
int fat_read(FILE *f, const fat_format *format, fat_archive *out, char *err, size_t errlen);
int fat_write(FILE *f, const fat_format *format, const fat_archive *a);
void fat_free(fat_archive *a);

/* Merges sources into one archive in format; later sources win when several hold the same name hash. With base,
   out_dat already holds base's data: base's entries keep their offsets and lose to every source, and the sources'
   data is appended after the end of out_dat. Without base, out_dat starts empty. Returns 0 on success. */
int fat_merge(const fat_format *format, const fat_archive *base, const fat_source *sources, size_t count,
              FILE *out_fat, FILE *out_dat, fat_merge_stats *stats, char *err, size_t errlen);

#endif
