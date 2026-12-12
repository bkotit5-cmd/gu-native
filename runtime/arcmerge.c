// Merging the same MT Framework archive (.arc) from several mods (arcmerge.h).
//
// Mods often ship a whole archive (resident_eng.arc) for a few changed textures, so the last mod in load order
// replaces the others' changes with its untouched copy of the game's. Archive: "ARC\0", u16 version, u16 count, u32
// padding, then per file 80 bytes (char name[64], u32 type, u32 compressed size, u32 size + flags, u32 offset) and the
// compressed data. An entry is told as changed from the game's by its bytes as stored, so nothing is decompressed.
#include "arcmerge.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "rt.h"
#include "diag.h"

#define HEAD 12u
#define ENTRY 80u
#define ALIGN 0x8000u

typedef struct {
    char name[65];
    uint32_t type, csize, sf;
    const uint8_t *blob;
} Ent;

typedef struct {
    uint8_t *buf;
    long len;
    uint16_t version;
    int n;
    Ent *e;
} Arc;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }

// table_only reads just the header and entry table; partial-archive detection never needs texture data.
static bool arc_open(Arc *a, const char *path, bool table_only) {
    memset(a, 0, sizeof *a);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0 || (a->len = ftell(f)) < (long)HEAD ||
        fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    uint8_t head[HEAD];
    if (fread(head, 1, HEAD, f) != HEAD || memcmp(head, "ARC", 4)) {
        fclose(f);
        return false;
    }
    a->version = (uint16_t)(head[4] | head[5] << 8);
    a->n = head[6] | head[7] << 8;
    long table = (long)(HEAD + (uint32_t)a->n * ENTRY);
    long keep = table_only ? table : a->len;
    if (table > a->len || keep < (long)HEAD || !(a->buf = malloc((size_t)keep))) {
        fclose(f);
        return false;
    }
    memcpy(a->buf, head, HEAD);
    bool ok = fread(a->buf + HEAD, 1, (size_t)keep - HEAD, f) == (size_t)keep - HEAD;
    fclose(f);
    if (!ok || !(a->e = calloc((size_t)a->n + 1, sizeof *a->e))) return false;
    for (int i = 0; i < a->n; i++) {
        const uint8_t *p = a->buf + HEAD + (uint32_t)i * ENTRY;
        memcpy(a->e[i].name, p, 64);
        a->e[i].type = rd32(p + 64), a->e[i].csize = rd32(p + 68), a->e[i].sf = rd32(p + 72);
        uint32_t off = rd32(p + 76);
        if ((uint64_t)off + a->e[i].csize > (uint64_t)a->len) return false;
        if (!table_only) a->e[i].blob = a->buf + off;
    }
    return true;
}

static void arc_free(Arc *a) { free(a->buf), free(a->e); }

// An entry is its name and type: most archives hold several files of one name (a model, its material, its textures;
// a sound bank and its requests)
static Ent *arc_find(Arc *a, const char *name, uint32_t type) {
    for (int i = 0; i < a->n; i++)
        if (a->e[i].type == type && !strcmp(a->e[i].name, name)) return &a->e[i];
    return NULL;
}

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    for (const uint8_t *q = p; n--; q++) h = (h ^ *q) * 1099511628211ull;
    return h;
}

static bool partial_cache_key(const char *orig, const char *mod, uint64_t *key);
static void partial_cache_load(void);
static int partial_cache_find(uint64_t key);
static void partial_cache_add(uint64_t key, bool partial);

static bool same(const Ent *a, const Ent *b) {
    return a->type == b->type && a->csize == b->csize && a->sf == b->sf && !memcmp(a->blob, b->blob, a->csize);
}

