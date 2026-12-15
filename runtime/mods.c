// Mod folders (mods.h).
#include "mods.h"
#include "modorder.h"
#include "forge.h"

#include <ctype.h>
#include <errno.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "interp.h"
#include "rt.h"
#include "diag.h"
#include "../updater/updater.h"  // SHA-256 for matching move-affecting mod content between peers

static bool is_dir(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

void mods_make_dir(void) {
    if (!is_dir(mods_dir())) mkdir(mods_dir(), 0755);
}

#define MAX_MODS 256
#define MOVESYNC_MAX_COMPONENTS 512
static char *g_names[MAX_MODS];
static int g_nmods = -1;

typedef struct {
    char name[320];
    char sha256_prefix[17];
    int files;
    uint64_t bytes;
} MoveSyncFingerprintComponent;

static MoveSyncFingerprintComponent g_movesync_components[MOVESYNC_MAX_COMPONENTS];
static int g_movesync_component_count;
static char g_movesync_aggregate[65];
static int g_movesync_fingerprint_mods, g_movesync_fingerprint_plugins, g_movesync_fingerprint_files;
static uint64_t g_movesync_fingerprint_bytes;
static bool g_movesync_fingerprint_valid;

// Only Forge plugins explicitly listed by an enabled mod's movesync.txt affect the visual-sync fingerprint.
// Unlisted HUD, skin, and quality-of-life plugins must not block peers with the same moveset.
#define MOVESYNC_PLUGIN_NAME_MAX 256
static char g_movesync_plugin_names[MOVESYNC_MAX_COMPONENTS][MOVESYNC_PLUGIN_NAME_MAX];
static bool g_movesync_plugin_seen[MOVESYNC_MAX_COMPONENTS];
static int g_movesync_plugin_name_count;

static void list_mods(void) {
    if (g_nmods >= 0) return;
    g_nmods = 0;
    ModEntry all[MODS_MAX];
    int n = mods_installed(all, MODS_MAX);
    for (int i = 0; i < n; i++)
        if (all[i].on) g_names[g_nmods++] = strdup(all[i].name);
    char path[1100];
    snprintf(path, sizeof path, "%s/load_order.txt", mods_dir());
    struct stat st;
    if (!stat(path, &st)) LOG("[mods] %d mod(s) loading, in the order of %s\n", g_nmods, path);
    diag_log_detail("[mods] load order resolved: %d enabled mod(s), load-order file %s\n",
                    g_nmods, !stat(path, &st) ? "present" : "missing (default order)");
}

bool mods_loaded(const char *name) {  // (the list made at the start, fixed from then on)
    for (int i = 0; i < g_nmods; i++)
        if (!strcmp(g_names[i], name)) return true;
    return false;
}

int mods_load_order_index(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < g_nmods; i++)
        if (!strcmp(g_names[i], name)) return i;
    return -1;
}

int mods_romfs_layers(const char **out, int max) {
    list_mods();
    int k = 0;
    for (int i = 0; i < g_nmods && k < max; i++) {
        char mod[1100], path[1100];
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!is_dir(mod)) { LOG("[mods] %s: no such folder in %s\n", g_names[i], mods_dir()); continue; }
        if (!mods_romfs_of(g_names[i], path, sizeof path)) continue;
        out[k++] = strdup(path);
        LOG("[mods] %s: romfs %s\n", g_names[i], path);
    }
    return k;
}

// ------------------------------------------------------------------ exefs modules
const char *mods_exefs_file(const char *name, char *path, size_t n, bool (*skip)(const char *path, const char *mod)) {
    list_mods();
    const char *found = NULL;
    for (int i = 0; i < g_nmods; i++) {
        char mod[1100], ex[1100], p[1300];
        struct stat st;
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!mods_find_dir(mod, "exefs", 3, ex, sizeof ex)) continue;
        snprintf(p, sizeof p, "%s/%s", ex, name);
        if (stat(p, &st) || !S_ISREG(st.st_mode) || (skip && skip(p, g_names[i]))) continue;
        if (found) LOG("[mods] %s and %s both have exefs/%s: %s's is used\n", found, g_names[i], name, g_names[i]);
        found = g_names[i];
        snprintf(path, n, "%s", p);
    }
    return found;
}

// ------------------------------------------------------------------ exefs patches
typedef struct {
    Module *m;
    const char *mod, *file;
    int data, code, bad;
} Apply;

// Patches of main's or sdk's code, for mods_patch_code
typedef struct { Module *m; uint32_t off, len; uint8_t *bytes; const char *mod, *file; } Pending;
static Pending *pending;
static int npending, pending_cap;

