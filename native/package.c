/* package_read, which package.h declares:
     1. miniz reads the ZIP's central directory;
     2. every entry must be one of package.h's, once, and none a folder;
     3. mod.json is extracted; game.fat and game.dat must both be there or neither, and stored uncompressed;
     4. the place of each stored entry's bytes is read from its local header, which the central directory does not
        give: the bytes follow the header's 30 fixed bytes, its name and its extra field, whose length may differ
        from the central directory's copy. */

/* glibc declares fseeko under -std=c11 only for POSIX code; the host tests build this file on Linux too. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "native/package.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

#define LOCAL_HEADER_SIGNATURE 0x04034b50u
#define LOCAL_HEADER_SIZE 30
#define LOCAL_NAME_LEN_AT 26
#define LOCAL_EXTRA_LEN_AT 28

#ifdef _WIN32
#define package_seek _fseeki64
#else
#define package_seek fseeko
#endif

enum { MANIFEST, CODE, GAME_INDEX, GAME_DATA, ENTRIES };
static const char *const entry_names[ENTRIES] = {"mod.json", "mod.wasm", "game.fat", "game.dat"};

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return -1;
}

static uint32_t le(const uint8_t *p, int bytes) {
    uint32_t v = 0;
    for (int i = bytes - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/* Finds where the bytes of the stored entry st begin in f. */
static int data_offset(FILE *f, uint64_t size, const mz_zip_archive_file_stat *st, uint64_t *offset) {
    uint8_t h[LOCAL_HEADER_SIZE];
    if (package_seek(f, (int64_t)st->m_local_header_ofs, SEEK_SET) || fread(h, 1, sizeof h, f) != sizeof h ||
        le(h, 4) != LOCAL_HEADER_SIGNATURE)
        return -1;
    *offset = st->m_local_header_ofs + LOCAL_HEADER_SIZE + le(h + LOCAL_NAME_LEN_AT, 2) + le(h + LOCAL_EXTRA_LEN_AT, 2);
    return *offset > size || st->m_comp_size > size - *offset ? -1 : 0;
}

int package_read(FILE *f, uint64_t size, package *out, char *err, size_t errlen) {
    memset(out, 0, sizeof *out);
    mz_zip_archive zip;
    memset(&zip, 0, sizeof zip);
    if (package_seek(f, 0, SEEK_SET) || !mz_zip_reader_init_cfile(&zip, f, size, 0))
        return fail(err, errlen, "not a package: %s", mz_zip_get_error_string(mz_zip_get_last_error(&zip)));

    int rc = -1;
    mz_zip_archive_file_stat found[ENTRIES];
    int seen[ENTRIES] = {0};
    mz_uint count = mz_zip_reader_get_num_files(&zip);
    for (mz_uint i = 0; i < count; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st)) {
            fail(err, errlen, "not a package: entry %u cannot be read", i);
            goto done;
        }
        int which = 0;
        while (which < ENTRIES && strcmp(st.m_filename, entry_names[which]) != 0) which++;
        if (which == ENTRIES || st.m_is_directory) {
            fail(err, errlen, "%.100s: not part of a package, which holds only mod.json, mod.wasm, game.fat, game.dat",
                 st.m_filename);
            goto done;
        }
        if (seen[which]) {
            fail(err, errlen, "%s: in the package twice", entry_names[which]);
            goto done;
        }
        seen[which] = 1;
        found[which] = st;
    }

    if (!seen[MANIFEST]) {
        fail(err, errlen, "mod.json: missing");
        goto done;
    }
    if (seen[GAME_INDEX] != seen[GAME_DATA]) {
        fail(err, errlen, "game.fat, game.dat: one without the other; game files need both");
        goto done;
    }
    if (!seen[CODE] && !seen[GAME_INDEX]) {
        fail(err, errlen, "mod.wasm: missing, and no game files either; a package holds one or both");
        goto done;
    }
    if (seen[GAME_INDEX]) {
        for (int which = GAME_INDEX; which <= GAME_DATA; which++) {
            if (found[which].m_method != 0) {
                fail(err, errlen, "%s: compressed; game files are stored, so the mod manager reads them in place",
                     entry_names[which]);
                goto done;
            }
        }
        if (data_offset(f, size, &found[GAME_INDEX], &out->fat_offset) ||
            data_offset(f, size, &found[GAME_DATA], &out->dat_offset)) {
            fail(err, errlen, "not a package: the game files' entries are damaged");
            goto done;
        }
        out->fat_size = found[GAME_INDEX].m_comp_size;
        out->dat_size = found[GAME_DATA].m_comp_size;
        out->has_game = 1;
    }
    out->has_code = seen[CODE];

    size_t len = 0;
    char *text = mz_zip_reader_extract_to_heap(&zip, found[MANIFEST].m_file_index, &len, 0);
    char *manifest = text ? malloc(len + 1) : NULL;
    if (!manifest) {
        mz_free(text);
        fail(err, errlen, "mod.json: cannot be read");
        goto done;
    }
    memcpy(manifest, text, len);
    manifest[len] = 0;
    mz_free(text);
    out->manifest = manifest;
    rc = 0;
done:
    mz_zip_reader_end(&zip);
    if (rc) package_free(out);
    return rc;
}

void package_free(package *p) {
    free(p->manifest);
    memset(p, 0, sizeof *p);
}
