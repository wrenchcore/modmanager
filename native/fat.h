#ifndef FAT_H
#define FAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* The .fat index of a Watch Dogs 2 archive on PC (layout from Gibbed.Disrupt): FAT5, table 11. The header holds the
   magic, the table version, the flags, the archive hash and its dependencies, then the entry count; 20-byte entries
   with a 64-bit name hash follow, then a u32 count of localized entries. The flags hold the platform (byte 0), the
   compression version (byte 1) and the name hash version (byte 2). */

#define FAT_MAGIC 0x46415435u
#define FAT_TABLE 11
#define FAT_PLATFORM_WIN64 1
#define FAT_COMPRESSION 6
#define FAT_NAME_HASH 70
#define FAT_PLATFORM_ANY 0
#define FAT_COMPRESSION_NONE 0
/* Community packers write all-zero flags; their name hashes still use the game's scheme. */
#define FAT_NAME_HASH_UNSET 0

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

/* Reads an index; an archive for another game or platform is refused with why in err. */
int fat_read(FILE *f, fat_archive *out, char *err, size_t errlen);
int fat_write(FILE *f, const fat_archive *a);
void fat_free(fat_archive *a);

/* Merges sources into one archive, written to out_fat and the empty out_dat; later sources win when several hold the
   same name hash. Returns 0 on success. */
int fat_merge(const fat_source *sources, size_t count, FILE *out_fat, FILE *out_dat, fat_merge_stats *stats, char *err,
              size_t errlen);

#endif