// One patch: `len` bytes at offset `off` of the module's memory image. Bytes after the code, in the room up to the
// read-only data (the rest of the code's last page, where patches put new code - a "code cave" the patched code jumps
// to), are code too: they run in the interpreter when the patched code jumps there.
static void apply(Apply *a, uint32_t off, const uint8_t *bytes, uint32_t len) {
    Module *m = a->m;
    if (!len) return;
    if ((uint64_t)off + len > m->size) { a->bad++; return; }
    bool compiled = m == &g_modules[0] || m == &g_modules[1];  // (a subsdk's code is interpreted: it just changes)
    uint32_t text_end = m->text_off + m->text_size;
    if (compiled && off >= text_end && off < m->ro_off) {  // only in the room after the code: new code, in place now
        memcpy(G2H(m->base + off), bytes, len);
        interp_add_range(m->base + off, m->base + off + len);
        a->code++;
        return;
    }
    if (compiled && off < text_end && off + len > m->text_off) {  // code: see mods_patch_code
        if (npending == pending_cap) {
            pending_cap = pending_cap ? 2 * pending_cap : 256;
            pending = realloc(pending, pending_cap * sizeof *pending);
        }
        Pending *p = &pending[npending++];
        p->m = m, p->off = off, p->len = len, p->bytes = malloc(len), p->mod = a->mod, p->file = a->file;
        memcpy(p->bytes, bytes, len);
        a->code++;
        return;
    }
    memcpy(G2H(m->base + off), bytes, len);
    a->data++;
}

static uint32_t ror32(uint32_t v, unsigned r) { return r ? v >> r | v << (32 - r) : v; }
// An ARM data-processing immediate (8 bits rotated right by an even amount) for v
static bool arm_imm(uint32_t v, uint32_t *enc) {
    for (unsigned rot = 0; rot < 16; rot++) {
        uint32_t x = rot ? v << (2 * rot) | v >> (32 - 2 * rot) : v;
        if (x < 256) { *enc = rot << 8 | x; return true; }
    }
    return false;
}

// A patched word at a that leads into a mod's subsdk the loader placed elsewhere than the game's layout (loader_moved):
// a B / BL, an `add` / `sub pc, pc, #imm` (MH4U Port's hooks) or a pc-relative offset (a literal the code adds to
// pc, from up to 4 KiB before it) moved by the same difference. 1: moved, 0: not one of those, -1: can't be encoded.
static int retarget(uint32_t a, uint32_t *w) {
    uint32_t v = *w, enc;
    int32_t shift;
    if (v >> 28 != 0xF && (v & 0x0E000000) == 0x0A000000) {
        uint32_t t = a + 8 + (uint32_t)((int32_t)(v << 8) >> 6);
        if (!loader_moved(t, 0, &shift)) return 0;
        int32_t d = (int32_t)(t + (uint32_t)shift - (a + 8));
        if (d < -0x2000000 || d >= 0x2000000) return -1;
        *w = (v & 0xFF000000) | ((uint32_t)d >> 2 & 0xFFFFFF);
        return 1;
    }
    if ((v & 0x0FFFF000) == 0x028FF000 || (v & 0x0FFFF000) == 0x024FF000) {
        uint32_t imm = ror32(v & 0xFF, 2 * (v >> 8 & 15));
        uint32_t t = a + 8 + ((v & 0x0FFFF000) == 0x028FF000 ? imm : 0u - imm);
        if (!loader_moved(t, 0, &shift)) return 0;
        int32_t d = (int32_t)(t + (uint32_t)shift - (a + 8));
        if (!arm_imm(d < 0 ? 0u - (uint32_t)d : (uint32_t)d, &enc)) return -1;
        *w = (v & 0xF0000000) | (d < 0 ? 0x024FF000 : 0x028FF000) | enc;
        return 1;
    }
    if (!loader_moved(a + v, 0x1000, &shift)) return 0;
    *w = v + (uint32_t)shift;
    return 1;
}

// The patches of main's and sdk's code: the bytes go into memory now (jumps and offsets into a subsdk retargeted),
// and every function they touch runs in the interpreter from now on (dispatch_interpret, as a cheat's changes do),
// which reads them there.
void mods_patch_code(void) {
    int words = 0, fns = 0, moved = 0, failed = 0, refused = 0;
    for (int i = 0; i < npending; i++) {
        Pending *p = &pending[i];
        const Module *m = p->m;
        uint32_t a = m->base + p->off;
        for (uint32_t k = (4 - (a & 3)) & 3; k + 4 <= p->len; k += 4) {
            uint32_t w;
            memcpy(&w, p->bytes + k, 4);
            int r = retarget(a + k, &w);
            if (r < 0) LOG("[mods] %s: %s: the jump at %s+%x into a moved subsdk can't be encoded there (left as it is)\n",
                           p->mod, p->file, m->name, a + k - m->base);
            moved += r > 0, failed += r < 0;
            memcpy(p->bytes + k, &w, 4);
        }
        memcpy(G2H(a), p->bytes, p->len);
        uint32_t last = 0, text_end = m->base + m->text_off + m->text_size;
        for (uint32_t w = a & ~3u; w < a + p->len; w += 4, words++) {
            if (w >= text_end) {  // (on past the code, into the room after it: new code)
                interp_add_range(w, w + 4);
                continue;
            }
            uint32_t next, entry = dispatch_function_at(w, &next);
            if (!entry || entry == last) continue;
            last = entry;
            int r = dispatch_interpret(entry, next ? next : m->base + m->text_off + m->text_size);
            fns += r > 0;
            refused += r < 0;
            if (r < 0) LOG("[mods] %s: %s: the function at %s+%x can't run in the interpreter: the patch at %s+%x has no effect\n",
                           p->mod, p->file, m->name, entry - m->base, m->name, a - m->base);
        }
        free(p->bytes);
        bool last_of_file = i + 1 == npending || pending[i + 1].file != p->file;
        if (!last_of_file) continue;
        LOG("[mods] %s: %s: %d word(s) of code patched, %d function(s) run in the interpreter now", p->mod, p->file,
            words, fns);
        if (moved || failed) LOG(", %d jump(s) / offset(s) into a moved subsdk retargeted%s", moved, failed ? " (some failed)" : "");
        if (refused)
            LOG(", %d function(s) refused: the interpreter is full (%d run in it), their patches have no effect",
                refused, dispatch_interpreted_count());
        LOG("\n");
        diag_log_detail("[mods] code patch %s/%s: %d words, %d functions interpreted, %d jumps retargeted, %d failed retargets\n",
                        p->mod, p->file, words, fns, moved, failed);
        words = fns = moved = failed = refused = 0;
    }
    free(pending);
    pending = NULL, npending = pending_cap = 0;
}

