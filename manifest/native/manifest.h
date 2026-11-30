/* mod.json in C for the plugin, with the rules and messages of the Go package manifest, whose package comment lays
   out the fields; both pass manifest/testdata/manifests.json. Plain C11 on cJSON (include path: its folder), so the
   host tests it.

     manifest_parse       reads and checks one mod.json; the message is the first problem the Go package reports
     manifest_compatible  the SDK rule: same major, the mod's minor not above the SDK's
     mods_order           the load order of a mods folder:
                            1. mods sharing an id are refused, each naming the other's folder
                            2. a mod needing a mod that is missing or refused is refused, until nothing changes, so
                               a refusal runs down the chain
                            3. Kahn's algorithm places each mod after the mods it needs, taking the first ready mod in
                               the caller's order (folder names) each time
                            4. what is left is in a cycle or needs a mod in one, and is refused as a cycle */

#ifndef MANIFEST_H
#define MANIFEST_H

#include <stddef.h>

#define MANIFEST_ID_MAX 64
#define MANIFEST_REASON_LEN 256

typedef char manifest_id[MANIFEST_ID_MAX + 1];

typedef struct {
    manifest_id id;
    char *name;
    /* Each number has at most 9 digits. */
    char version[32];
    char sdk[24];
    manifest_id *dependencies;
    size_t dependency_count;
} manifest;

/* Reads the text of mod.json into out. Returns 0, or -1 with why in err; out needs manifest_free only on 0. */
int manifest_parse(const char *text, manifest *out, char *err, size_t errlen);
void manifest_free(manifest *m);

/* Returns 0 when Wrenchcore SDK sdk_version (MAJOR.MINOR.PATCH) runs a mod made for sdk (MAJOR.MINOR): the majors
   are equal and the mod's minor is not above the SDK's. Otherwise -1 with why in err. */
int manifest_compatible(const char *sdk, const char *sdk_version, char *err, size_t errlen);

typedef struct {
    /* The folder's name, for messages. */
    const char *folder;
    /* NULL for a folder without mod.json, or one whose mod.json could not be read. */
    const manifest *manifest;
    /* Why the mod does not load, empty while it does; a caller sets it for a mod.json it refused itself. */
    char refused[MANIFEST_REASON_LEN];
} mod_node;

/* Refuses the mods that share an id, need a mod that is missing or refused, or need themselves through others, then
   writes the indices of the rest to order (count of them at most) in load order: every mod after the mods it needs,
   otherwise in the order of mods, which callers sort by folder name. Returns how many it wrote. Ids compare without
   case. */
size_t mods_order(mod_node *mods, size_t count, size_t *order);

#endif
