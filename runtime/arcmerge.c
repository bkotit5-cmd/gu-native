// Merging the same MT Framework archive (.arc) from several mods (arcmerge.h).
//
// Mods often ship a whole archive (resident_eng.arc) for a few changed textures, so the last mod in load order
// replaces the others' changes with its untouched copy of the game's. Archive: "ARC\0", u16 version, u16 count, u32
// padding, then per file 80 bytes (char name[64], u32 type, u32 compressed size, u32 size + flags, u32 offset) and the
// compressed data. An entry is told as changed from the game's by its bytes as stored, so nothing is decompressed.
#include "arcmerge.h"

#include <pthread.h>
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

// Metadata gathered by stat/the ROMFS scan without opening or hashing a large archive.
// POSIX ctime nanoseconds and file identity catch same-size replacements with preserved mtime.
static void stat_key_fields(const struct stat *st, uint64_t fields[6]) {
    fields[0] = (uint64_t)st->st_size;
    fields[1] = (uint64_t)(int64_t)st->st_mtime;
    fields[2] = (uint64_t)(int64_t)st->st_ctime;
    fields[3] = fields[4] = fields[5] = 0;
#if defined(__APPLE__)
    fields[3] = (uint64_t)st->st_ctimespec.tv_nsec;
    fields[4] = (uint64_t)st->st_ino;
    fields[5] = (uint64_t)st->st_dev;
#elif !defined(_WIN32)
    fields[3] = (uint64_t)st->st_ctim.tv_nsec;
    fields[4] = (uint64_t)st->st_ino;
    fields[5] = (uint64_t)st->st_dev;
#endif
}

static bool partial_cache_key(const char *orig, const char *mod, uint64_t *key);
static void partial_cache_load(void);
static int partial_cache_find(uint64_t key);
static void partial_cache_add(uint64_t key, bool partial);
static pthread_mutex_t partial_cache_lock = PTHREAD_MUTEX_INITIALIZER;

static bool same(const Ent *a, const Ent *b) {
    return a->type == b->type && a->csize == b->csize && a->sf == b->sf && !memcmp(a->blob, b->blob, a->csize);
}