// A mod's whole module in place of the game's (loader.c replace_from_mod): each run of bytes that differ, as a patch.
// counts: [0] data, [1] code, [2] outside the module.
void mods_patch_bytes(Module *m, const char *mod, const char *file, uint32_t off, const uint8_t *bytes, uint32_t len,
                      int counts[3]) {
    Apply a = {m, mod, file, 0, 0, 0};
    apply(&a, off, bytes, len);
    counts[0] += a.data, counts[1] += a.code, counts[2] += a.bad;
}

// Mods with a part the port can't use (an exefs/main of another layout): for the Mods tab
#define MAX_REFUSED 16
static struct { char mod[128], what[32]; } refused[MAX_REFUSED];
static int nrefused;
void mods_note_refused(const char *mod, const char *what) {
    if (nrefused == MAX_REFUSED) return;
    snprintf(refused[nrefused].mod, sizeof refused[nrefused].mod, "%s", mod);
    snprintf(refused[nrefused].what, sizeof refused[nrefused].what, "exefs/%s", what);
    nrefused++;
}
const char *mods_refused_part(const char *mod) {
    for (int i = 0; i < nrefused; i++)
        if (!strcmp(refused[i].mod, mod)) return refused[i].what;
    return NULL;
}

static int hexval(int c) { return isdigit(c) ? c - '0' : isxdigit(c) ? (tolower(c) - 'a' + 10) : -1; }

// Leading hex digits of `s` as a build id prefix: does it match `id`? (Patches name or tag a shortened id.)
static bool id_matches(const char *s, const uint8_t id[32]) {
    int n = 0;
    for (; hexval(s[n]) >= 0 && n < 64; n++)
        if (hexval(s[n]) != ((id[n / 2] >> (n & 1 ? 0 : 4)) & 15)) return false;
    return n >= 16;  // (at least 8 bytes of the id)
}

// IPSwitch text patches: "@nsobid-<id>", "@flag offset_shift <n>", "@little-endian" / "@big-endian",
// "@enabled" / "@disabled" blocks of "<hex offset> <hex bytes | "string">" lines, "@stop", // comments.
// Offsets + offset_shift are IPS offsets (the NSO file's 0x100-byte header included).
static void pchtxt(Apply *a, const char *path, const uint8_t id[32]) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[4096];
    bool ours = false, on = false, le = false;
    long shift = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        char *cm = strstr(s, "//");
        if (cm) *cm = 0;
        s[strcspn(s, "\r\n")] = 0;
        if (!*s) continue;
        if (!strncasecmp(s, "@nsobid-", 8)) { ours = id_matches(s + 8, id); continue; }
        if (!strncasecmp(s, "@flag", 5)) {
            char key[64];
            long v;
            if (sscanf(s + 5, "%63s %li", key, &v) == 2 && !strcasecmp(key, "offset_shift")) shift = v;
            continue;
        }
        if (!strncasecmp(s, "@little-endian", 14)) { le = true; continue; }
        if (!strncasecmp(s, "@big-endian", 11)) { le = false; continue; }
        if (!strncasecmp(s, "@enabled", 8)) { on = true; continue; }
        if (!strncasecmp(s, "@disabled", 9)) { on = false; continue; }
        if (!strncasecmp(s, "@stop", 5)) break;
        if (*s == '@' || !ours || !on) continue;
        char *end;
        unsigned long off = strtoul(s, &end, 16);
        if (end == s || !isspace((unsigned char)*end)) continue;
        while (isspace((unsigned char)*end)) end++;
        uint8_t buf[2048];
        uint32_t n = 0;
        if (*end == '"') {  // a string, written without its terminator
            for (char *q = end + 1; *q && *q != '"' && n < sizeof buf; q++) {
                if (*q == '\\' && q[1]) {
                    q++;
                    buf[n++] = *q == 'n' ? '\n' : *q == 't' ? '\t' : *q == '0' ? 0 : (uint8_t)*q;
                } else {
                    buf[n++] = (uint8_t)*q;
                }
            }
        } else {
            for (char *q = end; hexval(q[0]) >= 0 && hexval(q[1]) >= 0 && n < sizeof buf; q += 2)
                buf[n++] = (uint8_t)(hexval(q[0]) << 4 | hexval(q[1]));
            if (le)
                for (uint32_t i = 0; i < n / 2; i++) { uint8_t t = buf[i]; buf[i] = buf[n - 1 - i]; buf[n - 1 - i] = t; }
        }
        long ips = (long)off + shift;
        if (ips < 0x100) { a->bad++; continue; }
        apply(a, (uint32_t)(ips - 0x100), buf, n);
    }
    fclose(f);
}

