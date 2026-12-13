// Virtual RomFS image (romfs.h). Layout as a real image: a 0x50-byte header, file data from 0x200 (each file
// 16-byte aligned), then the directory hash table, directory entries, file hash table and file entries. The game's
// RomFS code walks the tables itself, finding entries by hash, so their order only has to be consistent.
#include "romfs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "arcmerge.h"
#include "modorder.h"
#include "rt.h"
#include "diag.h"
#include "verify.h"

#define EMPTY 0xFFFFFFFFu
#define DATA_START 0x200u

// Progress of reading and applying each mod, polled by the overlay while the game starts.
enum { MODS_IDLE, MODS_READING, MODS_APPLYING };
static atomic_int g_mods_phase, g_mods_done, g_mods_total;
bool romfs_mods_progress(int *done, int *total) {
    int phase = atomic_load(&g_mods_phase);
    if (phase == MODS_IDLE) return false;
    if (done) *done = atomic_load(&g_mods_done);
    if (total) *total = phase == MODS_APPLYING ? atomic_load(&g_mods_total) : 0;
    return true;
}

typedef struct Dir Dir;
typedef struct {
    char *name, *path;  // path: the host file
    char *orig;         // the game's own file, once a mod has replaced it
    char *source_mod;   // mod currently providing the whole archive (per-entry owners live in the ARC sidecar)
    uint64_t size, data_off;
    int64_t mtime, ctime;  // filesystem timestamps captured for persistent ARC cache validation
    uint64_t ctime_nsec, inode, device;  // POSIX sub-second change time and file identity
    uint32_t off;
    Dir *parent;
    char *rpath;        // path inside the RomFS
    int8_t partial;     // 3: ArcBarber archive from nativeNX/partial; merge over game file, never replace it
    _Atomic uint64_t asset_reads, asset_bytes, asset_read_ns, asset_open_ns, asset_max_read_ns;
} File;
struct Dir {
    char *name;
    Dir *parent;
    Dir **dirs;
    File **files;
    int ndirs, nfiles, cdirs, cfiles;
    uint32_t off;
    bool gone;  // (scan_par) it could not be listed: taken out of its parent once the scan is over
};

static void file_asset_profile_init(File *f) {
    atomic_init(&f->asset_reads, 0);
    atomic_init(&f->asset_bytes, 0);
    atomic_init(&f->asset_read_ns, 0);
    atomic_init(&f->asset_open_ns, 0);
    atomic_init(&f->asset_max_read_ns, 0);
}

static int by_name_dir(const void *a, const void *b) { return strcmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name); }
static int by_name_file(const void *a, const void *b) { return strcmp((*(File *const *)a)->name, (*(File *const *)b)->name); }

static void add_dir(Dir *d, Dir *c) {
    if (d->ndirs == d->cdirs) d->dirs = realloc(d->dirs, sizeof *d->dirs * (d->cdirs = d->cdirs ? d->cdirs * 2 : 8));
    d->dirs[d->ndirs++] = c;
    c->parent = d;
}
static void add_file(Dir *d, File *f) {
    if (d->nfiles == d->cfiles) d->files = realloc(d->files, sizeof *d->files * (d->cfiles = d->cfiles ? d->cfiles * 2 : 16));
    d->files[d->nfiles++] = f;
    f->parent = d;
}

// Entries a scan couldn't read (stat or opendir refused: the game then misses those files), the first few logged
// (from several threads at once: scan_par)
static _Atomic int g_unread;
static void unread(const char *p) {
    int err = errno;
    if (atomic_fetch_add(&g_unread, 1) < 5) LOG("[romfs] WARNING: can't read %s: %s\n", p, strerror(err));
}

static Dir *scan(const char *path, const char *name, int depth);
static bool arc_name(const char *name);

static void file_arc_stat(File *f, const struct stat *st) {
    f->mtime = (int64_t)st->st_mtime;
    f->ctime = (int64_t)st->st_ctime;
#if defined(__APPLE__)
    f->ctime_nsec = (uint64_t)st->st_ctimespec.tv_nsec;
    f->inode = (uint64_t)st->st_ino;
    f->device = (uint64_t)st->st_dev;
#elif !defined(_WIN32)
    f->ctime_nsec = (uint64_t)st->st_ctim.tv_nsec;
    f->inode = (uint64_t)st->st_ino;
    f->device = (uint64_t)st->st_dev;
#endif
}

// (scan) One entry of dir, at host path p (malloc'd: a file keeps it): a folder scanned in turn, a file added, else dropped
static void scan_entry(Dir *dir, char *p, const char *name, bool is_dir, bool is_file, uint64_t size,
                       int64_t mtime, const struct stat *known_stat, int depth) {
    if (is_dir) {
        Dir *c = scan(p, name, depth + 1);
        free(p);
        if (c) add_dir(dir, c);
    } else if (is_file) {
        File *f = calloc(1, sizeof *f);
        f->mtime = mtime;
        if (arc_name(name)) {
            struct stat st;
            const struct stat *metadata = known_stat;
            if (!metadata && !stat(p, &st)) metadata = &st;
            if (metadata) file_arc_stat(f, metadata);
        }
        f->name = strdup(name), f->path = p, f->size = size;
        file_asset_profile_init(f);
        add_file(dir, f);
        if (atomic_load(&g_mods_phase) == MODS_READING) atomic_fetch_add(&g_mods_done, 1);
    } else {
        free(p);
    }
}

static char *join(const char *path, const char *name) {
    size_t n = strlen(path) + strlen(name) + 2;
    char *p = malloc(n);
    snprintf(p, n, "%s/%s", path, name);
    return p;
}