// 1: the mod contains only some of the game's entries; 0: a full/unrelated archive or incompatible version.
// Only entry tables are read, not the (often very large) compressed texture data.
int arc_partial(const char *orig, const char *mod) {
    uint64_t key = 0;
    bool keyed = partial_cache_key(orig, mod, &key);
    if (keyed) {
        pthread_mutex_lock(&partial_cache_lock);
        partial_cache_load();
        int cached = partial_cache_find(key);
        pthread_mutex_unlock(&partial_cache_lock);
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
    if (keyed) {
        pthread_mutex_lock(&partial_cache_lock);
        if (partial_cache_find(key) < 0) partial_cache_add(key, partial != 0);
        pthread_mutex_unlock(&partial_cache_lock);
    }
    return partial;
}


// Partial-archive checks are keyed by both files' paths, sizes and modification times.
// The cache avoids reopening thousands of ARC tables on every game start.
typedef struct { uint64_t key; uint8_t partial; } PartialCacheEntry;
static PartialCacheEntry *partial_old, *partial_new;
static size_t partial_old_n, partial_new_n, partial_new_cap;
static bool partial_cache_loaded;
#define PARTIAL_CACHE_FILE "cache/partial_arc_check.bin"
#define PARTIAL_CACHE_MAGIC "PARTARC2"
#define PARTIAL_CACHE_MAX 500000u

static int partial_cache_cmp(const void *a, const void *b) {
    uint64_t x = ((const PartialCacheEntry *)a)->key;
    uint64_t y = ((const PartialCacheEntry *)b)->key;
    return x < y ? -1 : x > y;
}

static bool partial_cache_key(const char *orig, const char *mod, uint64_t *key) {
    struct stat o, m;
    if (stat(orig, &o) || stat(mod, &m)) return false;
    uint64_t meta[12];
    stat_key_fields(&o, meta);
    stat_key_fields(&m, meta + 6);
    uint64_t h = fnv(14695981039346656037ull, "partial2", 8);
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
// ---- arc_partial for romfs.c's checks ahead, remembered between starts (arcmerge.h)
// A mod's first start read both entry tables of every archive it replaces, each with fopen, a seek to its end and two
// reads: ~1.75 ms an archive on an AYN Thor (Android's shared storage is FUSE, a round trip to another process per
// call), 13.4 s for an HD texture mod's 7644 archives, at every start - where gu-native, with no partial archives, takes
// none. Now:
// - the answers are kept in cache/arccheck.bin (8-byte magic, then a 64-bit key and a byte each), the key made of both
//   files' paths, sizes and modification times: a start with the same mods opens none of their archives;
// - the game's archives' entry tables are kept in cache/arctables.bin (magic, then records: 64-bit key of the file,
//   u16 version, u16 count, per entry u32 type, u8 name length, the name): a mod's first start opens only its own files;
// - a file is read with one fopen and one read of the size the scan found (most tables fit in the first 64 KB).
// Only answers from two tables read whole are kept (a read that failed is tried again at the next start).
typedef struct { uint64_t key; uint8_t partial; } Known;
typedef struct { uint64_t key; size_t off; } TabAt;
static Known *k_old;                        // loaded, sorted by key: read-only while the checks run
static size_t k_nold;
static Known *k_new;                        // found this start (under ck_lock)
static size_t k_nnew, k_cnew;
static uint8_t *t_old;                      // loaded tables (whole records only)
static size_t t_old_len;
static TabAt *t_at;                         // their keys, sorted
static size_t t_nat;
static uint8_t *t_new;                      // read this start (under ck_lock)
static size_t t_new_len, t_new_cap;
static size_t ck_hits, ck_tab_hits, ck_misses;  // (under ck_lock)
static pthread_mutex_t ck_lock = PTHREAD_MUTEX_INITIALIZER;
#define CK_FILE "cache/arccheck.bin"
#define TAB_FILE "cache/arctables.bin"
#define CK_MAX 500000u        // answers kept at most (this start's first, then the older ones)
#define TAB_MAX (64u << 20)   // bytes of tables kept at most (this start's first)

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static uint64_t file_key(uint64_t h, const ArcFile *f) {
    uint64_t v[6] = {f->size, (uint64_t)f->mtime, (uint64_t)f->ctime,
                     f->ctime_nsec, f->inode, f->device};
    return fnv(fnv(h, f->path, strlen(f->path) + 1), v, sizeof v);
}
static int by_known(const void *a, const void *b) {
    uint64_t x = ((const Known *)a)->key, y = ((const Known *)b)->key;
    return x < y ? -1 : x > y;
}
static int by_tab(const void *a, const void *b) {
    uint64_t x = ((const TabAt *)a)->key, y = ((const TabAt *)b)->key;
    return x < y ? -1 : x > y;
}

static uint8_t *read_whole(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = n > 0 ? malloc((size_t)n) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) free(b), b = NULL;
    fclose(f);
    *len = b ? (size_t)n : 0;
    return b;
}

void arc_check_load(void) {
    size_t len;
    uint8_t *b = read_whole(CK_FILE, &len);
    if (b && len >= 8 && !memcmp(b, "ARCCHK02", 8)) {
        size_t n = (len - 8) / 9;
        if ((k_old = malloc((n ? n : 1) * sizeof *k_old))) {
            for (size_t i = 0; i < n; i++) k_old[i].key = rd64(b + 8 + i * 9), k_old[i].partial = b[8 + i * 9 + 8];
            k_nold = n;
            qsort(k_old, n, sizeof *k_old, by_known);
        }
    }
    free(b);
    b = read_whole(TAB_FILE, &len);
    if (b && len >= 8 && !memcmp(b, "ARCTAB02", 8)) {
        size_t p = 8, cap = 0;
        while (p + 12 <= len) {  // (up to the first record that doesn't fit: a file cut short)
            uint16_t n = rd16(b + p + 10);
            size_t q = p + 12;
            bool ok = true;
            for (uint32_t i = 0; i < n && ok; i++) {
                if (q + 5 > len || b[q + 4] > 64) { ok = false; break; }
                q += 5 + b[q + 4];
                if (q > len) ok = false;
            }
            if (!ok) break;
            if (t_nat == cap) {
                TabAt *t = realloc(t_at, (cap = cap ? cap * 2 : 4096) * sizeof *t_at);
                if (!t) break;
                t_at = t;
            }
            t_at[t_nat++] = (TabAt){rd64(b + p), p};
            p = q;
        }
        t_old = b, t_old_len = p;
        if (t_nat) qsort(t_at, t_nat, sizeof *t_at, by_tab);
    } else {
        free(b);
    }
}

static int known_find(uint64_t key) {
    size_t lo = 0, hi = k_nold;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (k_old[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < k_nold && k_old[lo].key == key ? k_old[lo].partial : -1;
}
static const uint8_t *tab_find(uint64_t key) {
    size_t lo = 0, hi = t_nat;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (t_at[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    return lo < t_nat && t_at[lo].key == key ? t_old + t_at[lo].off : NULL;
}

// A kept table (a record of TAB_FILE) as an Arc of names and types (no data)
static bool tab_to_arc(const uint8_t *r, Arc *a) {
    memset(a, 0, sizeof *a);
    a->version = rd16(r + 8), a->n = rd16(r + 10);
    if (!(a->e = calloc((size_t)a->n + 1, sizeof *a->e))) return false;
    const uint8_t *q = r + 12;
    for (int i = 0; i < a->n; i++) {
        a->e[i].type = rd32(q);
        memcpy(a->e[i].name, q + 5, q[4]);
        a->e[i].name[q[4]] = 0;
        q += 5 + q[4];
    }
    return true;
}

// The entry table of the archive at path, of the size the scan found: one fopen and one read (another when the table
// is longer than the first 64 KB). The same checks as arc_open.
static bool arc_table(Arc *a, const char *path, uint64_t size) {
    memset(a, 0, sizeof *a);
    if (size < HEAD || size > 0x7fffffffu) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t want = size < 0x10000 ? (size_t)size : 0x10000;
    uint8_t *buf = malloc(want);
    size_t got = buf ? fread(buf, 1, want, f) : 0;
    bool ok = got >= HEAD && !memcmp(buf, "ARC", 4);
    if (ok) {
        a->version = rd16(buf + 4), a->n = rd16(buf + 6);
        size_t table = HEAD + (size_t)a->n * ENTRY;
        if (table > size) ok = false;
        else if (table > got) {
            uint8_t *nb = realloc(buf, table);
            ok = nb && fread(nb + got, 1, table - got, f) == table - got;
            if (nb) buf = nb;
        }
    }
    fclose(f);
    a->buf = buf, a->len = (long)size;
    if (!ok || !(a->e = calloc((size_t)a->n + 1, sizeof *a->e))) return false;
    for (int i = 0; i < a->n; i++) {
        const uint8_t *p = buf + HEAD + (uint32_t)i * ENTRY;
        memcpy(a->e[i].name, p, 64);
        a->e[i].type = rd32(p + 64), a->e[i].csize = rd32(p + 68), a->e[i].sf = rd32(p + 72);
        if ((uint64_t)rd32(p + 76) + a->e[i].csize > size) return false;
    }
    return true;
}

static void tab_store(uint64_t key, const Arc *a) {  // (the caller holds ck_lock)
    size_t need = 12;
    for (int i = 0; i < a->n; i++) need += 5 + strnlen(a->e[i].name, 64);
    if (t_new_len + need > t_new_cap) {
        size_t cap = t_new_cap ? t_new_cap * 2 : 1 << 20;
        while (cap < t_new_len + need) cap *= 2;
        uint8_t *nb = realloc(t_new, cap);
        if (!nb) return;
        t_new = nb, t_new_cap = cap;
    }
    uint8_t *p = t_new + t_new_len;
    memcpy(p, &key, 8);
    p[8] = (uint8_t)a->version, p[9] = (uint8_t)(a->version >> 8), p[10] = (uint8_t)a->n, p[11] = (uint8_t)(a->n >> 8);
    p += 12;
    for (int i = 0; i < a->n; i++) {
        size_t l = strnlen(a->e[i].name, 64);
        wr32(p, a->e[i].type);
        p[4] = (uint8_t)l;
        memcpy(p + 5, a->e[i].name, l);
        p += 5 + l;
    }
    t_new_len += need;
}

int arc_partial_cached(const ArcFile *orig, const ArcFile *mod) {
    uint64_t ko = file_key(fnv(14695981039346656037ull, "t2", 2), orig);
    uint64_t k = file_key(file_key(fnv(14695981039346656037ull, "c2", 2), orig), mod);
    int known = known_find(k);
    if (known >= 0) {
        pthread_mutex_lock(&ck_lock);
        ck_hits++;
        pthread_mutex_unlock(&ck_lock);
        return known != 0 ? 1 : 0;
    }
    Arc o, m = {0};
    const uint8_t *r = tab_find(ko);
    bool kept = r != NULL, ok_o = kept ? tab_to_arc(r, &o) : arc_table(&o, orig->path, orig->size), ok_m = false;
    int shared = 0, lacks = 0;
    if (ok_o && (ok_m = arc_table(&m, mod->path, mod->size)) && o.version == m.version)
        for (int i = 0; i < o.n; i++) {
            if (arc_find(&m, o.e[i].name, o.e[i].type)) shared++;
            else lacks++;
        }
    bool valid = ok_o && ok_m;
    bool partial = shared && lacks;
    pthread_mutex_lock(&ck_lock);
    ck_misses++, ck_tab_hits += kept;
    if (ok_o && !kept) tab_store(ko, &o);
    if (ok_o && ok_m) {
        if (k_nnew == k_cnew) {
            Known *nk = realloc(k_new, (k_cnew = k_cnew ? k_cnew * 2 : 4096) * sizeof *k_new);
            if (nk) k_new = nk;
            else k_cnew = k_nnew;
        }
        if (k_nnew < k_cnew) k_new[k_nnew++] = (Known){k, (uint8_t)partial};
    }
    pthread_mutex_unlock(&ck_lock);
    arc_free(&o), arc_free(&m);
    return valid ? (partial ? 1 : 0) : -1;
}

static bool write_atomic(const char *path, const void *a, size_t alen, const void *b, size_t blen, const void *c,
                         size_t clen) {
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(a, 1, alen, f) == alen && (!blen || fwrite(b, 1, blen, f) == blen) &&
              (!clen || fwrite(c, 1, clen, f) == clen);
    ok = fclose(f) == 0 && ok;
    remove(path);  // (Windows' rename doesn't replace)
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok) remove(tmp);
    return ok;
}

void arc_check_save(void) {
    pthread_mutex_lock(&ck_lock);
    if (ck_hits || ck_misses)
        diag_log_detail("[romfs] archive checks: %zu remembered from earlier starts, %zu read (%zu of them with the game's table "
            "remembered)\n", ck_hits, ck_misses, ck_tab_hits);
    if (k_nnew || t_new_len) mkdir("cache", 0755);
    if (k_nnew) {  // (this start's answers first, then the older ones up to CK_MAX)
        size_t keep = k_nold, n = k_nnew + keep > CK_MAX ? (k_nnew < CK_MAX ? CK_MAX - k_nnew : 0) : keep;
        uint8_t *buf = malloc((k_nnew + n) * 9 + 1);
        if (buf) {
            size_t p = 0;
            for (size_t i = 0; i < k_nnew; i++) memcpy(buf + p, &k_new[i].key, 8), buf[p + 8] = k_new[i].partial, p += 9;
            for (size_t i = 0; i < n; i++) memcpy(buf + p, &k_old[i].key, 8), buf[p + 8] = k_old[i].partial, p += 9;
            write_atomic(CK_FILE, "ARCCHK02", 8, buf, p, NULL, 0);
            free(buf);
        }
    }
    if (t_new_len) {  // (this start's tables first, then the older ones while they fit TAB_MAX)
        size_t old = t_old_len > 8 ? t_old_len - 8 : 0;
        if (t_new_len + old > TAB_MAX) old = 0;
        write_atomic(TAB_FILE, "ARCTAB02", 8, t_new, t_new_len, old ? t_old + 8 : NULL, old);
    }
    free(k_old), free(k_new), free(t_old), free(t_at), free(t_new);
    k_old = k_new = NULL, t_old = t_new = NULL, t_at = NULL;
    k_nold = k_nnew = k_cnew = t_old_len = t_nat = t_new_len = t_new_cap = 0;
    ck_hits = ck_tab_hits = ck_misses = 0;
    pthread_mutex_unlock(&ck_lock);
}


static uint64_t fnv_file(uint64_t h, const char *path) {
    struct stat st;
    if (stat(path, &st)) return h;
    uint64_t fields[6];
    stat_key_fields(&st, fields);
    return fnv(fnv(h, path, strlen(path)), fields, sizeof fields);
}

bool arc_merge(const char *orig, const char *prev, const char *mod, char *out, size_t outsz) {
    uint64_t h = 14695981039346656037ull;
    h = fnv(h, "3", 1);  // (new ctime/identity fields invalidate caches made before same-mtime replacement checks)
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
    int n = p.n;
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