// 1: the mod contains only some of the game's entries; 0: a full/unrelated archive or incompatible version.
// Only entry tables are read, not the (often very large) compressed texture data.
int arc_partial(const char *orig, const char *mod) {
    uint64_t key = 0;
    bool keyed = partial_cache_key(orig, mod, &key);
    if (keyed) {
        partial_cache_load();
        int cached = partial_cache_find(key);
        if (cached >= 0) return cached;
    }

    Arc o = {0}, m = {0};
    int shared = 0, lacks = 0;
    bool valid = arc_open(&o, orig, true) && arc_open(&m, mod, true);
    if (!valid) {
        arc_free(&o), arc_free(&m);
        return -1;  // do not treat an unreadable archive as a full replacement
    }
    if (o.version == m.version) {
        for (int i = 0; i < o.n; i++) {
            if (arc_find(&m, o.e[i].name, o.e[i].type)) shared++;
            else lacks++;
        }
    }
    int partial = shared && lacks;
    arc_free(&o), arc_free(&m);
    if (keyed) partial_cache_add(key, partial != 0);
    return partial;
}


// Partial-archive checks are keyed by both files' paths, sizes and modification times.
// The cache avoids reopening thousands of ARC tables on every game start.
typedef struct { uint64_t key; uint8_t partial; } PartialCacheEntry;
static PartialCacheEntry *partial_old, *partial_new;
static size_t partial_old_n, partial_new_n, partial_new_cap;
static bool partial_cache_loaded;
#define PARTIAL_CACHE_FILE "cache/partial_arc_check.bin"
#define PARTIAL_CACHE_MAGIC "PARTARC1"
#define PARTIAL_CACHE_MAX 500000u

static int partial_cache_cmp(const void *a, const void *b) {
    uint64_t x = ((const PartialCacheEntry *)a)->key;
    uint64_t y = ((const PartialCacheEntry *)b)->key;
    return x < y ? -1 : x > y;
}

static bool partial_cache_key(const char *orig, const char *mod, uint64_t *key) {
    struct stat o, m;
    if (stat(orig, &o) || stat(mod, &m)) return false;
    int64_t meta[4] = {(int64_t)o.st_size, (int64_t)o.st_mtime, (int64_t)m.st_size, (int64_t)m.st_mtime};
    uint64_t h = fnv(14695981039346656037ull, "partial1", 8);
    h = fnv(h, orig, strlen(orig) + 1);
    h = fnv(h, mod, strlen(mod) + 1);
    *key = fnv(h, meta, sizeof meta);
    return true;
}

static void partial_cache_load(void) {
    if (partial_cache_loaded) return;
    partial_cache_loaded = true;
    FILE *f = fopen(PARTIAL_CACHE_FILE, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return; }
    long len = ftell(f);
    if (len < 8 || ((size_t)len - 8) % 9 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return; }
    char magic[8];
    if (fread(magic, 1, sizeof magic, f) != sizeof magic || memcmp(magic, PARTIAL_CACHE_MAGIC, sizeof magic)) {
        fclose(f);
        return;
    }
    size_t n = ((size_t)len - 8) / 9;
    if (n > PARTIAL_CACHE_MAX) { fclose(f); return; }
    PartialCacheEntry *entries = calloc(n ? n : 1, sizeof *entries);
    if (!entries) { fclose(f); return; }
    bool ok = true;
    for (size_t i = 0; i < n; i++) {
        uint8_t record[9];
        if (fread(record, 1, sizeof record, f) != sizeof record) { ok = false; break; }
        memcpy(&entries[i].key, record, 8);
        entries[i].partial = record[8] != 0;
    }
    fclose(f);
    if (!ok) { free(entries); return; }
    qsort(entries, n, sizeof *entries, partial_cache_cmp);
    partial_old = entries;
    partial_old_n = n;
}