// IPS ("PATCH", 24-bit offsets, "EOF") and IPS32 ("IPS32", 32-bit offsets, "EEOF"); offsets include the NSO's
// 0x100-byte header. A size of 0 is a run of one byte.
static void ips(Apply *a, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(len > 0 ? len : 1);
    long got = (long)fread(b, 1, len, f);
    fclose(f);
    bool i32 = got >= 5 && !memcmp(b, "IPS32", 5);
    if (!i32 && (got < 5 || memcmp(b, "PATCH", 5))) { a->bad++; free(b); return; }
    int ow = i32 ? 4 : 3;
    long p = 5;
    while (p + ow <= got) {
        if (!memcmp(b + p, i32 ? "EEOF" : "EOF", ow)) break;
        uint32_t off = 0;
        for (int i = 0; i < ow; i++) off = off << 8 | b[p + i];
        p += ow;
        if (p + 2 > got) break;
        uint32_t size = (uint32_t)b[p] << 8 | b[p + 1];
        p += 2;
        uint8_t *data = b + p, run[0x10000];
        if (!size) {
            if (p + 3 > got) break;
            size = (uint32_t)b[p] << 8 | b[p + 1];
            memset(run, b[p + 2], size);
            data = run;
            p += 3;
        } else {
            if (p + size > got) break;
            p += size;
        }
        if (off < 0x100) { a->bad++; continue; }
        apply(a, off - 0x100, data, size);
    }
    free(b);
}

void mods_patch_module(Module *m, const uint8_t build_id[32]) {
    list_mods();
    for (int i = 0; i < g_nmods; i++) {
        char mod[1100], ex[1100];
        snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (!mods_find_dir(mod, "exefs", 3, ex, sizeof ex)) continue;
        DIR *d = opendir(ex);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            const char *dot = strrchr(e->d_name, '.');
            if (!dot) continue;
            char path[1300];
            snprintf(path, sizeof path, "%s/%s", ex, e->d_name);
            Apply a = {m, g_names[i], strdup(e->d_name), 0, 0, 0};  // (the name stays: mods_patch_code logs it)
            if (!strcasecmp(dot, ".pchtxt")) pchtxt(&a, path, build_id);
            else if (!strcasecmp(dot, ".ips") && id_matches(e->d_name, build_id)) ips(&a, path);
            if (!a.data && !a.code && !a.bad) {  // (for another module or version)
                free((char *)a.file);
                continue;
            }
            LOG("[mods] %s: %s for %s: %d data patch(es) applied", a.mod, a.file, m->name, a.data);
            if (a.code) LOG(", %d code patch(es) (applied once the game's code is set up)", a.code);
            if (a.bad) LOG(", %d outside the module (ignored)", a.bad);
            LOG("\n");
            diag_log_detail("[mods] exefs patch %s for %s: data %d, code %d, out-of-range %d\n",
                            a.mod, m->name, a.data, a.code, a.bad);
        }
        closedir(d);
    }
}


// ------------------------------------------------------------------ multiplayer moveset fingerprint
// Hash standard hunter command/motion/quest/weapon ARC assets automatically. Custom Forge plugins and ExeFS patches
// are included only when the mod declares their paths in movesync.txt; blindly hashing every plugin rejected peers
// whose only differences were cosmetic, HUD, or quality-of-life plugins. Move-mod relative load order is preserved.
#define MOVESYNC_HASH_FILES 8192
#define MOVESYNC_HASH_BYTES (512ull * 1024ull * 1024ull)
#define MOVESYNC_HASH_DEPTH 24
#define MOVESYNC_HASH_TOTAL_FILES 16384
#define MOVESYNC_HASH_TOTAL_BYTES (768ull * 1024ull * 1024ull)

