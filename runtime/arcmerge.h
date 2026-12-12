// Merging the same MT Framework archive (.arc) from several mods (romfs.c).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// `orig` is the game's own archive, `prev` the one a mod put in its place so far, `mod` another mod's. Writes to a
// cache file (path in `out`) `prev` with the entries `mod` changed against `orig` (or added); entries `mod` left as in
// `orig` keep `prev`'s. False when a file isn't an archive of the same format: the caller then replaces `prev`.
bool arc_merge(const char *orig, const char *prev, const char *mod, char *out, size_t outsz);

// True when mod is a partial copy of orig (it has at least one shared entry and omits at least one game entry).
// Reads only the ARC header and entry tables; it does not load compressed entry data.
// Returns 1 for partial, 0 for full/unrelated or incompatible-version archives, and -1 if inspection failed.
int arc_partial(const char *orig, const char *mod);
// Persist the partial-archive detection results gathered while building the RomFS overlay.
void arc_partial_cache_save(void);


// Persistent ARC inspection cache. Load before parallel overlay checks, save after all workers have joined.
// Returns 1 for partial, 0 for full/unrelated, and -1 if inspection failed.
typedef struct {
    const char *path;
    uint64_t size;
    int64_t mtime, ctime;
    uint64_t ctime_nsec, inode, device;
} ArcFile;
void arc_check_load(void);
int arc_partial_cached(const ArcFile *orig, const ArcFile *mod);
void arc_check_save(void);

// How many entries `a` and `b` (two mods' copies of the archive `orig`) both changed, differently: those can't be
// both kept. `name` gets the first one. -1 when a file isn't an archive of the same format.
int arc_overlap(const char *orig, const char *a, const char *b, char *name, size_t namesz);