#ifdef _WIN32
// (Windows) Each entry's size as its folder lists it (plat_list_dir), no file opened. A stat per file opened all of the
// game's 35,531, and on a hard disk whose cache had let their records go that was a disk read each: the game sat between
// "GetService fsp-srv" and the first [romfs] line at 0.4 % CPU, looking hung, from under 2 minutes to over 6 (PC tests of
// 1.0.1 on a shared hard disk; 1.0's scan was the same). Listed, only the 2,321 folders are read, and main.c's
// plat_count_files has just listed them. A link or other reparse point is still stat'ed: it counts as what it points at.
typedef struct { Dir *dir; const char *path; int depth; } ScanAt;
static void scan_listed(const char *name, int kind, uint64_t size, void *arg) {
    ScanAt *at = arg;
    if (name[0] == '.') return;
    char *p = join(at->path, name);
    if (kind == PLAT_DIR_LINK) {
        struct stat st;
        if (stat(p, &st) != 0) { unread(p), free(p); return; }
        scan_entry(at->dir, p, name, S_ISDIR(st.st_mode), S_ISREG(st.st_mode), (uint64_t)st.st_size,
                   (int64_t)st.st_mtime, &st, at->depth);
    } else {
        scan_entry(at->dir, p, name, kind == PLAT_DIR_FOLDER, kind == PLAT_DIR_FILE, size, 0, NULL, at->depth);
    }
}
#else
// (Android, Linux) The folder tree read by several threads at once (scan_par). On Android's shared storage each
// folder's listing goes through the system's FUSE daemon, and that is where a scan's time went: on an RG406V listing
// the game's 2,321 folders alone took 11.4 s, with a stat of every file 11.8 s, with a stat by the whole path (1.0.1's
// scan) 12.9 s, warm or not (a test program on the phone, the shell's same /storage/emulated/0). The daemon answers
// several at once: 7.9 s with 2 threads, 5.5 with 4, 2.9 with 8, 1.9 with 16, the same files, folders and bytes. A job
// is one folder: its worker lists it, stats what the listing doesn't say is a folder (fstatat on the listing's own
// descriptor: one lookup, not the path's every part), and adds its files and its folders (each a new job) to that
// folder's own lists, so no two threads touch one Dir. One that can't be listed is marked and taken out at the end,
// as scan() leaves it out. The tree is scan()'s: the same entries (sort_tree orders them by name), sizes and paths.
// MHGU_PERF_ROMFS=0: one thread, 1.0.1's walk; =<n>: n threads (2 to 32).
#define SCAN_THREADS 8
static bool g_scan_one;  // (romfs_check: 1.0.1's walk, one thread)
static int scan_threads(void) {
    static int n;
    if (!n) {
        const char *e = getenv("MHGU_PERF_ROMFS");
        n = !e ? SCAN_THREADS : atoi(e) <= 1 ? 1 : atoi(e) > 32 ? 32 : atoi(e);
        if (e) LOG("[perf] MHGU_PERF_ROMFS=%s: the game's folder listed by %d thread(s)\n", e, n);
    }
    return n;
}

typedef struct ScanJob { Dir *dir; char *path; int depth; struct ScanJob *next; } ScanJob;
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    ScanJob *head;
    int busy;  // (folders being listed: they may still add jobs)
} ScanQueue;

static void scan_push(ScanQueue *q, Dir *dir, char *path, int depth) {
    ScanJob *j = malloc(sizeof *j);
    j->dir = dir, j->path = path, j->depth = depth;
    pthread_mutex_lock(&q->lock);
    j->next = q->head, q->head = j;
    pthread_cond_signal(&q->cond);
    pthread_mutex_unlock(&q->lock);
}

static void scan_job(ScanQueue *q, ScanJob *j) {
    int fd = open(j->path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dd = fd >= 0 ? fdopendir(fd) : NULL;
    if (!dd) {
        if (j->depth) unread(j->path);  // (a top folder that isn't there is told where it is opened)
        if (fd >= 0) close(fd);
        j->dir->gone = true;
        return;
    }
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        char *p = join(j->path, e->d_name);
        bool is_dir = e->d_type == DT_DIR, is_file = false;
        uint64_t size = 0;
        struct stat st;
        bool have_stat = false;
        if (!is_dir) {  // (a file, a link: what it points at, as stat; a file system without types)
            if (fstatat(dirfd(dd), e->d_name, &st, 0) != 0) { unread(p), free(p); continue; }
            have_stat = true;
            is_dir = S_ISDIR(st.st_mode), is_file = S_ISREG(st.st_mode), size = (uint64_t)st.st_size;
        }
        if (is_dir) {
            if (j->depth + 1 > 32) { free(p); continue; }  // (scan's depth rule)
            Dir *c = calloc(1, sizeof *c);
            c->name = strdup(e->d_name);
            add_dir(j->dir, c);
            scan_push(q, c, p, j->depth + 1);
        } else if (is_file) {
            File *f = calloc(1, sizeof *f);
            f->name = strdup(e->d_name), f->path = p, f->size = size;
            if (arc_name(e->d_name) && have_stat) file_arc_stat(f, &st);
            add_file(j->dir, f);
        } else {
            free(p);
        }
    }
    closedir(dd);
}

static void *scan_worker(void *arg) {
    ScanQueue *q = arg;
    pthread_mutex_lock(&q->lock);
    for (;;) {
        while (!q->head && q->busy) pthread_cond_wait(&q->cond, &q->lock);
        if (!q->head) break;  // (nothing queued and nothing being listed: done)
        ScanJob *j = q->head;
        q->head = j->next, q->busy++;
        pthread_mutex_unlock(&q->lock);
        scan_job(q, j);
        free(j->path), free(j);
        pthread_mutex_lock(&q->lock);
        if (!--q->busy && !q->head) pthread_cond_broadcast(&q->cond);
    }
    pthread_cond_broadcast(&q->cond);
    pthread_mutex_unlock(&q->lock);
    return NULL;
}

static void scan_prune(Dir *d) {  // (folders that couldn't be listed out, as scan() leaves them out)
    int k = 0;
    for (int i = 0; i < d->ndirs; i++) {
        Dir *c = d->dirs[i];
        if (c->gone) { free(c->name), free(c->dirs), free(c->files), free(c); continue; }
        scan_prune(c);
        d->dirs[k++] = c;
    }
    d->ndirs = k;
}

static Dir *scan_par(const char *path, const char *name, int threads) {
    ScanQueue q = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, 0};
    Dir *root = calloc(1, sizeof *root);
    root->name = strdup(name);
    scan_push(&q, root, strdup(path), 0);
    pthread_t th[32];
    int n = 0;
    while (n < threads - 1 && pthread_create(&th[n], NULL, scan_worker, &q) == 0) n++;
    scan_worker(&q);  // (this thread lists too)
    for (int i = 0; i < n; i++) pthread_join(th[i], NULL);
    pthread_cond_destroy(&q.cond), pthread_mutex_destroy(&q.lock);
    if (root->gone) { free(root->name), free(root); return NULL; }
    scan_prune(root);
    return root;
}
#endif

static Dir *scan(const char *path, const char *name, int depth) {
    if (depth > 32) return NULL;
#ifndef _WIN32
    if (!depth && !g_scan_one && scan_threads() > 1) return scan_par(path, name, scan_threads());
#endif
#ifdef _WIN32
    Dir *dir = calloc(1, sizeof *dir);
    dir->name = strdup(name);
    ScanAt at = {dir, path, depth};
    if (!plat_list_dir(path, scan_listed, &at)) {
        if (depth) unread(path);  // (a top folder that isn't there is told where it is opened)
        free(dir->name), free(dir);
        return NULL;
    }
    return dir;
#else
    DIR *dd = opendir(path);
    if (!dd) {
        if (depth) unread(path);  // (a top folder that isn't there is told where it is opened)
        return NULL;
    }
    Dir *dir = calloc(1, sizeof *dir);
    dir->name = strdup(name);
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        char *p = join(path, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0) { unread(p), free(p); continue; }
        scan_entry(dir, p, e->d_name, S_ISDIR(st.st_mode), S_ISREG(st.st_mode), (uint64_t)st.st_size,
                   (int64_t)st.st_mtime, &st, depth);
    }
    closedir(dd);
    return dir;