static int cmp_name_ptr(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

// Forge only loads NROs directly inside this directory. A movesync.txt entry for
// one of those files is redundant because the effective loaded NRO is hashed below.
static bool movesync_is_forge_plugin_rel(const char *rel) {
    static const char prefix[] = "romfs/nativeNX/plugins/";
    if (!rel || strncasecmp(rel, prefix, sizeof prefix - 1)) return false;
    const char *name = rel + sizeof prefix - 1;
    if (!*name || strchr(name, '/')) return false;
    const char *dot = strrchr(name, '.');
    return dot && !strcasecmp(dot, ".nro");
}

static bool movesync_hash_file(Sha256 *hash, const char *path, const char *rel,
                              int *files, uint64_t *bytes) {
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode)) return false;
    if (st.st_size < 0 || *bytes > MOVESYNC_HASH_BYTES ||
        (uint64_t)st.st_size > MOVESYNC_HASH_BYTES - *bytes || *files >= MOVESYNC_HASH_FILES) return false;
    const uint8_t marker = 0x46;
    uint8_t size_le[8];
    uint64_t sz = (uint64_t)st.st_size;
    for (int k = 0; k < 8; k++) size_le[k] = (uint8_t)(sz >> (8 * k));
    sha256_update(hash, &marker, 1);
    sha256_update(hash, rel, strlen(rel) + 1);
    sha256_update(hash, size_le, sizeof size_le);

    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t buf[65536];
    uint64_t read_total = 0;
    bool ok = true;
    while (ok) {
        size_t got = fread(buf, 1, sizeof buf, f);
        if (got) { sha256_update(hash, buf, got); read_total += got; }
        if (got < sizeof buf) { if (ferror(f)) ok = false; break; }
    }
    fclose(f);
    if (!ok || read_total != sz) return false;
    (*files)++;
    *bytes += sz;
    return true;
}

static bool movesync_hash_tree(Sha256 *hash, const char *dir, const char *rel, int depth,
                               int *files, uint64_t *bytes) {
    if (depth > MOVESYNC_HASH_DEPTH || *files > MOVESYNC_HASH_FILES ||
        *bytes > MOVESYNC_HASH_BYTES) return false;
    DIR *d = opendir(dir);
    if (!d) {
        struct stat st;
        return stat(dir, &st) != 0 && errno == ENOENT;
    }
    char **names = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    bool ok = true;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) {
            int next = cap ? cap * 2 : 32;
            char **v = realloc(names, sizeof *v * (size_t)next);
            if (!v) { ok = false; break; }
            names = v, cap = next;
        }
        names[n] = strdup(e->d_name);
        if (!names[n++]) { ok = false; break; }
    }
    closedir(d);
    if (ok) qsort(names, (size_t)n, sizeof *names, cmp_name_ptr);
    for (int i = 0; ok && i < n; i++) {
        char path[1800], child[1800];
        int pn = snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        int rn = snprintf(child, sizeof child, "%s%s%s", rel, *rel ? "/" : "", names[i]);
        if (pn < 0 || (size_t)pn >= sizeof path || rn < 0 || (size_t)rn >= sizeof child) { ok = false; break; }
        struct stat st;
        if (stat(path, &st)) { ok = false; break; }
        if (S_ISDIR(st.st_mode))
            ok = movesync_hash_tree(hash, path, child, depth + 1, files, bytes);
        else if (S_ISREG(st.st_mode)) {
            if (movesync_is_forge_plugin_rel(child)) continue;  // hashed from Forge's effective loaded-plugin list
            ok = movesync_hash_file(hash, path, child, files, bytes);
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    return ok;
}

// ArcBarber layout is nativeNX/partial/<group>/<path under nativeNX>. Only the same
// hunter-motion ARC roots used above participate in Move Sync compatibility.
static bool movesync_hash_partial(Sha256 *hash, const char *partial, int *files, uint64_t *bytes) {
    static const char *const parts[] = {
        "arc/player/cmd", "arc/player/mot", "arc/player/quest", "arc/player/weapon", "arc/weapon"
    };
    DIR *d = opendir(partial);
    if (!d) {
        struct stat st;
        return stat(partial, &st) != 0 && errno == ENOENT;
    }

    char **names = NULL;
    int n = 0, cap = 0;
    struct dirent *e;
    bool ok = true;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        if (n == cap) {
            int next = cap ? cap * 2 : 16;
            char **v = realloc(names, sizeof *v * (size_t)next);
            if (!v) { ok = false; break; }
            names = v, cap = next;
        }
        names[n] = strdup(e->d_name);
        if (!names[n++]) { ok = false; break; }
    }
    closedir(d);
    if (ok) qsort(names, (size_t)n, sizeof *names, cmp_name_ptr);

    for (int i = 0; ok && i < n; i++) {
        char group[1800];
        int gn = snprintf(group, sizeof group, "%s/%s", partial, names[i]);
        if (gn < 0 || (size_t)gn >= sizeof group) { ok = false; break; }
        struct stat st;
        if (stat(group, &st)) { ok = false; break; }
        if (!S_ISDIR(st.st_mode)) { ok = false; break; }
        for (size_t k = 0; ok && k < sizeof parts / sizeof parts[0]; k++) {
            char path[2200], rel[900];
            int pn = snprintf(path, sizeof path, "%s/%s", group, parts[k]);
            int rn = snprintf(rel, sizeof rel, "nativeNX/partial/%s/%s", names[i], parts[k]);
            if (pn < 0 || (size_t)pn >= sizeof path || rn < 0 || (size_t)rn >= sizeof rel)
                ok = false;
            else
                ok = movesync_hash_tree(hash, path, rel, 0, files, bytes);
        }
    }
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
    return ok;
}