static int partial_cache_find(uint64_t key) {
    size_t lo = 0, hi = partial_old_n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (partial_old[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < partial_old_n && partial_old[lo].key == key) return partial_old[lo].partial;
    for (size_t i = partial_new_n; i > 0; i--)
        if (partial_new[i - 1].key == key) return partial_new[i - 1].partial;
    return -1;
}

static void partial_cache_add(uint64_t key, bool partial) {
    if (partial_new_n == partial_new_cap) {
        size_t cap = partial_new_cap ? partial_new_cap * 2 : 256;
        PartialCacheEntry *p = realloc(partial_new, cap * sizeof *p);
        if (!p) return;
        partial_new = p, partial_new_cap = cap;
    }
    partial_new[partial_new_n++] = (PartialCacheEntry){key, partial ? 1 : 0};
}

void arc_partial_cache_save(void) {
    if (!partial_new_n) return;
    size_t keep_old = partial_old_n;
    if (partial_new_n >= PARTIAL_CACHE_MAX) keep_old = 0;
    else if (partial_new_n + keep_old > PARTIAL_CACHE_MAX) keep_old = PARTIAL_CACHE_MAX - partial_new_n;
    size_t n = partial_new_n + keep_old;
    PartialCacheEntry *all = malloc(n * sizeof *all);
    if (!all) return;
    memcpy(all, partial_new, partial_new_n * sizeof *all);
    if (keep_old) memcpy(all + partial_new_n, partial_old, keep_old * sizeof *all);
    qsort(all, n, sizeof *all, partial_cache_cmp);
    size_t unique = 0;
    for (size_t i = 0; i < n; i++)
        if (!unique || all[i].key != all[unique - 1].key) all[unique++] = all[i];

    mkdir("cache", 0755);
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s.tmp", PARTIAL_CACHE_FILE);
    FILE *f = fopen(tmp, "wb");
    bool ok = f && fwrite(PARTIAL_CACHE_MAGIC, 1, 8, f) == 8;
    for (size_t i = 0; ok && i < unique; i++) {
        uint8_t record[9];
        memcpy(record, &all[i].key, 8);
        record[8] = all[i].partial;
        ok = fwrite(record, 1, sizeof record, f) == sizeof record;
    }
    if (f && fclose(f)) ok = false;
    if (ok) {
        remove(PARTIAL_CACHE_FILE);  // rename does not replace on Windows
        ok = rename(tmp, PARTIAL_CACHE_FILE) == 0;
    }
    if (!ok) remove(tmp);
    free(all);
    if (ok) diag_log_detail("[romfs] partial ARC checks cached: %zu entries\n", unique);
}
static uint64_t fnv_file(uint64_t h, const char *path) {
    struct stat st;
    if (stat(path, &st)) return h;
    long long v[2] = {(long long)st.st_size, (long long)st.st_mtime};
    return fnv(fnv(h, path, strlen(path)), v, sizeof v);
}

bool arc_merge(const char *orig, const char *prev, const char *mod, char *out, size_t outsz) {
    uint64_t h = 14695981039346656037ull;
    h = fnv(h, "2", 1);  // (merge version: 0.10.8's matched entries by name alone, its merges aren't to be reused)
    h = fnv_file(fnv_file(fnv_file(h, orig), prev), mod);
    snprintf(out, outsz, "cache/arcmerge/%016llx.arc", (unsigned long long)h);
    struct stat st;
    bool cached = !stat(out, &st) && st.st_size > 0;  // (the same files merged on an earlier start)
    if (cached && !strcmp(orig, prev)) return true;

    Arc o = {0}, p = {0}, m = {0};
    bool ok = false;
    const char *failure = "could not read/open an ARC input or allocate its input data";
    Ent *res = NULL;
    uint8_t *img = NULL;
    if (!arc_open(&o, orig, false) || !arc_open(&p, prev, false) || !arc_open(&m, mod, false)) goto done;
    if (o.version != p.version || o.version != m.version) {
        failure = "archive version mismatch";
        goto done;
    }

    res = calloc((size_t)p.n + (size_t)m.n + 1, sizeof *res);
    int n = p.n, changed = 0;
    if (!res) {
        failure = "out of memory allocating merged ARC entry table";
        goto done;
    }
    memcpy(res, p.e, sizeof *res * (size_t)p.n);
    for (int i = 0; i < m.n; i++) {
        Ent *base = arc_find(&o, m.e[i].name, m.e[i].type);
        if (base && same(base, &m.e[i])) continue;  // (as the game's: not this mod's change)
        Ent *r = NULL;
        for (int k = 0; k < n && !r; k++)
            if (res[k].type == m.e[i].type && !strcmp(res[k].name, m.e[i].name)) r = &res[k];
        if (r && base && !same(base, r) && !same(r, &m.e[i]))  // (an earlier mod changed it as well)
            LOG("[mods] %s changes %s, which an earlier mod changed too: this one is used. The order the mods "
                "load in (alphabetical) can be set in mods/load_order.txt\n", mod, m.e[i].name);
        if (!r) r = &res[n++];
        *r = m.e[i];
        changed++;
    }
    if (cached) { ok = true; goto done; }

    uint64_t data = ((uint64_t)HEAD + (uint64_t)n * ENTRY + ALIGN - 1) / ALIGN * ALIGN, total = data;
    for (int i = 0; i < n; i++) total += res[i].csize;
    if (total > 0x7FFFFFFFu) {
        failure = "merged ARC exceeds the 2 GiB format limit";
        goto done;
    }
    img = calloc(1, (size_t)total);
    if (!img) {
        failure = "out of memory allocating merged ARC image";
        goto done;
    }
    memcpy(img, "ARC", 4);
    img[4] = (uint8_t)o.version, img[5] = (uint8_t)(o.version >> 8), img[6] = (uint8_t)n, img[7] = (uint8_t)(n >> 8);
    uint64_t off = data;
    for (int i = 0; i < n; i++) {
        uint8_t *e = img + HEAD + (uint32_t)i * ENTRY;
        memcpy(e, res[i].name, 64);
        wr32(e + 64, res[i].type), wr32(e + 68, res[i].csize), wr32(e + 72, res[i].sf), wr32(e + 76, (uint32_t)off);
        memcpy(img + off, res[i].blob, res[i].csize);
        off += res[i].csize;
    }

    mkdir("cache", 0755);
    mkdir("cache/arcmerge", 0755);
    char tmp[1200];
    snprintf(tmp, sizeof tmp, "%s.tmp", out);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        failure = "could not create merged ARC cache file";
        goto done;
    }
    bool wrote = fwrite(img, 1, (size_t)total, f) == (size_t)total;
    bool closed = fclose(f) == 0;
    if (!wrote || !closed) {
        failure = "could not write or close merged ARC cache file";
        remove(tmp);
        goto done;
    }
    if (rename(tmp, out) != 0) {
        failure = "could not replace merged ARC cache file";
        remove(tmp);
        goto done;
    }
    ok = true;
    LOG("[romfs] archives merged: %s <- %d entries changed by %s\n", prev, changed, mod);
done:
    if (!ok)
        diag_log_detail("[romfs] ARC merge failed: %s; orig=%s prev=%s mod=%s\n", failure, orig, prev, mod);
    free(res), free(img);
    arc_free(&o), arc_free(&p), arc_free(&m);
    return ok;
}

int arc_overlap(const char *orig, const char *a, const char *b, char *name, size_t namesz) {
    Arc o = {0}, x = {0}, y = {0};
    int n = -1;
    if (arc_open(&o, orig, false) && arc_open(&x, a, false) && arc_open(&y, b, false) && o.version == x.version && o.version == y.version) {
        n = 0;
        for (int i = 0; i < x.n; i++) {
            Ent *base = arc_find(&o, x.e[i].name, x.e[i].type), *other = arc_find(&y, x.e[i].name, x.e[i].type);
            if (!other || (base && same(base, &x.e[i])) || (base && same(base, other)) || same(&x.e[i], other)) continue;
            if (!n && name) snprintf(name, namesz, "%s", x.e[i].name);
            n++;
        }
    }
    arc_free(&o), arc_free(&x), arc_free(&y);
    return n;
}