#endif
}

// overlay `src` onto `dst`: its files replace or join dst's, its folders merge. Names match in any case (a mod's
// nativenx/ is the game's nativeNX/: Windows doesn't tell them apart either); the game's own spelling stays.
typedef struct {
    int arc_checked;
    int partial_merged;
    int partial_failed;
} ArcMergeStats;

typedef struct {
    File *orig, *mod;
} ArcCheck;
typedef struct {
    ArcCheck *items;
    int n, cap;
    atomic_int next;
} ArcChecks;

static bool arc_name(const char *name) {
    size_t n = strlen(name);
    return n > 4 && !strcasecmp(name + n - 4, ".arc");
}

// Find the archives merge() will inspect. A previous mod's archive already has d->orig set, so it will be merged
// regardless and does not need a partial check against the original again.
static void find_arc_checks(Dir *dst, Dir *src, ArcChecks *checks) {
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        if (!arc_name(f->name)) continue;
        for (int k = 0; k < dst->nfiles; k++) {
            File *d = dst->files[k];
            if (strcasecmp(d->name, f->name)) continue;
            if (!d->orig && !f->partial) {
                if (checks->n == checks->cap) {
                    int cap = checks->cap ? checks->cap * 2 : 256;
                    ArcCheck *items = realloc(checks->items, (size_t)cap * sizeof *items);
                    if (!items) return;
                    checks->items = items;
                    checks->cap = cap;
                }
                checks->items[checks->n++] = (ArcCheck){d, f};
            }
            break;
        }
    }
    for (int i = 0; i < src->ndirs; i++) {
        Dir *s = src->dirs[i];
        for (int k = 0; k < dst->ndirs; k++) {
            if (!strcasecmp(dst->dirs[k]->name, s->name)) {
                find_arc_checks(dst->dirs[k], s, checks);
                break;
            }
        }
    }
}

static void *arc_check_worker(void *arg) {
    ArcChecks *checks = arg;
    for (;;) {
        int i = atomic_fetch_add(&checks->next, 1);
        if (i >= checks->n) break;
        ArcCheck *item = &checks->items[i];
        ArcFile orig = {item->orig->path, item->orig->size, item->orig->mtime, item->orig->ctime,
                        item->orig->ctime_nsec, item->orig->inode, item->orig->device};
        ArcFile mod = {item->mod->path, item->mod->size, item->mod->mtime, item->mod->ctime,
                       item->mod->ctime_nsec, item->mod->inode, item->mod->device};
        int partial = arc_partial_cached(&orig, &mod);
        item->mod->partial = partial > 0 ? 1 : partial < 0 ? -1 : 2;
        atomic_fetch_add(&g_mods_done, 1);  // one archive checked; merge doesn't count it again
    }
    return NULL;
}

// Independent archive table checks can run in parallel. arc_partial's persistent cache is synchronized separately.
static void check_ahead(Dir *dst, Dir *src, ArcMergeStats *stats) {
    ArcChecks checks = {0};
    find_arc_checks(dst, src, &checks);
    atomic_init(&checks.next, 0);
    pthread_t workers[16];
    int nworkers = 0;
    if (checks.n >= 32)
        for (; nworkers < 16 && pthread_create(&workers[nworkers], NULL, arc_check_worker, &checks) == 0; nworkers++) {}
    arc_check_worker(&checks);  // this thread too, and alone when no worker could start
    for (int i = 0; i < nworkers; i++) pthread_join(workers[i], NULL);
    stats->arc_checked += checks.n;
    free(checks.items);
}

static int merge(Dir *dst, Dir *src, ArcMergeStats *stats, const char *mod_name, const char *rel_dir) {
    int changed = 0;
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        if (!f->partial) atomic_fetch_add(&g_mods_done, 1);
        int k = 0;
        while (k < dst->nfiles && strcasecmp(dst->files[k]->name, f->name)) k++;
        if (k < dst->nfiles) {
            File *d = dst->files[k];
            size_t nl = strlen(f->name);
            bool arc = nl > 4 && !strcasecmp(f->name + nl - 4, ".arc");
            const char *orig = d->orig ? d->orig : d->path;
            int partial = 0;
            if (arc) {
                if (f->partial == 3 || f->partial == 1) partial = 1;
                else if (f->partial == 2) partial = 0;
                else if (f->partial < 0) partial = -1;
                else if (!d->orig) partial = arc_partial(orig, f->path);
            }
            char merged[1200], archive_rel[1500];
            snprintf(archive_rel, sizeof archive_rel, "%s%s%s", rel_dir && *rel_dir ? rel_dir : "",
                     rel_dir && *rel_dir ? "/" : "", f->name);
            for (char *p = archive_rel; *p; p++)
                if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + ('a' - 'A'));
            if (partial < 0) {
                stats->partial_failed++;
                diag_log_detail("[romfs] partial ARC inspection failed; kept previous archive: mod=%s original=%s\n",
                                f->path, orig);
                continue;
            }
            if (arc && (d->orig || partial) &&
                arc_merge(orig, d->path, f->path, archive_rel, mod_name, d->source_mod, merged, sizeof merged)) {
                struct stat st;
                if (!stat(merged, &st)) {
                    if (!d->orig) d->orig = strdup(orig);
                    free(d->path);
                    d->path = strdup(merged);
                    d->size = (uint64_t)st.st_size;
                    file_arc_stat(d, &st);
                    free(d->source_mod);
                    d->source_mod = mod_name && *mod_name ? strdup(mod_name) : NULL;
                    if (partial > 0) stats->partial_merged++;
                    changed++;
                    continue;
                }
            }
            if (partial > 0) {
                stats->partial_failed++;
                diag_log_detail("[romfs] partial ARC merge failed; kept previous archive: mod=%s original=%s\n",
                                f->path, orig);
                continue;
            }
            if (!d->orig) d->orig = strdup(d->path);
            free(d->path);
            d->path = strdup(f->path);
            d->size = f->size, d->mtime = f->mtime, d->ctime = f->ctime;
            d->ctime_nsec = f->ctime_nsec, d->inode = f->inode, d->device = f->device;
            free(d->source_mod);
            d->source_mod = mod_name && *mod_name ? strdup(mod_name) : NULL;
        } else {
            File *n = calloc(1, sizeof *n);
            n->name = strdup(f->name), n->path = strdup(f->path), n->size = f->size, n->mtime = f->mtime;
            n->ctime = f->ctime, n->ctime_nsec = f->ctime_nsec, n->inode = f->inode, n->device = f->device;
            n->source_mod = mod_name && *mod_name ? strdup(mod_name) : NULL;
            file_asset_profile_init(n);
            add_file(dst, n);
        }
        changed++;
    }
    for (int i = 0; i < src->ndirs; i++) {
        Dir *s = src->dirs[i];
        int k = 0;
        while (k < dst->ndirs && strcasecmp(dst->dirs[k]->name, s->name)) k++;
        if (k == dst->ndirs) {
            Dir *n = calloc(1, sizeof *n);
            n->name = strdup(s->name);
            add_dir(dst, n);
        }
        char child_rel[1500];
        snprintf(child_rel, sizeof child_rel, "%s%s%s", rel_dir && *rel_dir ? rel_dir : "",
                 rel_dir && *rel_dir ? "/" : "", s->name);
        changed += merge(dst->dirs[k], s, stats, mod_name, child_rel);
    }
    return changed;
}