// Extra executable content that changes hunter motion must be declared in <mod>/movesync.txt.
// Each non-comment line is a path relative to the mod folder, e.g. romfs/nativeNX/plugins/my_moves.nro
// or exefs/my_moves.pchtxt. Entries are sorted before hashing.
#define MOVESYNC_MANIFEST_MAX 128
#define MOVESYNC_MANIFEST_LINE 512

static bool movesync_note_plugin_manifest(const char *rel) {
    const char *base = strrchr(rel, '/');
    const char *name = base ? base + 1 : rel;
    size_t n = strlen(name);
    if (!n || n >= MOVESYNC_PLUGIN_NAME_MAX) return false;
    for (int i = 0; i < g_movesync_plugin_name_count; i++)
        if (!strcasecmp(g_movesync_plugin_names[i], name)) return true;
    if (g_movesync_plugin_name_count >= MOVESYNC_MAX_COMPONENTS) return false;
    memcpy(g_movesync_plugin_names[g_movesync_plugin_name_count], name, n + 1);
    g_movesync_plugin_seen[g_movesync_plugin_name_count] = false;
    g_movesync_plugin_name_count++;
    return true;
}

static int movesync_declared_plugin_index(const char *name) {
    for (int i = 0; i < g_movesync_plugin_name_count; i++)
        if (!strcasecmp(g_movesync_plugin_names[i], name)) return i;
    return -1;
}

static bool movesync_manifest_path(char *path) {
    if (!path || !*path || path[0] == '/' || path[0] == '\\' || strchr(path, ':')) return false;
    for (char *p = path; *p; p++) {
        if (*p == '\\') *p = '/';
        if ((unsigned char)*p < 0x20 || *p == 0x7f) return false;
    }
    const char *part = path;
    for (const char *p = path;; p++) {
        if (*p == '/' || !*p) {
            size_t n = (size_t)(p - part);
            if (!n || (n == 1 && part[0] == '.') ||
                (n == 2 && part[0] == '.' && part[1] == '.')) return false;
            if (!*p) break;
            part = p + 1;
        }
    }
    return true;
}

static bool movesync_hash_manifest(Sha256 *hash, const char *mod, int *files, uint64_t *bytes) {
    char manifest[1400];
    int npath = snprintf(manifest, sizeof manifest, "%s/movesync.txt", mod);
    if (npath < 0 || (size_t)npath >= sizeof manifest) return false;
    FILE *f = fopen(manifest, "re");
    if (!f) return errno == ENOENT;

    char *entries[MOVESYNC_MANIFEST_MAX] = {0};
    int count = 0;
    bool ok = true;
    char line[MOVESYNC_MANIFEST_LINE];
    while (fgets(line, sizeof line, f)) {
        size_t len = strlen(line);
        if (len && line[len - 1] != '\n' && !feof(f)) { ok = false; break; }
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                       isspace((unsigned char)line[len - 1]))) line[--len] = 0;
        char *entry = line;
        while (*entry && isspace((unsigned char)*entry)) entry++;
        if (!*entry || *entry == '#' || *entry == ';') continue;
        if (!movesync_manifest_path(entry)) { ok = false; break; }
        if (movesync_is_forge_plugin_rel(entry)) {
            if (!movesync_note_plugin_manifest(entry)) { ok = false; break; }
            continue;  // hash the effective loaded NRO below, in Forge's actual load order
        }
        if (count >= MOVESYNC_MANIFEST_MAX) { ok = false; break; }
        entries[count] = strdup(entry);
        if (!entries[count++]) { ok = false; break; }
    }
    if (ferror(f)) ok = false;
    fclose(f);
    if (ok) qsort(entries, (size_t)count, sizeof *entries, cmp_name_ptr);
    for (int i = 0; ok && i < count; i++) {
        if (i && !strcmp(entries[i], entries[i - 1])) continue;
        char path[1800];
        int pn = snprintf(path, sizeof path, "%s/%s", mod, entries[i]);
        if (pn < 0 || (size_t)pn >= sizeof path) { ok = false; break; }
        struct stat st;
        if (stat(path, &st)) { ok = false; break; }
        if (S_ISDIR(st.st_mode))
            ok = movesync_hash_tree(hash, path, entries[i], 0, files, bytes);
        else if (S_ISREG(st.st_mode))
            ok = movesync_hash_file(hash, path, entries[i], files, bytes);
        else
            ok = false;
    }
    for (int i = 0; i < count; i++) free(entries[i]);
    return ok;
}

