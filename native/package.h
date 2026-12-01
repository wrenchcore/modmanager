/* A mod's package, <name>.wcmod, read in C for the plugin: a ZIP (read with miniz, include path: its folder) of fixed
   entries, as the SDK's command wrenchcore wd2 mod build writes it. Plain C11 on a FILE, so the host tests it.

     entry      holds                                          stored
     mod.json   the manifest (manifest/native)                 any way the ZIP allows
     mod.wasm   the mod's code, which the SDK's host runs      any way the ZIP allows
     game.fat   the index of the mod's game files              uncompressed, so it is read in place
     game.dat   the game files the index points into           uncompressed, so it is read in place

   mod.json is always there; mod.wasm, the pair game.fat and game.dat, or both. Any other entry is refused, so a
   package carries nothing that runs outside WebAssembly. package_read checks the layout only; mod.json's rules are
   manifest_parse's, and whether mod.wasm is a module the host's. */

#ifndef PACKAGE_H
#define PACKAGE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* A package's file name ends so. */
#define PACKAGE_EXT ".wcmod"
#define PACKAGE_REASON_LEN 256

typedef struct {
    /* mod.json's text, NUL-terminated; package_free frees it. */
    char *manifest;
    int has_code;
    int has_game;
    /* Where game.fat and game.dat lie in the package's file, when has_game. */
    uint64_t fat_offset, fat_size;
    uint64_t dat_offset, dat_size;
} package;

/* Reads the package in f, size bytes from its start. Returns 0, or -1 with why in err. */
int package_read(FILE *f, uint64_t size, package *out, char *err, size_t errlen);
void package_free(package *p);

#endif