static Dir *find_dir(const Dir *d, const char *name) {
    for (int i = 0; d && i < d->ndirs; i++)
        if (!strcasecmp(d->dirs[i]->name, name)) return d->dirs[i];
    return NULL;
}

static int by_name_dir_nocase(const void *a, const void *b) {
    return strcasecmp((*(Dir *const *)a)->name, (*(Dir *const *)b)->name);
}

static Dir *take_partial(Dir *mod) {
    Dir *nx = find_dir(mod, "nativeNX");
    Dir *partial = find_dir(nx, "partial");
    if (!nx || !partial) return NULL;
    int kept = 0;
    for (int i = 0; i < nx->ndirs; i++)
        if (nx->dirs[i] != partial) nx->dirs[kept++] = nx->dirs[i];
    nx->ndirs = kept;
    return partial;
}

// Retain only .arc files whose same relative path exists in the game layer. A forced partial archive is marked 3 so
// merge() never treats it as a full-file replacement, even when its entry layout looks unusual.
static bool keep_partial(Dir *dst, Dir *src, int *dropped) {
    int kept = 0;
    for (int i = 0; i < src->nfiles; i++) {
        File *f = src->files[i];
        atomic_fetch_add(&g_mods_done, 1);
        size_t n = strlen(f->name);
        bool arc = n > 4 && !strcasecmp(f->name + n - 4, ".arc");
        bool base = false;
        for (int j = 0; dst && arc && j < dst->nfiles && !base; j++)
            base = !strcasecmp(dst->files[j]->name, f->name);
        if (base) {
            f->partial = 3;
            src->files[kept++] = f;
        } else {
            (*dropped)++;
            diag_log_detail("[romfs] ArcBarber file left out (not an archive at an existing nativeNX path): %s\n", f->path);
            free(f->name);
            free(f->path);
            free(f);
        }
    }
    src->nfiles = kept;
    int kept_dirs = 0;
    for (int i = 0; i < src->ndirs; i++) {
        Dir *child = src->dirs[i];
        if (keep_partial(find_dir(dst, child->name), child, dropped))
            src->dirs[kept_dirs++] = child;
    }
    src->ndirs = kept_dirs;
    return src->nfiles || src->ndirs;
}

static int apply_partial(Dir *root, Dir *partial, const char *mod_path, const char *mod_name, ArcMergeStats *stats) {
    Dir *nx = find_dir(root, "nativeNX");
    int changed = 0;
    if (partial->nfiles) {
        atomic_fetch_add(&g_mods_done, partial->nfiles);
        stats->partial_failed += partial->nfiles;
        diag_log_detail("[romfs] ArcBarber folder has %d file(s) directly under nativeNX/partial; expected one folder per mod\n",
                        partial->nfiles);
    }
    if (partial->ndirs) qsort(partial->dirs, partial->ndirs, sizeof *partial->dirs, by_name_dir_nocase);
    for (int i = 0; i < partial->ndirs; i++) {
        Dir *folder = partial->dirs[i];
        int dropped = 0;
        int kept = keep_partial(nx, folder, &dropped);
        int merged = kept && nx ? merge(nx, folder, stats, mod_name, "nativeNX") : 0;
        changed += merged;
        diag_log_detail("[romfs] mod %s ArcBarber folder %s: %d archive(s) merged, %d file(s) skipped\n",
                        mod_path, folder->name, merged, dropped);
    }
    return changed;
}

static void sort_tree(Dir *d) {
    if (d->ndirs) qsort(d->dirs, d->ndirs, sizeof *d->dirs, by_name_dir);
    if (d->nfiles) qsort(d->files, d->nfiles, sizeof *d->files, by_name_file);
    for (int i = 0; i < d->ndirs; i++) sort_tree(d->dirs[i]);
}

typedef struct { Dir **dirs; File **files; int nd, nf, cd, cf; } Lists;
static void flatten(Dir *d, Lists *l) {
    for (int i = 0; i < d->nfiles; i++) {
        if (l->nf == l->cf) l->files = realloc(l->files, sizeof *l->files * (l->cf = l->cf ? l->cf * 2 : 256));
        l->files[l->nf++] = d->files[i];
    }
    for (int i = 0; i < d->ndirs; i++) {
        if (l->nd == l->cd) l->dirs = realloc(l->dirs, sizeof *l->dirs * (l->cd = l->cd ? l->cd * 2 : 64));
        l->dirs[l->nd++] = d->dirs[i];
    }
    for (int i = 0; i < d->ndirs; i++) flatten(d->dirs[i], l);
}