// Fingerprint only the effective loaded Forge plugins declared in enabled mods' movesync.txt manifests.
// Hash the complete raw NRO bytes in Forge's actual plugin load order; unrelated plugins are ignored.
// rgs_probe.nro is diagnostic-only and intentionally does not gate visual motion sync.
static bool movesync_hash_loaded_plugins(Sha256 *all, int *included, int *total_files,
                                         uint64_t *total_bytes, bool log_details) {
    int count = forge_movesync_plugin_count();
    if (count < 0) return false;
    for (int i = 0; i < count; i++) {
        const char *path = forge_movesync_plugin_path(i);
        const char *base = path ? strrchr(path, '/') : NULL;
        const char *name = base ? base + 1 : path;
        if (!path || !name || !*name) return false;
        if (!strcasecmp(name, "rgs_probe.nro")) continue;
        int declared = movesync_declared_plugin_index(name);
        if (declared < 0) continue;

        char rel[384];
        int rn = snprintf(rel, sizeof rel, "forge/plugins/%s", name);
        if (rn < 0 || (size_t)rn >= sizeof rel) return false;

        Sha256 one;
        sha256_init(&one);
        int files = 0;
        uint64_t bytes = 0;
        if (!movesync_hash_file(&one, path, rel, &files, &bytes)) {
            if (diag_detailed_log_enabled())
                diag_log_detail("[movesync] cannot fingerprint loaded Forge plugin %s; visual sync disabled\n", name);
            else if (log_details)
                LOG("[movesync] cannot fingerprint loaded Forge plugin %s; visual sync disabled\n", name);
            return false;
        }
        if (files > MOVESYNC_HASH_TOTAL_FILES - *total_files ||
            bytes > MOVESYNC_HASH_TOTAL_BYTES - *total_bytes ||
            g_movesync_component_count >= MOVESYNC_MAX_COMPONENTS) {
            if (diag_detailed_log_enabled())
                diag_log_detail("[movesync] loaded Forge plugin fingerprint limit exceeded at %s; visual sync disabled\n", name);
            else if (log_details)
                LOG("[movesync] loaded Forge plugin fingerprint limit exceeded at %s; visual sync disabled\n", name);
            return false;
        }

        char part[65];
        sha256_hex(&one, part);
        MoveSyncFingerprintComponent *component =
            &g_movesync_components[g_movesync_component_count++];
        snprintf(component->name, sizeof component->name, "plugin:%s", name);
        snprintf(component->sha256_prefix, sizeof component->sha256_prefix, "%.16s", part);
        component->files = files;
        component->bytes = bytes;

        uint8_t order[4] = {(uint8_t)*included, (uint8_t)(*included >> 8),
                            (uint8_t)(*included >> 16), (uint8_t)(*included >> 24)};
        sha256_update(all, order, sizeof order);
        sha256_update(all, part, sizeof part);
        (*included)++;
        (*total_files) += files;
        (*total_bytes) += bytes;
        g_movesync_fingerprint_plugins++;
        g_movesync_plugin_seen[declared] = true;
    }
    for (int i = 0; i < g_movesync_plugin_name_count; i++) {
        if (!g_movesync_plugin_seen[i]) {
            if (diag_detailed_log_enabled())
                diag_log_detail("[movesync] declared Forge plugin %s is not in the effective loaded-plugin list; visual sync disabled\n",
                                g_movesync_plugin_names[i]);
            else if (log_details)
                LOG("[movesync] declared Forge plugin %s is not in the effective loaded-plugin list; visual sync disabled\n",
                    g_movesync_plugin_names[i]);
            return false;
        }
    }
    return true;
}

bool mods_movesync_fingerprint(char out[65], bool *has_mods, bool log_details) {
    if (!out || !has_mods) return false;
    out[0] = 0;
    *has_mods = false;
    g_movesync_component_count = 0;
    g_movesync_aggregate[0] = 0;
    g_movesync_fingerprint_mods = 0;
    g_movesync_fingerprint_plugins = 0;
    g_movesync_fingerprint_files = 0;
    g_movesync_fingerprint_bytes = 0;
    g_movesync_fingerprint_valid = false;
    g_movesync_plugin_name_count = 0;
    memset(g_movesync_plugin_names, 0, sizeof g_movesync_plugin_names);
    memset(g_movesync_plugin_seen, 0, sizeof g_movesync_plugin_seen);
    list_mods();
    Sha256 all;
    sha256_init(&all);
    int included = 0, mod_components = 0, total_files = 0;
    uint64_t total_bytes = 0;
    for (int i = 0; i < g_nmods; i++) {
        char mod[1100], rom[1100], nx[1100];
        int mn = snprintf(mod, sizeof mod, "%s/%s", mods_dir(), g_names[i]);
        if (mn < 0 || (size_t)mn >= sizeof mod) return false;
        Sha256 one;
        sha256_init(&one);
        int files = 0;
        uint64_t bytes = 0;
        bool ok = true;
        if (mods_romfs_of(g_names[i], rom, sizeof rom) &&
            mods_find_dir(rom, "nativeNX", 3, nx, sizeof nx)) {
            static const char *parts[] = {"player/cmd", "player/mot", "player/quest", "player/weapon", "weapon"};
            char p[1400], rel[256];
            for (size_t k = 0; ok && k < sizeof parts / sizeof parts[0]; k++) {
                int pn = snprintf(p, sizeof p, "%s/arc/%s", nx, parts[k]);
                int rn = snprintf(rel, sizeof rel, "nativeNX/arc/%s", parts[k]);
                if (pn < 0 || (size_t)pn >= sizeof p || rn < 0 || (size_t)rn >= sizeof rel)
                    ok = false;
                else
                    ok = movesync_hash_tree(&one, p, rel, 0, &files, &bytes);
            }
            // ArcBarber partial archives mirror nativeNX paths below nativeNX/partial/<group>.
            // Hash only hunter-motion ARC paths; unrelated partial textures must not reject Move Sync.
            if (ok) {
                int pn = snprintf(p, sizeof p, "%s/partial", nx);
                if (pn < 0 || (size_t)pn >= sizeof p)
                    ok = false;
                else
                    ok = movesync_hash_partial(&one, p, &files, &bytes);
            }
        }
        if (ok && mods_romfs_of(g_names[i], rom, sizeof rom)) {
            static const char *parts[] = {"player/cmd", "player/mot", "player/quest", "player/weapon", "weapon"};
            char p[1400], rel[256];
            for (size_t k = 0; ok && k < sizeof parts / sizeof parts[0]; k++) {
                snprintf(p, sizeof p, "%s/arc/%s", rom, parts[k]);
                snprintf(rel, sizeof rel, "arc/%s", parts[k]);
                ok = movesync_hash_tree(&one, p, rel, 0, &files, &bytes);
            }
        }
        // Forge NRO binaries are fingerprinted automatically from the effective loaded-plugin list below.
        // movesync.txt remains for non-NRO sidecar data and ExeFS patches.
        if (ok) ok = movesync_hash_manifest(&one, mod, &files, &bytes);
        if (!ok) {
            if (diag_detailed_log_enabled())
                diag_log_detail("[movesync] cannot fingerprint %s (invalid movesync.txt, scan limit, unreadable file, or path too long); visual sync disabled\n",
                                g_names[i]);
            else if (log_details)
                LOG("[movesync] cannot fingerprint %s (invalid movesync.txt, scan limit, unreadable file, or path too long); visual sync disabled\n",
                    g_names[i]);
            return false;
        }
        if (!files) continue;
        if (files > MOVESYNC_HASH_TOTAL_FILES - total_files ||
            bytes > MOVESYNC_HASH_TOTAL_BYTES - total_bytes) {
            if (diag_detailed_log_enabled())
                diag_log_detail("[movesync] total move-mod fingerprint scan limit exceeded; visual sync disabled\n");
            else if (log_details)
                LOG("[movesync] total move-mod fingerprint scan limit exceeded; visual sync disabled\n");
            return false;
        }
        total_files += files;
        total_bytes += bytes;
        char part[65];
        sha256_hex(&one, part);
        if (g_movesync_component_count < MAX_MODS) {
            MoveSyncFingerprintComponent *component =
                &g_movesync_components[g_movesync_component_count++];
            snprintf(component->name, sizeof component->name, "%s", g_names[i]);
            snprintf(component->sha256_prefix, sizeof component->sha256_prefix, "%.16s", part);
            component->files = files;
            component->bytes = bytes;
        }
        uint8_t order[4] = {(uint8_t)included, (uint8_t)(included >> 8),
                            (uint8_t)(included >> 16), (uint8_t)(included >> 24)};
        sha256_update(&all, order, sizeof order);
        sha256_update(&all, part, sizeof part);
        included++;
        mod_components++;
    }
    if (!movesync_hash_loaded_plugins(&all, &included, &total_files, &total_bytes, log_details)) {
        if (diag_detailed_log_enabled())
            diag_log_detail("[movesync] loaded Forge plugin fingerprint is incomplete; visual sync disabled\n");
        else if (log_details)
            LOG("[movesync] loaded Forge plugin fingerprint is incomplete; visual sync disabled\n");
        return false;
    }
    sha256_hex(&all, out);
    *has_mods = included != 0;
    snprintf(g_movesync_aggregate, sizeof g_movesync_aggregate, "%s", out);
    g_movesync_fingerprint_mods = mod_components;
    g_movesync_fingerprint_files = total_files;
    g_movesync_fingerprint_bytes = total_bytes;
    g_movesync_fingerprint_valid = true;
    if (log_details) mods_movesync_fingerprint_log();
    return true;
}

void mods_movesync_fingerprint_log(void) {
    if (!g_movesync_fingerprint_valid) {
        LOG("[movesync] local fingerprint details are unavailable (fingerprint scan did not complete)\n");
        return;
    }
    LOG("[movesync] local fingerprint=%.*s; %d move-data mod(s), %d Forge plugin(s), %d file(s), %.1f MiB\n",
        16, g_movesync_aggregate, g_movesync_fingerprint_mods, g_movesync_fingerprint_plugins,
        g_movesync_fingerprint_files, g_movesync_fingerprint_bytes / 1048576.0);
    for (int i = 0; i < g_movesync_component_count; i++) {
        const MoveSyncFingerprintComponent *component = &g_movesync_components[i];
        LOG("[movesync] fingerprint component %s: %d file(s), %.1f MiB, sha256=%s\n",
            component->name, component->files, component->bytes / 1048576.0,
            component->sha256_prefix);
    }
}