static uint32_t name_hash(uint32_t parent, const char *name) {
    uint32_t h = parent ^ 123456789u;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) h = ((h >> 5) | (h << 27)) ^ *p;
    return h;
}
static uint32_t bucket_count(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    uint32_t c = n;
    while (c % 2 == 0 || c % 3 == 0 || c % 5 == 0 || c % 7 == 0 || c % 11 == 0 || c % 13 == 0 || c % 17 == 0) c++;
    return c;
}
static uint32_t align4(uint32_t x) { return (x + 3) & ~3u; }
static uint64_t align16(uint64_t x) { return (x + 15) & ~15ull; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// ------------------------------------------------------------------ the image
// One image: the game's (romfs_*), or a DLC's (romfs_image_*: services/dlc.c)
struct RomfsImage {
    uint8_t hdr[DATA_START];
    uint8_t *tables;          // dir hash, dir meta, file hash, file meta (contiguous)
    uint64_t tables_off, tables_size, size;
    File **files;             // by data offset
    int nfiles;
};
static RomfsImage g_main;

typedef struct { File *file; uint64_t reads, bytes, read_ns, open_ns, max_read_ns; } AssetProfileTop;
static _Atomic uint64_t asset_profile_next_ns;

static void asset_profile_source(const File *f, char *out, size_t size) {
    const char *p = f->path;
    while (p && *p) {
        if (!strncmp(p, "/mods/", 6) || !strncmp(p, "\\mods\\", 6)) {
            const char *name = p + 6;
            const char *end = strpbrk(name, "/\\");
            size_t n = end ? (size_t)(end - name) : strlen(name);
            snprintf(out, size, "mod:%.*s", (int)(n < 48 ? n : 48), name);
            return;
        }
        p++;
    }
    snprintf(out, size, "%s", f->orig ? "merged-mods" : "base");
}

static void asset_profile_maybe_log(void) {
    if (!diag_detailed_log_enabled()) return;
    uint64_t now = plat_now_ns(), due = atomic_load_explicit(&asset_profile_next_ns, memory_order_relaxed);
    if (now < due || !atomic_compare_exchange_strong_explicit(&asset_profile_next_ns, &due, now + 10000000000ull,
                                                               memory_order_relaxed, memory_order_relaxed)) return;
    AssetProfileTop top[8] = {0};
    for (int i = 0; i < g_main.nfiles; i++) {
        File *f = g_main.files[i];
        AssetProfileTop v = {.file = f,
                             .reads = atomic_exchange_explicit(&f->asset_reads, 0, memory_order_relaxed),
                             .bytes = atomic_exchange_explicit(&f->asset_bytes, 0, memory_order_relaxed),
                             .read_ns = atomic_exchange_explicit(&f->asset_read_ns, 0, memory_order_relaxed),
                             .open_ns = atomic_exchange_explicit(&f->asset_open_ns, 0, memory_order_relaxed),
                             .max_read_ns = atomic_exchange_explicit(&f->asset_max_read_ns, 0, memory_order_relaxed)};
        if (!v.reads) continue;
        uint64_t cost = v.read_ns + v.open_ns;
        for (int k = 0; k < 8; k++) {
            uint64_t old = top[k].read_ns + top[k].open_ns;
            if (cost > old) {
                for (int j = 7; j > k; j--) top[j] = top[j - 1];
                top[k] = v;
                break;
            }
        }
    }
    bool any = false;
    for (int i = 0; i < 8; i++) any |= top[i].file != NULL;
    if (!any) return;
    diag_log_detail("[asset] 10 s ROMFS reads, top 8 by open+read time:\n");
    for (int i = 0; i < 8 && top[i].file; i++) {
        char source[64];
        asset_profile_source(top[i].file, source, sizeof source);
        diag_log_detail("[asset] %s %s: reads=%llu bytes=%.2f MiB open=%.2f ms read=%.2f ms max-read=%.2f ms\n",
                        source, top[i].file->rpath ? top[i].file->rpath : top[i].file->name,
                        (unsigned long long)top[i].reads, top[i].bytes / 1048576.0,
                        top[i].open_ns / 1e6, top[i].read_ns / 1e6, top[i].max_read_ns / 1e6);
    }
}

static char *rel_path(File *f) {
    char *parts[40];
    int n = 0;
    for (Dir *d = f->parent; d && d->parent && n < 40; d = d->parent) parts[n++] = d->name;
    size_t len = strlen(f->name) + 1;
    for (int i = 0; i < n; i++) len += strlen(parts[i]) + 1;
    char *s = malloc(len);
    s[0] = 0;
    for (int i = n - 1; i >= 0; i--) { strcat(s, parts[i]); strcat(s, "/"); }
    strcat(s, f->name);
    return s;
}

static double g_short_gb;  // (the game's own files, when they look cut short: their size, and the empty ones)
static int g_short_empty;
static bool g_short_size;  // (short by their size, its movies left out)

// (build) the game's own files, before a mod is merged: their bytes, and those of its movies (nativeNX/movie) apart
static void own_bytes(const Dir *d, int depth, bool movie, uint64_t *all, uint64_t *movies) {
    for (int i = 0; i < d->nfiles; i++) {
        *all += d->files[i]->size;
        if (movie) *movies += d->files[i]->size;
    }
    for (int i = 0; i < d->ndirs; i++)
        own_bytes(d->dirs[i], depth + 1, movie || (depth == 1 && !strcasecmp(d->dirs[i]->name, "movie")), all, movies);
}

// (a mod's files, before it is merged) all of them and its textures (.tex: the game's own format, the one texture packs
// replace; 1.0's S26): how many and their bytes, for the log. A texture pack's memory is the player's call: drawn, each
// texture takes GPU memory as its own format does (BC on a Mali decoded on the CPU to 4-8 times its size, textures.c)
static void mod_bytes(const Dir *d, int *files, uint64_t *bytes, int *tex, uint64_t *tex_bytes) {
    for (int i = 0; i < d->nfiles; i++) {
        const char *n = d->files[i]->name;
        size_t len = strlen(n);
        (*files)++, *bytes += d->files[i]->size;
        if (len > 4 && !strcasecmp(n + len - 4, ".tex")) (*tex)++, *tex_bytes += d->files[i]->size;
    }
    for (int i = 0; i < d->ndirs; i++) mod_bytes(d->dirs[i], files, bytes, tex, tex_bytes);
}

// ---- main.c's count of the game's files at the start (romfs_prescan): that scan's tree is the one build() takes, so
// the folder is listed once, not twice (up to 1.0.1 the count listed every folder, and the game's first fsp-srv call
// listed them all again: a Moto g06 spent 8.5 s on the one and 7.5 on the other)
static struct { char *dir; Dir *root; double ms; int unread; } g_pre;

#ifndef _WIN32
static int count_tree(const Dir *d) {
    int n = d->nfiles;
    for (int i = 0; i < d->ndirs; i++) n += count_tree(d->dirs[i]);
    return n;
}
#endif

int romfs_prescan(const char *base_dir) {
#ifdef _WIN32
    return plat_count_files(base_dir);
#else
    if (scan_threads() <= 1) return plat_count_files(base_dir);  // (MHGU_PERF_ROMFS=0: counted now, scanned again later)
    int u0 = g_unread;
    uint64_t t0 = plat_now_ns();
    Dir *root = scan(base_dir, "", 0);
    if (!root) return 0;
    g_pre.ms = (plat_now_ns() - t0) / 1e6;
    g_pre.dir = strdup(base_dir), g_pre.root = root, g_pre.unread = g_unread - u0;
    return count_tree(root);
#endif
}

#ifndef _WIN32
// (MHGU_ROMFS_CHECK=1, a test) the tree the threads gave against 1.0.1's one-thread walk of the same folder, before any
// mod is merged: every folder by its path and every file by its host path and size, both sorted, compared line by line
typedef struct { char **v; int n, cap; } Lines;
static void tree_lines(const Dir *d, const char *at, Lines *l) {
    for (int i = 0; i < d->nfiles + d->ndirs; i++) {
        size_t n = 1300;
        char *s = malloc(n);
        if (i < d->nfiles) snprintf(s, n, "%s\t%llu", d->files[i]->path, (unsigned long long)d->files[i]->size);
        else snprintf(s, n, "%s%s/", at, d->dirs[i - d->nfiles]->name);
        if (l->n == l->cap) l->v = realloc(l->v, sizeof *l->v * (l->cap = l->cap ? l->cap * 2 : 4096));
        l->v[l->n++] = s;
        if (i >= d->nfiles) tree_lines(d->dirs[i - d->nfiles], s, l);
    }
}
static int by_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static void romfs_check(const Dir *root, const char *base_dir) {
    g_scan_one = true;
    uint64_t t0 = plat_now_ns();
    Dir *one = scan(base_dir, "", 0);
    double ms = (plat_now_ns() - t0) / 1e6;
    g_scan_one = false;
    Lines a = {0}, b = {0};
    tree_lines(root, "", &a);
    if (one) tree_lines(one, "", &b);
    qsort(a.v, a.n, sizeof *a.v, by_str), qsort(b.v, b.n, sizeof *b.v, by_str);
    int differ = a.n != b.n;
    for (int i = 0; i < a.n && i < b.n; i++)
        if (strcmp(a.v[i], b.v[i]) && differ++ < 3) LOG("[romfs] check: %s | %s\n", a.v[i], b.v[i]);
    LOG("[romfs] check: the threads' tree %s one thread's (%d and %d entries; one thread listed it in %.0f ms)\n",
        differ ? "DIFFERS from" : "is the same as", a.n, b.n, ms);
    for (int i = 0; i < a.n; i++) free(a.v[i]);
    for (int i = 0; i < b.n; i++) free(b.v[i]);
    free(a.v), free(b.v);  // (the one-thread tree itself is left: a test)
}
#endif

static void overlay_mod_name(const char *overlay, char *out, size_t outsz) {
    ModEntry installed[MODS_MAX];
    int count = mods_installed(installed, MODS_MAX);
    for (int i = 0; i < count; i++) {
        char path[1200];
        if (mods_romfs_of(installed[i].name, path, sizeof path) && !strcasecmp(path, overlay)) {
            snprintf(out, outsz, "%s", installed[i].name);
            return;
        }
    }
    const char *end = strrchr(overlay, '/');
#ifdef _WIN32
    const char *back = strrchr(overlay, '\\');
    if (!end || (back && back > end)) end = back;
#endif
    const char *name = end ? end + 1 : overlay;
    if (!strcasecmp(name, "romfs") && end) {
        char parent[1200];
        size_t len = (size_t)(end - overlay);
        if (len >= sizeof parent) len = sizeof parent - 1;
        memcpy(parent, overlay, len); parent[len] = 0;
        const char *parent_end = strrchr(parent, '/');
#ifdef _WIN32
        const char *parent_back = strrchr(parent, '\\');
        if (!parent_end || (parent_back && parent_back > parent_end)) parent_end = parent_back;
#endif
        name = parent_end ? parent_end + 1 : parent;
        snprintf(out, outsz, "%s", name);
        return;
    }
    snprintf(out, outsz, "%s", name);
}

static bool build(RomfsImage *im, const char *base_dir, const char *const *overlays, int noverlays, bool game) {
    int unread0 = g_unread;
    uint64_t t0 = plat_now_ns();
    Dir *root;
    double scan_ms;
    const bool pre = game && g_pre.root && !strcmp(g_pre.dir, base_dir);  // (scanned at the start: romfs_prescan)
    if (pre) root = g_pre.root, scan_ms = g_pre.ms, unread0 -= g_pre.unread, g_pre.root = NULL;
    else root = scan(base_dir, "", 0), scan_ms = (plat_now_ns() - t0) / 1e6;
    if (!root) {
        LOG("[romfs] cannot read %s\n", base_dir);
        diag_log_detail("[romfs] image build failed: root directory could not be scanned\n");
        return false;
    }
    uint64_t own = 0, movies = 0;
#ifndef _WIN32
    if (game && getenv("MHGU_ROMFS_CHECK")) romfs_check(root, base_dir);  // (a test: the threads' tree against one thread's)
#endif
    if (game) own_bytes(root, 0, false, &own, &movies);
    int unread_own = g_unread - unread0;
    arc_check_load();  // persistent ARC answer and base-table caches, before any parallel checks
    arc_resolutions_load();
    for (int i = 0; i < noverlays; i++) {
        atomic_store(&g_mods_done, 0);
        atomic_store(&g_mods_phase, MODS_READING);
        Dir *o = scan(overlays[i], "", 0);
        if (!o) { atomic_store(&g_mods_phase, MODS_IDLE); continue; }
        int files = 0, tex = 0;
        uint64_t bytes = 0, tex_bytes = 0;
        mod_bytes(o, &files, &bytes, &tex, &tex_bytes);
        atomic_store(&g_mods_total, files);
        atomic_store(&g_mods_done, 0);
        atomic_store(&g_mods_phase, MODS_APPLYING);
        ArcMergeStats arc_stats = {0};
        const char *partial_env = getenv("MHGU_FORGE_PARTIAL");
        Dir *partial = partial_env && *partial_env == '1' ? NULL : take_partial(o);
        char mod_name[128];
        overlay_mod_name(overlays[i], mod_name, sizeof mod_name);
        check_ahead(root, o, &arc_stats);
        int n = merge(root, o, &arc_stats, mod_name, "");
        if (partial) n += apply_partial(root, partial, overlays[i], mod_name, &arc_stats);
        atomic_store(&g_mods_phase, MODS_IDLE);
        LOG("[romfs] mod %s: %d files (%.1f MB)", overlays[i], n, bytes / 1048576.0);
        if (tex) LOG(", %d of them textures (%.1f MB as files; the GPU memory they take grows as they are drawn: the [mem] lines)",
                     tex, tex_bytes / 1048576.0);
        LOG("\n");
        if (arc_stats.arc_checked)
            diag_log_detail("[romfs] mod %s ARC checks: %d; partial merged: %d, skipped: %d\n",
                            overlays[i], arc_stats.arc_checked, arc_stats.partial_merged, arc_stats.partial_failed);
    }
    atomic_store(&g_mods_phase, MODS_IDLE);
    arc_partial_cache_save();  // keep the existing fallback cache for non-prechecked paths
    arc_check_save();
    sort_tree(root);
    Lists l = {0};
    l.dirs = malloc(sizeof *l.dirs * (l.cd = 64));
    l.dirs[l.nd++] = root;
    flatten(root, &l);

    uint32_t dsize = 0, fsize = 0;
    for (int i = 0; i < l.nd; i++) l.dirs[i]->off = dsize, dsize += 0x18 + align4((uint32_t)strlen(l.dirs[i]->name));
    for (int i = 0; i < l.nf; i++) l.files[i]->off = fsize, fsize += 0x20 + align4((uint32_t)strlen(l.files[i]->name));
    uint64_t data = 0;
    for (int i = 0; i < l.nf; i++) {
        data = align16(data);
        l.files[i]->data_off = data;
        l.files[i]->rpath = rel_path(l.files[i]);
        data += l.files[i]->size;
    }
    uint32_t nbd = bucket_count((uint32_t)l.nd), nbf = bucket_count((uint32_t)l.nf);
    uint64_t dhash_off = (DATA_START + data + 3) & ~3ull;
    uint64_t dmeta_off = dhash_off + 4ull * nbd, fhash_off = dmeta_off + dsize, fmeta_off = fhash_off + 4ull * nbf;
    im->tables_off = dhash_off;
    im->tables_size = fmeta_off + fsize - dhash_off;
    im->tables = calloc(1, im->tables_size);
    uint32_t *dbuckets = (uint32_t *)im->tables, *fbuckets = (uint32_t *)(im->tables + (fhash_off - dhash_off));
    uint8_t *dtab = im->tables + (dmeta_off - dhash_off), *ftab = im->tables + (fmeta_off - dhash_off);
    for (uint32_t i = 0; i < nbd; i++) dbuckets[i] = EMPTY;
    for (uint32_t i = 0; i < nbf; i++) fbuckets[i] = EMPTY;
    for (int i = 0; i < l.nd; i++) {
        Dir *d = l.dirs[i];
        uint8_t *e = dtab + d->off;
        uint32_t parent = d->parent ? d->parent->off : 0, nl = (uint32_t)strlen(d->name), sib = EMPTY;
        if (d->parent)
            for (int k = 0; k + 1 < d->parent->ndirs; k++)
                if (d->parent->dirs[k] == d) sib = d->parent->dirs[k + 1]->off;
        uint32_t h = name_hash(parent, d->name) % nbd;
        put32(e, parent);
        put32(e + 4, sib);
        put32(e + 8, d->ndirs ? d->dirs[0]->off : EMPTY);
        put32(e + 12, d->nfiles ? d->files[0]->off : EMPTY);
        put32(e + 16, dbuckets[h]);
        put32(e + 20, nl);
        memcpy(e + 0x18, d->name, nl);
        dbuckets[h] = d->off;
    }
    for (int i = 0; i < l.nf; i++) {
        File *f = l.files[i];
        uint8_t *e = ftab + f->off;
        uint32_t nl = (uint32_t)strlen(f->name), sib = EMPTY;
        for (int k = 0; k + 1 < f->parent->nfiles; k++)
            if (f->parent->files[k] == f) sib = f->parent->files[k + 1]->off;
        uint32_t h = name_hash(f->parent->off, f->name) % nbf;
        put32(e, f->parent->off);
        put32(e + 4, sib);
        put64(e + 8, f->data_off);
        put64(e + 16, f->size);
        put32(e + 24, fbuckets[h]);
        put32(e + 28, nl);
        memcpy(e + 0x20, f->name, nl);
        fbuckets[h] = f->off;
    }
    uint64_t hv[10] = {0x50, dhash_off, 4ull * nbd, dmeta_off, dsize, fhash_off, 4ull * nbf, fmeta_off, fsize, DATA_START};
    memcpy(im->hdr, hv, sizeof hv);
    im->size = fmeta_off + fsize;
    im->files = l.files;  // (flatten order is data order)
    im->nfiles = l.nf;
    free(l.dirs);
#ifdef _WIN32
    LOG("[romfs] %d files, %d folders, image %.1f GB (its folder listed in %.0f ms)\n", l.nf, l.nd, im->size / 1e9, scan_ms);
#else
    LOG("[romfs] %d files, %d folders, image %.1f GB (its folder listed in %.0f ms by %d thread%s%s)\n", l.nf, l.nd,
        im->size / 1e9, scan_ms, scan_threads(), scan_threads() > 1 ? "s" : "", pre ? ", as the game started" : "");
#endif
    diag_log_detail("[romfs] image built: %d files, %d directories, %.1f MB, scan %.1f ms, unread entries %d%s\n",
                    l.nf, l.nd, im->size / 1048576.0, scan_ms, g_unread - unread0, pre ? ", reused startup prescan" : "");
    if (!game) return true;
    // (version 1.4.0's is 12.3 GB, 1.4 of them its movies, and none of its files is empty. A copy cut short, with every
    // file there but some of them empty or short, starts and then fails in ways that look like the port's: a black
    // picture, a call to nothing, the game closing in one place (#106). The player is told once the game shows:
    // romfs_incomplete, overlay.cpp. Measured on the game's own folder, before the mods (a mod's files, smaller or larger,
    // moved the image's size either way), and without its movies: copies with them encoded again, smaller, play right
    // (a romfs of 11.0 GB, #171).)
    int empty = 0;
    size_t bl = strlen(base_dir);
    for (int i = 0; i < l.nf; i++)
        if (!l.files[i]->size && !strncmp(l.files[i]->path, base_dir, bl) && l.files[i]->path[bl] == '/' &&
            empty++ < 3)  // (a mod's may be empty)
            LOG("[romfs] WARNING: empty file %s\n", l.files[i]->rpath);
    bool short_own = own - movies < 10650000000ull;  // (the game's 10.92 GB but its movies, 2.5 % short)
    LOG("[romfs] the game's own files: %.2f GB, %.2f of them its movies%s\n", own / 1e9, movies / 1e9,
        movies < 1350000000ull && !short_own ? " (smaller than the game's 1.39: encoded again, they play)" : "");
    if (short_own) LOG("[romfs] WARNING: smaller than the game's 12.3 GB: some files are probably incomplete\n");
    if (empty) LOG("[romfs] WARNING: %d empty file(s): the copy is incomplete\n", empty);
    if (unread_own) LOG("[romfs] WARNING: %d file(s) or folder(s) of the game's could not be read\n", unread_own);
    diag_log_detail("[romfs] game image integrity: %.2f GB own, %.2f GB movies, %d empty, %d unread, short=%d\n",
                    own / 1e9, movies / 1e9, empty, unread_own, short_own);
    if (short_own || empty) g_short_gb = own / 1e9, g_short_empty = empty, g_short_size = short_own;
    {  // (each of them against version 1.4.0's size, on a thread of its own: verify.c verify_quick_start)
        const char **rel = malloc(sizeof *rel * (l.nf ? l.nf : 1)), **host = malloc(sizeof *host * (l.nf ? l.nf : 1));
        uint64_t *sz = malloc(sizeof *sz * (l.nf ? l.nf : 1));
        int n = 0;
        for (int i = 0; rel && host && sz && i < l.nf; i++)
            if (!strncmp(l.files[i]->path, base_dir, bl) && l.files[i]->path[bl] == '/')  // (the game's own, not a mod's)
                rel[n] = l.files[i]->rpath, host[n] = l.files[i]->path, sz[n] = l.files[i]->size, n++;
        const char *nq = getenv("MHGU_ROMFS_NOQUICK");  // (=1: not checked)
        if (rel && host && sz && !(nq && atoi(nq) > 0)) verify_quick_start(rel, host, sz, n);
        free(rel), free(host), free(sz);
    }
    const char *t = getenv("MHGU_ROMFS_SHORT");  // (test: the notice as if the copy were that many GB, e.g. 11.5)
    if (t && atof(t) > 0) g_short_gb = atof(t), g_short_size = true;
    return true;
}

bool romfs_incomplete(double *gb, int *empty) {
    if (gb) *gb = g_short_gb;
    if (empty) *empty = g_short_size ? 0 : g_short_empty;  // (short by size: the size is what the notice tells)
    return g_short_gb > 0;
}

bool romfs_open(const char *base_dir, const char *const *overlays, int noverlays) {
    return build(&g_main, base_dir, overlays, noverlays, true);
}

RomfsImage *romfs_image_open(const char *dir) {
    RomfsImage *im = calloc(1, sizeof *im);
    if (!build(im, dir, NULL, 0, false)) { free(im); return NULL; }
    return im;
}

uint64_t romfs_size(void) { return g_main.size; }
uint64_t romfs_image_size(const RomfsImage *im) { return im->size; }

// ---- host file descriptors (a small cache: the image has tens of thousands of files)
#define FDC 64
static struct { File *f; int fd; uint64_t used; } fdc[FDC];
static uint64_t fdc_clock;
static pthread_mutex_t fdc_lock = PTHREAD_MUTEX_INITIALIZER;

static void fdc_take(void) {
    if (HITCH_ON) hitch_mutex_lock(&fdc_lock, HC_FILE_LOCK);  // ((debug) MHGU_HITCHLOG: the waits, opens and reads timed)
    else pthread_mutex_lock(&fdc_lock);
}
static int fdc_find(File *f, int *oldest) {  // (fdc_lock held) f's slot, or -1 and the least used one
    int slot = -1, lru = 0;
    for (int i = 0; i < FDC; i++) {
        if (fdc[i].f == f) { slot = i; break; }
        if (fdc[i].used < fdc[lru].used) lru = i;
    }
    if (oldest) *oldest = lru;
    return slot;
}

static int64_t read_file(File *f, uint8_t *dst, uint64_t off, uint64_t n) {
    fdc_take();
    int oldest, slot = fdc_find(f, NULL), fd;
    if (slot >= 0) {
        fdc[slot].used = ++fdc_clock;
        fd = fdc[slot].fd;
        pthread_mutex_unlock(&fdc_lock);
    } else {
        // (opened with the lock let go: on a hard disk an open takes 20-30 ms, and every other file read - another game
        // thread's, the music's - waited that long for it; MHGU_HITCHLOG saw one wait 61 ms)
        pthread_mutex_unlock(&fdc_lock);
        bool profile = diag_detailed_log_enabled();
        uint64_t t0 = (HITCH_ON || profile) ? plat_now_ns() : 0;
        int mine = open(f->path, O_RDONLY | O_BINARY);
        uint64_t open_ns = (HITCH_ON || profile) ? plat_now_ns() - t0 : 0;
        if (mine < 0) LOG("[romfs] cannot open %s\n", f->path);
        if (HITCH_ON) hitch_add_label(HC_FILE_OPEN, open_ns, 0, f->rpath, -1);
        if (profile && mine >= 0) atomic_fetch_add_explicit(&f->asset_open_ns, open_ns, memory_order_relaxed);
        fdc_take();
        slot = fdc_find(f, &oldest);
        if (slot >= 0) {  // (another thread opened it meanwhile: its descriptor, ours closed)
            fdc[slot].used = ++fdc_clock;
            fd = fdc[slot].fd;
            pthread_mutex_unlock(&fdc_lock);
            if (mine >= 0) close(mine);
        } else {
            slot = oldest;
            if (fdc[slot].f && fdc[slot].fd >= 0) close(fdc[slot].fd);
            fdc[slot].f = f, fdc[slot].fd = mine, fdc[slot].used = ++fdc_clock;
            fd = mine;
            pthread_mutex_unlock(&fdc_lock);  // (pread doesn't move the file position: safe while others use it)
        }
    }
    if (fd < 0) return -1;
    bool profile = diag_detailed_log_enabled();
    uint64_t t0 = (HITCH_ON || profile) ? plat_now_ns() : 0;
    int64_t r = plat_pread(fd, dst, n, (off_t)off);
    uint64_t elapsed = (HITCH_ON || profile) ? plat_now_ns() - t0 : 0;
    if (HITCH_ON) hitch_add_label(HC_FILE_READ, elapsed, n, f->rpath, -1);
    if (profile) {
        atomic_fetch_add_explicit(&f->asset_reads, 1, memory_order_relaxed);
        if (r > 0) atomic_fetch_add_explicit(&f->asset_bytes, (uint64_t)r, memory_order_relaxed);
        atomic_fetch_add_explicit(&f->asset_read_ns, elapsed, memory_order_relaxed);
        uint64_t old = atomic_load_explicit(&f->asset_max_read_ns, memory_order_relaxed);
        while (elapsed > old && !atomic_compare_exchange_weak_explicit(&f->asset_max_read_ns, &old, elapsed,
                                                                         memory_order_relaxed, memory_order_relaxed)) {}
        asset_profile_maybe_log();
    }
    return r;
}

static int file_at(const RomfsImage *im, uint64_t rel) {  // index of the file whose padded data range holds rel, or -1
    int lo = 0, hi = im->nfiles - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (im->files[mid]->data_off <= rel) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return best;
}

const char *romfs_file_at(uint64_t off) {
    if (off < DATA_START) return NULL;
    int i = file_at(&g_main, off - DATA_START);
    return i >= 0 && off - DATA_START < g_main.files[i]->data_off + g_main.files[i]->size ? g_main.files[i]->rpath : NULL;
}

const char *romfs_host_path(const char *rpath) {
    while (*rpath == '/') rpath++;
    for (int i = 0; i < g_main.nfiles; i++)  // (rare: movies)
        if (!strcasecmp(g_main.files[i]->rpath, rpath)) return g_main.files[i]->path;
    return NULL;
}

uint64_t romfs_image_read(const RomfsImage *im, uint8_t *dst, uint64_t off, uint64_t size) {
    if (off >= im->size) return 0;
    if (off + size > im->size) size = im->size - off;
    uint64_t done = 0;
    while (done < size) {
        uint64_t o = off + done, n = size - done;
        if (o < DATA_START) {  // header
            if (n > DATA_START - o) n = DATA_START - o;
            memcpy(dst + done, im->hdr + o, n);
        } else if (o >= im->tables_off) {  // tables
            memcpy(dst + done, im->tables + (o - im->tables_off), n);
        } else {  // file data (and the padding between files)
            if (o + n > im->tables_off) n = im->tables_off - o;
            uint64_t rel = o - DATA_START;
            int i = file_at(im, rel);
            File *f = i >= 0 ? im->files[i] : NULL;
            if (f && rel < f->data_off + f->size) {
                uint64_t in = rel - f->data_off, avail = f->size - in;
                if (n > avail) n = avail;
                int64_t r = read_file(f, dst + done, in, n);
                if (r < 0) r = 0;
                if ((uint64_t)r < n) memset(dst + done + r, 0, n - r);
            } else {  // padding up to the next file
                uint64_t next = i + 1 < im->nfiles ? im->files[i + 1]->data_off : im->tables_off - DATA_START;
                if (n > next - rel) n = next - rel;
                memset(dst + done, 0, n);
            }
        }
        done += n;
    }
    return done;
}

uint64_t romfs_read(uint8_t *dst, uint64_t off, uint64_t size) { return romfs_image_read(&g_main, dst, off, size); }
