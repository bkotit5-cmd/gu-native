// Android host layer (runtime/platform.h): linux.c adapted to bionic on arm64.
//
// - The app's files live in MHGU_HOME (the activity sets it: the app's external files folder); plat_exe_path
//   answers a path inside it, so everything the runtime keeps "beside the executable" (data/, mods/, cache/,
//   pipelines.list, log.txt) lands there. The game code library comes from MHGU_GAME_LIB (the APK's lib folder).
// - Faults: arm64's ucontext (pc, sp, x30; the ESR record tells writes from reads).
// - No execinfo: backtraces through the unwinder. The log is also mirrored to logcat (tag MHGU).
//
// The guest window is reserved PROT_NONE up front and pages are backed on their first touch by the SIGSEGV handler
// below (64 KB at a time), exactly as windows.c does with MEM_RESERVE + MEM_COMMIT.
//
// Differences from Windows worth knowing:
// - No GetWriteWatch: plat_written_pages() makes the pages it is asked about read-only and the fault handler notes the
//   writes ("page write tracking" below). The kernel can't take those faults: a read() into a watched page fails with
//   EFAULT, so file reads into guest memory go through plat_pread and host writes are announced with plat_commit.
// - Signal handlers are process-wide, so one SIGSEGV handler does both jobs: back a guest page, or report the fault.
//   It is installed by plat_reserve_guest(), i.e. from main.c's constructor, before any guest code can run.
// - No console to keep or free: with stderr not a terminal nobody is watching, so the log goes to log.txt.
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <android/api-level.h>
#include <android/log.h>
#include <jni.h>
#include <sys/system_properties.h>
#include <SDL3/SDL_messagebox.h>
#include "../settings_locale.h"
#include <unwind.h>
#include <pthread.h>
#include <limits.h>
#include <sched.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#if defined(__has_include)
#if __has_include(<linux/userfaultfd.h>)
#include <linux/userfaultfd.h>
#if defined(UFFDIO_WRITEPROTECT_MODE_WP) && defined(UFFDIO_REGISTER_MODE_WP) && \
    defined(UFFD_PAGEFAULT_FLAG_WP) && defined(UFFD_FEATURE_PAGEFAULT_FLAG_WP) && \
    defined(UFFD_USER_MODE_ONLY) && defined(__NR_userfaultfd)
#define HAVE_UFFD_WP 1
#endif
#endif
#endif
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/ucontext.h>
#include <sys/utsname.h>
#include <asm/sigcontext.h>
#include <time.h>
#include <unistd.h>

#include "../platform.h"
#include "../config.h"
#include "../settings_panel.h"
#include "../diag.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

JNIEXPORT void JNICALL Java_com_mhgu_recomp_ShaderImportActivity_nativeShaderImportDiagnostic(
        JNIEnv *env, jclass cls, jstring message) {
    (void)cls;
    const char *detail = message ? (*env)->GetStringUTFChars(env, message, NULL) : NULL;
    diag_log_detail("[shader][import][detail] %s\n", detail ? detail : "<empty>");
    if (detail) (*env)->ReleaseStringUTFChars(env, message, detail);
}

JNIEXPORT void JNICALL Java_com_mhgu_recomp_ShaderImportActivity_nativeShaderFilesChanged(
        JNIEnv *env, jclass cls, jstring importer_home, jstring summary) {
    (void)cls;
    const char *reported_home = importer_home ? (*env)->GetStringUTFChars(env, importer_home, NULL) : NULL;
    const char *import_summary = summary ? (*env)->GetStringUTFChars(env, summary, NULL) : NULL;
    const char *runtime_home = getenv("MHGU_HOME");
    char runtime_shader_root[1200] = {0};
    if (runtime_home && *runtime_home)
        snprintf(runtime_shader_root, sizeof runtime_shader_root, "%s/shaders", runtime_home);
    const bool path_match = reported_home && runtime_home && strcmp(reported_home, runtime_home) == 0;
    diag_log_detail("[shader][reshade][detail] import notification importer_home=%s runtime_MHGU_HOME=%s runtime_shader_root=%s path_match=%u summary=%s\n",
                    reported_home ? reported_home : "<unavailable>",
                    runtime_home ? runtime_home : "<unset>",
                    runtime_shader_root[0] ? runtime_shader_root : "<not-resolved>",
                    (unsigned)path_match, import_summary ? import_summary : "<none>");
    settings_panel_shader_files_changed();
    diag_log_detail("[shader][detail] Android shader import completed; list and dependency refresh invalidated\n");
    if (reported_home) (*env)->ReleaseStringUTFChars(env, importer_home, reported_home);
    if (import_summary) (*env)->ReleaseStringUTFChars(env, summary, import_summary);
}

JNIEXPORT void JNICALL Java_com_mhgu_recomp_ShaderPresetExportActivity_nativeShaderPresetExportDiagnostic(
        JNIEnv *env, jclass cls, jstring message) {
    (void)cls;
    const char *detail = message ? (*env)->GetStringUTFChars(env, message, NULL) : NULL;
    diag_log_detail("[shader][reshade][export][detail] %s\n", detail ? detail : "<empty>");
    if (detail) (*env)->ReleaseStringUTFChars(env, message, detail);
}

// ---- guest address space
static uint64_t g_lo, g_hi;
#define COMMIT_CHUNK 0x10000ull
#define MAX_CHUNKS ((0x100000000ull + COMMIT_CHUNK - 1) / COMMIT_CHUNK)

// Per-chunk state, so the fault handler can tell "not backed yet" (back it and resume) from a real fault in backed
// memory (report it) without a lock: a signal handler may not take one, and several guest threads faulting into the
// same fresh chunk is the normal case. 0 not backed, 1 somebody is backing it, 2 backed.
enum { CHUNK_FREE = 0, CHUNK_BUSY, CHUNK_READY };
static _Atomic unsigned char g_chunk[MAX_CHUNKS];

// Optional synchronous userfaultfd write protection. Android defaults to the mprotect tracker below:
// write-protect page-table bits may be lost when pages are migrated or swapped on some kernels.
// Set MHGU_WRITE_WATCH=sync to opt in only for device-specific testing.
#ifdef HAVE_UFFD_WP
static _Atomic int g_ww = -7;  // 1 active, negative: why UFFD is unavailable/disabled
static _Atomic int g_ww_errno;   // errno (or pthread error) captured at the point of failure
static int g_uffd = -1;
static bool g_ww_populate;
static uint64_t g_pg;

static void ww_fail(int reason, int err) {
    atomic_store_explicit(&g_ww_errno, err, memory_order_relaxed);
    atomic_store_explicit(&g_ww, reason, memory_order_release);
}
static _Atomic uint64_t *g_dirty;  // one bit per host page: written since last reported/protected
static pthread_mutex_t g_ww_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_ww_faults;
static _Atomic bool g_ww_fallback_said;

static uint64_t ww_bit(uint64_t addr, _Atomic uint64_t **word) {
    uint64_t i = (addr - g_lo) / g_pg;
    *word = &g_dirty[i >> 6];
    return 1ull << (i & 63);
}
static bool ww_dirty(uint64_t addr) {
    _Atomic uint64_t *w; uint64_t b = ww_bit(addr, &w);
    return (atomic_load_explicit(w, memory_order_relaxed) & b) != 0;
}
static void ww_dirty_set(uint64_t addr) {
    _Atomic uint64_t *w; uint64_t b = ww_bit(addr, &w);
    atomic_fetch_or_explicit(w, b, memory_order_relaxed);
}
static void ww_dirty_clear(uint64_t addr) {
    _Atomic uint64_t *w; uint64_t b = ww_bit(addr, &w);
    atomic_fetch_and_explicit(w, ~b, memory_order_relaxed);
}

static int ww_open(void) {
    int fd = (int)syscall(__NR_userfaultfd, O_CLOEXEC | O_NONBLOCK | UFFD_USER_MODE_ONLY);
    if (fd < 0) fd = (int)syscall(__NR_userfaultfd, O_CLOEXEC | O_NONBLOCK);  // older kernels: no USER_MODE_ONLY flag
    return fd;
}

static void ww_unprotect_all(void) {
    if (g_uffd < 0) return;
    pthread_mutex_lock(&g_ww_lock);
    for (uint64_t i = 0; i < MAX_CHUNKS && g_lo + i * COMMIT_CHUNK < g_hi; i++) {
        if (atomic_load(&g_chunk[i]) != CHUNK_READY) continue;
        struct uffdio_writeprotect wp = {
            .range = {.start = g_lo + i * COMMIT_CHUNK, .len = COMMIT_CHUNK}, .mode = 0
        };
        (void)ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp);  // unregistered ranges simply return an error
    }
    pthread_mutex_unlock(&g_ww_lock);
}

static void *ww_thread(void *unused) {
    (void)unused;
    plat_thread_name("uffd-write");
    struct uffd_msg msg[32];
    struct pollfd p = {.fd = g_uffd, .events = POLLIN};
    for (;;) {
        int ready = poll(&p, 1, -1);
        if (ready <= 0) { if (errno == EINTR) continue; continue; }
        ssize_t n = read(g_uffd, msg, sizeof msg);
        if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; continue; }
        if (!n) continue;
        for (ssize_t i = 0; i < n / (ssize_t)sizeof *msg; i++) {
            if (msg[i].event != UFFD_EVENT_PAGEFAULT || !(msg[i].arg.pagefault.flags & UFFD_PAGEFAULT_FLAG_WP)) continue;
            uint64_t addr = msg[i].arg.pagefault.address & ~(g_pg - 1);
            pthread_mutex_lock(&g_ww_lock);
            if (addr >= g_lo && addr < g_hi) ww_dirty_set(addr);
            struct uffdio_writeprotect wp = {.range = {.start = addr, .len = g_pg}, .mode = 0};
            if (ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp)) {
                ww_fail(-8, errno);
                uint64_t chunk = g_lo + ((addr - g_lo) / COMMIT_CHUNK) * COMMIT_CHUNK;
                struct uffdio_range unregister = {.start = chunk, .len = COMMIT_CHUNK};
                struct uffdio_range wake = {.start = addr, .len = g_pg};
                (void)ioctl(g_uffd, UFFDIO_UNREGISTER, &unregister);
                (void)mprotect((void *)(uintptr_t)chunk, COMMIT_CHUNK, PROT_READ | PROT_WRITE);
                (void)ioctl(g_uffd, UFFDIO_WAKE, &wake);
            } else {
                atomic_fetch_add_explicit(&g_ww_faults, 1, memory_order_relaxed);
            }
            pthread_mutex_unlock(&g_ww_lock);
            if (atomic_load(&g_ww) != 1) {
                if (!atomic_exchange(&g_ww_fallback_said, true))
                    fprintf(stderr, "[plat] userfaultfd fault recovery failed; switching to mprotect tracking\n");
                ww_unprotect_all();
            }
        }
    }
    return NULL;
}

static void ww_init(void) {
    const char *env = getenv("MHGU_WRITE_WATCH");
    if (getenv("MHGU_NO_WRITE_WATCH") || (env && !strcmp(env, "0"))) { ww_fail(-2, 0); return; }
    if (env && !strcmp(env, "mprotect")) { ww_fail(-9, 0); return; }
#ifdef __ANDROID__
    // Safer default for mobile memory compaction/zram: mprotect tracking. The synchronous UFFD
    // backend remains available for explicit testing, but is not trusted by default on Android.
    if (!env || (strcmp(env, "sync") && strcmp(env, "sync-old"))) { ww_fail(-10, 0); return; }
#endif
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || ((uint64_t)page & ((uint64_t)page - 1)) ||
        (uint64_t)page > COMMIT_CHUNK || COMMIT_CHUNK % (uint64_t)page) {
        ww_fail(-5, 0); return;
    }
    g_pg = (uint64_t)page;
    int fd = ww_open();
    if (fd < 0) { int err = errno; ww_fail(-3, err); return; }
    struct uffdio_api probe = {.api = UFFD_API};
    int bad = ioctl(fd, UFFDIO_API, &probe);
    close(fd);
    if (bad || !(probe.features & UFFD_FEATURE_PAGEFAULT_FLAG_WP)) { int err = bad ? errno : 0; ww_fail(-4, err); return; }
    uint64_t features = UFFD_FEATURE_PAGEFAULT_FLAG_WP;
#ifdef UFFD_FEATURE_WP_UNPOPULATED
    if (probe.features & UFFD_FEATURE_WP_UNPOPULATED) features |= UFFD_FEATURE_WP_UNPOPULATED;
#endif
    g_ww_populate =
#ifdef UFFD_FEATURE_WP_UNPOPULATED
        !(features & UFFD_FEATURE_WP_UNPOPULATED);
#else
        true;
#endif
    size_t words = (size_t)(((g_hi - g_lo) / g_pg + 63) / 64);
    g_dirty = calloc(words, sizeof *g_dirty);
    if (!g_dirty) { int err = errno; ww_fail(-5, err); return; }
    memset((void *)g_dirty, 0xff, words * sizeof *g_dirty);  // none protected yet: report as written
    fd = ww_open();
    if (fd < 0) { int err = errno; free((void *)g_dirty); g_dirty = NULL; ww_fail(-3, err); return; }
    struct uffdio_api api = {.api = UFFD_API, .features = features};
    if (ioctl(fd, UFFDIO_API, &api)) {
        int err = errno; close(fd); free((void *)g_dirty); g_dirty = NULL; ww_fail(-4, err); return;
    }
    g_uffd = fd;
    pthread_t thread;
    int thread_error = pthread_create(&thread, NULL, ww_thread, NULL);
    if (thread_error) {
        close(fd); g_uffd = -1; free((void *)g_dirty); g_dirty = NULL; ww_fail(-5, thread_error); return;
    }
    pthread_detach(thread);
    atomic_store_explicit(&g_ww, 1, memory_order_release);
}

static bool ww_register_chunk(uint64_t base) {
    if (atomic_load_explicit(&g_ww, memory_order_acquire) != 1) return false;
    struct uffdio_register r = {.range = {.start = base, .len = COMMIT_CHUNK}, .mode = UFFDIO_REGISTER_MODE_WP};
    if (ioctl(g_uffd, UFFDIO_REGISTER, &r)) {
        ww_fail(-6, errno);  // chunk_back may run in a SIGSEGV handler: defer logging to the query path
        return false;
    }
    return true;
}

static void ww_start_late(void) {
    ww_init();
    if (atomic_load(&g_ww) != 1) return;
    for (uint64_t i = 0; i < MAX_CHUNKS && g_lo + i * COMMIT_CHUNK < g_hi; i++) {
        if (atomic_load(&g_chunk[i]) != CHUNK_READY) continue;
        uint64_t base = g_lo + i * COMMIT_CHUNK;
        if (g_ww_populate) {
            for (uint64_t p = base; p < base + COMMIT_CHUNK; p += g_pg)
                __atomic_fetch_or((uint8_t *)(uintptr_t)p, 0, __ATOMIC_RELAXED);
        }
        if (!ww_register_chunk(base)) {
            if (!atomic_exchange(&g_ww_fallback_said, true))
                fprintf(stderr, "[plat] userfaultfd chunk registration failed; switching to mprotect tracking\n");
            ww_unprotect_all();
            return;
        }
    }
    fprintf(stderr, "[plat] page write tracking: userfaultfd synchronous, %llu KB host pages\n",
            (unsigned long long)(g_pg >> 10));
}

static int ww_written_sync(uint64_t addr, uint64_t size, uint64_t *pages, int max) {
    if (!size) return 0;
    if (atomic_load_explicit(&g_ww, memory_order_acquire) != 1 || max <= 0 || addr < g_lo || addr >= g_hi || size > g_hi - addr)
        return -1;
    uint64_t a0 = addr & ~(g_pg - 1), end = addr + size;
    uint64_t e = (end + g_pg - 1) & ~(g_pg - 1);
    if (e > g_hi) e = g_hi;
    plat_commit(a0, e - a0);  // backs/registers all chunks before the query
    if (atomic_load_explicit(&g_ww, memory_order_acquire) != 1) {
        if (!atomic_exchange(&g_ww_fallback_said, true))
            fprintf(stderr, "[plat] userfaultfd registration failed (reason %d); switching to mprotect tracking\n", atomic_load(&g_ww));
        ww_unprotect_all();
        return -1;
    }
    pthread_mutex_lock(&g_ww_lock);
    int n = 0;
    for (uint64_t p = a0; p < e && n < max; p += g_pg)
        if (ww_dirty(p)) pages[n++] = p;
    bool all = n >= max;  // overflow: protect the full range; caller treats it all as changed
    bool ok = true;
    for (uint64_t p = a0; p < e && ok;) {
        if (!all && !ww_dirty(p)) { p += g_pg; continue; }
        uint64_t q = p + g_pg;
        uint64_t chunk_end = (p & ~(COMMIT_CHUNK - 1)) + COMMIT_CHUNK;
        while (q < e && q < chunk_end && (all || ww_dirty(q))) q += g_pg;
        struct uffdio_writeprotect wp = {.range = {.start = p, .len = q - p}, .mode = UFFDIO_WRITEPROTECT_MODE_WP};
        if (ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp)) ok = false;
        else for (uint64_t k = p; k < q; k += g_pg) ww_dirty_clear(k);
        p = q;
    }
    pthread_mutex_unlock(&g_ww_lock);
    if (!ok) {
        ww_fail(-8, errno);
        if (!atomic_exchange(&g_ww_fallback_said, true))
            fprintf(stderr, "[plat] userfaultfd page re-protection failed (%s); switching to mprotect tracking\n", strerror(errno));
        ww_unprotect_all();
        return -1;
    }
    return n;
}

static void ww_forget(uint64_t addr, uint64_t size) {
    uint64_t end = size > UINT64_MAX - addr ? UINT64_MAX : addr + size;
    if (atomic_load_explicit(&g_ww, memory_order_acquire) != 1 || !size || addr >= g_hi || end <= g_lo) return;
    uint64_t a = addr < g_lo ? g_lo : addr;
    uint64_t z = end > g_hi ? g_hi : end;
    uint64_t a0 = a & ~(g_pg - 1), e = (z + g_pg - 1) & ~(g_pg - 1);
    if (e > g_hi) e = g_hi;
    bool failed = false;
    pthread_mutex_lock(&g_ww_lock);
    for (uint64_t p = a0; p < e; p += g_pg) {
        if (atomic_load(&g_chunk[(p - g_lo) / COMMIT_CHUNK]) != CHUNK_READY) continue;
        struct uffdio_writeprotect wp = {.range = {.start = p, .len = g_pg}, .mode = 0};
        if (ioctl(g_uffd, UFFDIO_WRITEPROTECT, &wp)) {
            ww_fail(-8, errno);
            failed = true;
            break;
        }
        ww_dirty_set(p);
    }
    pthread_mutex_unlock(&g_ww_lock);
    if (failed) {
        if (!atomic_exchange(&g_ww_fallback_said, true))
            fprintf(stderr, "[plat] userfaultfd could not release explicit-protection range; switching to mprotect tracking\n");
        ww_unprotect_all();
    }
}
#else
static int g_ww = -7;
static void ww_start_late(void) {
    const char *env = getenv("MHGU_WRITE_WATCH");
    if (getenv("MHGU_NO_WRITE_WATCH") || (env && !strcmp(env, "0"))) g_ww = -2;
    else if (env && !strcmp(env, "mprotect")) g_ww = -9;
}
static void ww_forget(uint64_t addr, uint64_t size) { (void)addr; (void)size; }
#endif

static bool chunk_back(uint64_t base) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE;
#ifdef HAVE_UFFD_WP
    if (atomic_load(&g_ww) == 1 && g_ww_populate) flags |= MAP_POPULATE;
#endif
    void *p = mmap((void *)(uintptr_t)base, COMMIT_CHUNK, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p != (void *)(uintptr_t)base) return false;
#ifdef HAVE_UFFD_WP
    if (atomic_load(&g_ww) == 1) (void)ww_register_chunk(base);
#endif
    return true;
}

// The faulting address is inside the window and its chunk is not backed: back it. True = resume the instruction.
static bool lazy_commit(uint64_t a) {
    if (a < g_lo || a >= g_hi) return false;
    uint64_t idx = (a - g_lo) / COMMIT_CHUNK;
    if (idx >= MAX_CHUNKS) return false;
    unsigned char expect = CHUNK_FREE;
    if (atomic_compare_exchange_strong(&g_chunk[idx], &expect, CHUNK_BUSY)) {
        bool ok = chunk_back(g_lo + idx * COMMIT_CHUNK);
        atomic_store(&g_chunk[idx], ok ? CHUNK_READY : CHUNK_FREE);
        return ok;
    }
    while (atomic_load(&g_chunk[idx]) == CHUNK_BUSY) atomic_thread_fence(memory_order_acquire);
    return atomic_load(&g_chunk[idx]) == CHUNK_READY;  // (whoever won it backed the page: resume)
}

// ---- page write tracking (plat_written_pages: the vertex cache and the texture checks in runtime/nvn/vulkan)
// Windows has GetWriteWatch. Here a query makes the blocks it reports read-only ("armed"); the first write to one faults
// into fault_handler, which makes it writable again and marks it written, and the next query over it reports it and arms
// it again. Blocks of 16 KB rather than 4 KB pages: a quarter of the faults, mprotect calls and map entries, and the same
// on a 16 KB-page kernel. Still reported as 4 KB pages (textures.c wants that granularity); a block a query covers only
// in part keeps its other pages' news for the queries that cover them (wt_pend), as GetWriteWatch resets only the range
// asked about.
//   untracked  never asked about (writable): all written, for all anyone knows
//   armed      read-only, not written since it was last reported
//   dirty      written since (writable again): reported, then armed again
//   hot        dirty at query after query (a dynamic buffer, a busy variable beside a vertex buffer): left writable and
//              reported every time, so its writers don't fault every frame; watched again after about a second
//              (staggered by block, a few dozen per query: not a burst of faults), twice as long each time it is hot
//              again straight away (up to ~8 s)
//   busy       changing: only the thread that made it busy changes its protection (a query arming it; a fault or a
//              host write making it writable)
//   off        plat_protect owns its protection: always reported, never armed
// Only blocks in backed chunks are armed (lazy_commit maps a chunk read-write over whatever was there), and only in the
// ranges the renderer asks about (heap textures and vertex buffers: not the stacks, TLS or the HLE heap). An armed
// block no query has covered for ~10 s (a buffer gone, a texture no longer drawn) is unwatched: writable, untracked.
// The kernel doesn't take these faults: a read() into an armed page fails with EFAULT (or stops short). File reads into
// guest memory go through plat_pread, and plat_commit disarms the buffers the host writes next (IPC buffers).
// Each read-only run can cost two of the process's vm.max_map_count entries (it splits a mapping): arming stops at a
// budget (the runs as last counted, + those armed and split since), and if mprotect runs out anyway (ENOMEM) where a
// write needs its page the tracking ends: every backed chunk writable again, every query "all written" (as without
// tracking: the renderer compares contents).
// MHGU_NO_WRITE_WATCH (any value): off. MHGU_WT_STATS or MHGU_VK_STATS: the counts in the log every 2 s.
#define WT_BLOCK 0x4000ull
#define WT_PAGES ((unsigned)(WT_BLOCK / PLAT_PAGE))
#define WT_ALL ((1u << WT_PAGES) - 1)
#define WT_BLOCKS (0x100000000ull / WT_BLOCK)
#define WT_STRIKES 4      // dirty at this many queries in a row, each within WT_COOL of the last: hot
#define WT_COOL 48        // in ticks of ~2 ms (plat_now_ns >> 21): ~100 ms
#define WT_REARM 512      // ticks a hot block stays unwatched: ~1 s, + 2 per (block number & 255) (staggered: up to ~1 s
                          // more), doubled each time it is hot again straight after a re-arm (WT_AGAIN)...
#define WT_BACKOFF 3      // ...this many times at most (~8.6 s)
#define WT_AGAIN 0x80     // (wt_back: re-armed from hot, not cool since)
#define WT_REARM_MAX 64   // hot blocks re-armed by one query at most (the others at the next ones)
#define WT_IDLE 10        // in ~1.07 s (plat_now_ns >> 30): an armed block no query has covered for longer is unwatched
enum { WT_UNTRACKED = 0, WT_ARMED, WT_DIRTY, WT_HOT, WT_BUSY, WT_OFF };
static _Atomic unsigned char wt_state[WT_BLOCKS];
static _Atomic unsigned char wt_pend[WT_BLOCKS];  // armed: its pages written before it was armed, not reported yet
static unsigned char wt_strikes[WT_BLOCKS];       // (these four, the run counts and the bounds: queries only - the
static uint16_t wt_time[WT_BLOCKS];               //  renderer, under its lock)
static unsigned char wt_back[WT_BLOCKS];          // (hot: the re-arm period's doublings, | WT_AGAIN)
static unsigned char wt_seen[WT_BLOCKS];          // (the last query over it, in ~1.07 s: WT_IDLE)
static _Atomic int g_wt = -1;                     // 1 on, 0 off, -1 not decided yet (the first query decides)
static _Atomic int g_wt_full, g_wt_dead;          // full: arming failed (out of map entries), none since; dead: ended
static int wt_runs, wt_max_runs;                  // read-only runs (as last counted, + those armed since) / budget
static _Atomic int wt_splits;                     // armed blocks made writable since that count (each may split a run)
static uint64_t wt_lo_b = ~0ull, wt_hi_b;         // blocks ever queried: [lo, hi)
static _Atomic uint64_t wt_n_query, wt_n_armed, wt_n_fault, wt_n_host, wt_n_efault, wt_n_idle;
static _Atomic uint64_t wt_faults_total;  // cumulative, not reset by the periodic statistics log

static void wt_spin(int i) {
    if (i > 64) sched_yield();
    else atomic_thread_fence(memory_order_acquire);
}

// Out of map entries where a write needed its block writable: every backed block read-write again, except
// blocks whose protection belongs to plat_protect (WT_OFF). From now on every query answers "all written". Signal-safe.
static bool wt_give_up_block(uint64_t b) {
    return atomic_load(&g_chunk[b * WT_BLOCK / COMMIT_CHUNK]) == CHUNK_READY &&
           atomic_load(&wt_state[b]) != WT_OFF;
}
static void wt_give_up(void) {
    atomic_store(&g_wt_dead, 1);
    uint64_t n = (g_hi - g_lo) / WT_BLOCK;
    if (n > WT_BLOCKS) n = WT_BLOCKS;
    for (uint64_t b = 0; b < n;) {
        uint64_t e = b;
        while (e < n && wt_give_up_block(e)) e++;
        if (e > b) mprotect((void *)(uintptr_t)(g_lo + b * WT_BLOCK), (e - b) * WT_BLOCK, PROT_READ | PROT_WRITE);
        b = e + 1;
    }
}

// Blocks [rb, re) read-write, one mprotect (the caller has them busy). Signal-safe.
static void wt_rw(uint64_t rb, uint64_t re) {
    void *p = (void *)(uintptr_t)(g_lo + rb * WT_BLOCK);
    if (mprotect(p, (re - rb) * WT_BLOCK, PROT_READ | PROT_WRITE) != 0) {  // (ENOMEM: splitting the mapping needs an entry)
        wt_give_up();
        mprotect(p, (re - rb) * WT_BLOCK, PROT_READ | PROT_WRITE);
    }
}

// Block b writable again. 1: it was armed (now dirty: a write is on its way); 2 (heal): it was dirty or hot and is made
// writable all the same - a fault there raced whoever disarmed it, or hit a run whose arming failed halfway (mprotect
// may change part of a range before it fails); 0: none of those, not ours. Signal-safe: atomics, mprotect, sched_yield.
static int wt_unprotect(uint64_t b, bool heal) {
    for (int i = 0;; i++) {
        unsigned char s = atomic_load(&wt_state[b]);
        if (s == WT_BUSY) { wt_spin(i); continue; }
        if (s != WT_ARMED && (!heal || (s != WT_DIRTY && s != WT_HOT))) return 0;
        if (!atomic_compare_exchange_weak(&wt_state[b], &s, WT_BUSY)) continue;
        wt_rw(b, b + 1);
        if (s == WT_ARMED) atomic_fetch_add_explicit(&wt_splits, 1, memory_order_relaxed);  // (its run split, maybe)
        atomic_store(&wt_state[b], s == WT_ARMED ? WT_DIRTY : s);
        return s == WT_ARMED ? 1 : 2;
    }
}

static bool wt_backed(uint64_t off) {  // (off: from g_lo, inside the window) its chunk is backed
    return atomic_load(&g_chunk[off / COMMIT_CHUNK]) == CHUNK_READY;
}

// A SIGSEGV at host address a: a write to a block a query armed? True: it is writable now, resume the instruction.
static bool wt_fault(uint64_t a) {
    if (atomic_load_explicit(&g_wt, memory_order_relaxed) <= 0 || a < g_lo || a >= g_hi) return false;
    uint64_t off = a - g_lo, b = off / WT_BLOCK, next = (b + 1) * WT_BLOCK;
    // (a chunk not backed yet is lazy_commit's: none of it is armed, and a heal of the next block below would resume a
    // fault only backing this chunk ends, forever)
    if (!wt_backed(off)) return false;
    int r = wt_unprotect(b, true), armed = r == 1;
    // (an access across a block's end may be reported at its first byte: the read-only part is then the next block -
    // if its chunk is backed, else nothing of it is armed)
    if (off % WT_BLOCK >= WT_BLOCK - 64 && g_lo + next < g_hi && wt_backed(next)) {
        int r2 = wt_unprotect(b + 1, true);
        armed += r2 == 1;
        r |= r2;
    }
    if (armed) {
        atomic_fetch_add_explicit(&wt_n_fault, (uint64_t)armed, memory_order_relaxed);
        atomic_fetch_add_explicit(&wt_faults_total, (uint64_t)armed, memory_order_relaxed);
    }
    return r != 0;
}

// The blocks host [addr, addr+size) touches inside the window: [*b0, *b1).
static bool wt_range(uint64_t addr, uint64_t size, uint64_t *b0, uint64_t *b1) {
    uint64_t end = addr + size;
    if (!size || end <= g_lo || addr >= g_hi) return false;
    if (addr < g_lo) addr = g_lo;
    if (end > g_hi) end = g_hi;
    *b0 = (addr - g_lo) / WT_BLOCK;
    *b1 = (end - g_lo + WT_BLOCK - 1) / WT_BLOCK;
    return true;
}

// Blocks [b0, b1): the armed ones writable again - claimed busy, then one mprotect per run of them, as arming does - and
// then `to`; the others `to` as well if all, else left as they are. The number that were armed.
static uint64_t wt_open(uint64_t b0, uint64_t b1, unsigned char to, bool all) {
    uint64_t rb = b0, re = b0, n = 0;  // claimed, still read-only: [rb, re)
    for (uint64_t b = b0; b <= b1; b++) {
        bool claim = false;
        for (int i = 0; b < b1; i++) {  // (busy: another thread's for a moment; claims go up, so none waits on ours)
            unsigned char s = atomic_load(&wt_state[b]);
            if (s == WT_BUSY) { wt_spin(i); continue; }
            if (s != WT_ARMED && (!all || s == to)) break;
            if (atomic_compare_exchange_weak(&wt_state[b], &s, s == WT_ARMED ? WT_BUSY : to)) { claim = s == WT_ARMED; break; }
        }
        if (claim) {
            if (re == rb) rb = b;
            re = b + 1;
        } else if (re > rb) {
            wt_rw(rb, re);
            atomic_fetch_add_explicit(&wt_splits, 1, memory_order_relaxed);  // (a run split, maybe)
            for (uint64_t k = rb; k < re; k++) atomic_store(&wt_state[k], to);
            n += re - rb;
            rb = re;
        }
    }
    return n;
}

// The host writes [addr, addr+size) next, maybe through the kernel (which can't take the fault): the armed blocks there
// writable again, as written.
static void wt_disarm(uint64_t addr, uint64_t size) {
    uint64_t b0, b1;
    if (atomic_load(&g_wt) <= 0 || !wt_range(addr, size, &b0, &b1)) return;
    uint64_t n = wt_open(b0, b1, WT_DIRTY, false);
    if (n) atomic_fetch_add_explicit(&wt_n_host, n, memory_order_relaxed);
}

// plat_protect: those blocks' protection is the caller's now. Armed ones writable first: the caller may change only
// part of a block, and a write to the rest of it would fault with nobody to take it.
static void wt_forget(uint64_t addr, uint64_t size) {
    uint64_t b0, b1;
    if (wt_range(addr, size, &b0, &b1)) wt_open(b0, b1, WT_OFF, true);
}

// A fault in a backed block whose protection belongs to plat_protect is a real protection fault, not a lazy commit.
// Signal-safe; also used when write tracking is otherwise disabled.
static bool wt_protected(uint64_t a) {
    if (a < g_lo || a >= g_hi || !wt_backed(a - g_lo)) return false;
    return atomic_load(&wt_state[(a - g_lo) / WT_BLOCK]) == WT_OFF;
}

static unsigned wt_in(uint64_t base, uint64_t lo, uint64_t hi) {  // the pages of the block at base inside [lo, hi)
    unsigned m = 0;
    for (unsigned p = 0; p < WT_PAGES; p++)
        if (base + p * PLAT_PAGE >= lo && base + (p + 1) * PLAT_PAGE <= hi) m |= 1u << p;
    return m;
}

// A query found block b dirty. True: it has been at query after query, and is hot now (left writable).
static bool wt_heat(uint64_t b, uint16_t t) {
    uint16_t d = (uint16_t)(t - wt_time[b]);
    if (!wt_strikes[b] || d > WT_COOL) wt_strikes[b] = 1, wt_time[b] = t, wt_back[b] = 0;  // (the first write in a while)
    else if (d >= 2 && wt_strikes[b] < WT_STRIKES) wt_strikes[b]++, wt_time[b] = t;  // (queries within ~4 ms: once)
    unsigned char e = WT_DIRTY;
    if (wt_strikes[b] < WT_STRIKES || !atomic_compare_exchange_strong(&wt_state[b], &e, WT_HOT)) return false;
    unsigned char k = wt_back[b] & ~WT_AGAIN;  // (hot again straight after its re-arm: left alone twice as long)
    wt_back[b] = (unsigned char)((wt_back[b] & WT_AGAIN) && k < WT_BACKOFF ? k + 1 : k);
    return true;
}

static unsigned wt_rearm_ticks(uint64_t b) {  // how long hot block b stays unwatched (staggered: not all at once)
    return ((unsigned)WT_REARM << (wt_back[b] & ~WT_AGAIN)) + (unsigned)(b & 255) * 2;
}

// Blocks [rb, re), busy (claimed by a query over host [lo, hi)): read-only together, armed. Their pages outside the query
// stay pending - written, for all anyone knows - until a query over them reports them.
static void wt_arm(uint64_t rb, uint64_t re, uint64_t lo, uint64_t hi) {
    bool dead = atomic_load(&g_wt_dead);
    bool ok = !dead && mprotect((void *)(uintptr_t)(g_lo + rb * WT_BLOCK), (re - rb) * WT_BLOCK, PROT_READ) == 0;
    int err = errno;  // (logged below, once the blocks are no longer busy: a fault on one waits for that)
    for (uint64_t b = rb; b < re; b++) {
        if (ok) atomic_store(&wt_pend[b], (unsigned char)(WT_ALL & ~wt_in(g_lo + b * WT_BLOCK, lo, hi)));
        atomic_store(&wt_state[b], ok ? WT_ARMED : WT_DIRTY);  // (failed: any part made read-only anyway heals on a fault)
    }
    if (ok) {
        wt_runs++;
        atomic_fetch_add_explicit(&wt_n_armed, re - rb, memory_order_relaxed);
    } else if (!dead && !atomic_exchange(&g_wt_full, 1)) {  // (ENOMEM: out of map entries; anything else: no use retrying)
        fprintf(stderr, "[plat] write tracking: mprotect failed (%s) at ~%d read-only runs: no more blocks watched\n",
                strerror(err), wt_runs);
    }
}

static pthread_once_t wt_once = PTHREAD_ONCE_INIT;

static void wt_init(void) {
    int on = 0, mmc = 65530;
    const char *watch = getenv("MHGU_WRITE_WATCH");
    FILE *f = fopen("/proc/sys/vm/max_map_count", "r");
    if (f) {
        if (fscanf(f, "%d", &mmc) != 1) mmc = 65530;
        fclose(f);
    }
    // (two map entries per read-only run at worst; 25000 left for the rest: the GPU driver maps every allocation)
    wt_max_runs = (mmc - 25000) / 2;
    long pg = sysconf(_SC_PAGESIZE);
    if (getenv("MHGU_NO_WRITE_WATCH") || (watch && !strcmp(watch, "0")) || g_ww == -2)
        fprintf(stderr, "[plat] page write tracking off (disabled by environment)\n");
    else if (pg <= 0 || (uint64_t)pg > WT_BLOCK || !g_lo || (g_lo & (WT_BLOCK - 1)) || g_hi - g_lo > WT_BLOCKS * WT_BLOCK)
        fprintf(stderr, "[plat] page write tracking off (page size %ld)\n", pg);
    else if (wt_max_runs < 1024)
        fprintf(stderr, "[plat] page write tracking off (vm.max_map_count %d)\n", mmc);
    else {
        on = 1;
        fprintf(stderr, "[plat] page write tracking on: 16 KB blocks, up to %d read-only runs (vm.max_map_count %d)\n",
                wt_max_runs, mmc);
    }
    atomic_store(&g_wt, on);
}

static void wt_unwatch(uint64_t rb, uint64_t re) {  // (busy, armed, idle: writable and untracked again)
    wt_rw(rb, re);
    for (uint64_t b = rb; b < re; b++) atomic_store(&wt_state[b], WT_UNTRACKED);
    atomic_fetch_add_explicit(&wt_n_idle, re - rb, memory_order_relaxed);
}

// Now and then (from a query): the armed blocks no query has covered for WT_IDLE unwatched, the read-only runs counted
// afresh (faults split them, arming joins them; in between each new run and each split counts one), and with
// MHGU_WT_STATS / MHGU_VK_STATS the counts in the log every 2 s.
static void wt_tick(uint64_t now) {
    static uint64_t next, next_log;
    static int stats = -1, said_dead;
    if (now < next) return;
    next = now + 250000000ull;
    if (stats < 0) stats = getenv("MHGU_WT_STATS") || getenv("MHGU_VK_STATS");
    atomic_store(&wt_splits, 0);  // (before the count: a split while it runs is counted twice at worst, never missed)
    unsigned char g = (unsigned char)(now >> 30);
    int runs = 0, armed = 0, hot = 0, dirty = 0;
    bool ro = false;
    uint64_t ub = 0, ue = 0;  // idle armed blocks claimed (busy) to be unwatched: [ub, ue)
    for (uint64_t b = wt_lo_b; b < wt_hi_b; b++) {
        unsigned char s = atomic_load_explicit(&wt_state[b], memory_order_relaxed), e = WT_ARMED;
        if (s == WT_ARMED && (unsigned char)(g - wt_seen[b]) > WT_IDLE &&
            atomic_compare_exchange_strong(&wt_state[b], &e, WT_BUSY)) {
            if (ue == ub) ub = b;
            ue = b + 1;
            s = WT_UNTRACKED;  // (counted as it will be)
        } else if (ue > ub) {
            wt_unwatch(ub, ue);
            ub = ue;
        }
        bool r = s == WT_ARMED || s == WT_BUSY;
        runs += r && !ro;
        ro = r;
        armed += s == WT_ARMED;
        hot += s == WT_HOT;
        dirty += s == WT_DIRTY;
    }
    if (ue > ub) wt_unwatch(ub, ue);
    wt_runs = runs;
    if (atomic_load(&g_wt_dead) && !said_dead) {
        said_dead = 1;
        fprintf(stderr, "[plat] write tracking: out of map entries (vm.max_map_count) where a write needed its page: "
                        "stopped, every page counts as written from now on\n");
    }
    if (!stats || now < next_log) return;
    next_log = now + 2000000000ull;
    fprintf(stderr, "[plat] 2s write tracking: %llu queries, %llu blocks armed, %llu write faults, %llu host writes, "
                    "%llu unwatched (idle), %llu EFAULT retries | %d armed in %d runs (budget %d), %d hot, %d dirty%s%s\n",
            (unsigned long long)atomic_exchange(&wt_n_query, 0), (unsigned long long)atomic_exchange(&wt_n_armed, 0),
            (unsigned long long)atomic_exchange(&wt_n_fault, 0), (unsigned long long)atomic_exchange(&wt_n_host, 0),
            (unsigned long long)atomic_exchange(&wt_n_idle, 0), (unsigned long long)atomic_exchange(&wt_n_efault, 0),
            armed, runs, wt_max_runs, hot, dirty,
            atomic_load(&g_wt_full) ? ", arming stopped (mprotect failed)" : "",
            atomic_load(&g_wt_dead) ? ", STOPPED" : "");
}

void (*plat_touch_hook)(uint64_t guest_addr, int write);
static void fault_handler(int sig, siginfo_t *si, void *uc);

bool plat_reserve_guest(uint64_t base, uint64_t size) {
    void *p = mmap((void *)(uintptr_t)base, size, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
    if (p != (void *)(uintptr_t)base) return false;
    g_lo = base;
    g_hi = base + size;
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    return true;
}

void plat_commit(uint64_t addr, uint64_t size) {
    if (!size) return;
    uint64_t a = addr & ~(COMMIT_CHUNK - 1), e = (addr + size + COMMIT_CHUNK - 1) & ~(COMMIT_CHUNK - 1);
    for (uint64_t c = a; c < e && c < g_hi; c += COMMIT_CHUNK) lazy_commit(c);
    if (e > g_hi)
        fprintf(stderr, "[plat] commit %llx+%llx past the guest window\n", (unsigned long long)addr,
                (unsigned long long)size);
    wt_disarm(addr, size);  // (the host writes there next, maybe through the kernel: no read-only pages)
}

// DetailedLog's backend-independent view of guest-memory write tracking. This is sampled from the normal
// renderer query path, never from the SIGSEGV handler or the UFFD fault handler.
static uint64_t ww_diag_next_ns, ww_diag_queries, ww_diag_pages;
static void ww_diag_record(int reported) {
    if (!diag_detailed_log_enabled()) return;
    __atomic_fetch_add(&ww_diag_queries, 1, __ATOMIC_RELAXED);
    if (reported > 0) __atomic_fetch_add(&ww_diag_pages, (uint64_t)reported, __ATOMIC_RELAXED);
    uint64_t now = plat_now_ns(), due = __atomic_load_n(&ww_diag_next_ns, __ATOMIC_RELAXED);
    if (!due) {
        uint64_t first = now + 10000000000ull;
        __atomic_compare_exchange_n(&ww_diag_next_ns, &due, first, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now < due || !__atomic_compare_exchange_n(&ww_diag_next_ns, &due, now + 10000000000ull,
                                                   false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return;
    diag_log_detail("[write-watch] 10 s: backend=%s, queries=%llu, changed pages returned=%llu, cumulative write faults=%llu\n",
                    plat_write_watch_mode(),
                    (unsigned long long)__atomic_exchange_n(&ww_diag_queries, 0, __ATOMIC_RELAXED),
                    (unsigned long long)__atomic_exchange_n(&ww_diag_pages, 0, __ATOMIC_RELAXED),
                    (unsigned long long)plat_write_watch_faults());
}

// Reports what GetWriteWatch would, in 4 KB pages, and arms what it reports (see "page write tracking" above).
int plat_written_pages(uint64_t addr, uint64_t size, uint64_t *pages, int max, uint64_t *page) {
#ifdef HAVE_UFFD_WP
    if (atomic_load_explicit(&g_ww, memory_order_acquire) == 1) {
        *page = g_pg;
        int n = ww_written_sync(addr, size, pages, max);
        ww_diag_record(n);
        return n;
    }
    if (atomic_load(&g_ww) == -2) return -1;
#endif
    pthread_once(&wt_once, wt_init);
    if (atomic_load(&g_wt) <= 0 || addr < g_lo || addr > g_hi || size > g_hi - addr || max <= 0) return -1;
    *page = PLAT_PAGE;
    uint64_t now = plat_now_ns();
    wt_tick(now);
    if (!size) return 0;
    uint64_t lo = addr & ~(PLAT_PAGE - 1), hi = (addr + size + PLAT_PAGE - 1) & ~(PLAT_PAGE - 1);
    int n = 0;
    if (atomic_load(&g_wt_dead)) {  // (the tracking ended: all of it written)
        for (uint64_t p = lo; p < hi && n < max; p += PLAT_PAGE) pages[n++] = p;
        ww_diag_record(n);
        return n;
    }
    atomic_fetch_add_explicit(&wt_n_query, 1, memory_order_relaxed);
    uint16_t t = (uint16_t)(now >> 21);
    unsigned char g = (unsigned char)(now >> 30);
    uint64_t b0 = (lo - g_lo) / WT_BLOCK, b1 = (hi - g_lo + WT_BLOCK - 1) / WT_BLOCK;
    if (b0 < wt_lo_b) wt_lo_b = b0;
    if (b1 > wt_hi_b) wt_hi_b = b1;
    uint64_t rb = 0, re = 0;  // blocks claimed for arming (busy) and not read-only yet: [rb, re), one mprotect
    int rearmed = 0;          // hot blocks re-armed (WT_REARM_MAX)
    bool over = false;        // arming held back by the map budget
    for (uint64_t b = b0; b < b1; b++) {
        uint64_t base = g_lo + b * WT_BLOCK;
        unsigned in = base >= lo && base + WT_BLOCK <= hi ? WT_ALL : wt_in(base, lo, hi), rep = 0;
        unsigned char s = WT_UNTRACKED;
        bool arm = false;
        if (atomic_load(&g_chunk[(base - g_lo) / COMMIT_CHUNK]) == CHUNK_READY) {  // (else never backed: zeros, unwritten)
            wt_seen[b] = g;
            s = atomic_load(&wt_state[b]);
            switch (s) {
            case WT_ARMED:  // (only what was written before it was armed and no query has reported yet)
                rep = atomic_load(&wt_pend[b]) & in;
                if (rep) atomic_fetch_and(&wt_pend[b], (unsigned char)~rep);
                break;
            case WT_UNTRACKED:
                rep = in, arm = true;
                wt_strikes[b] = 0, wt_time[b] = t, wt_back[b] = 0;
                break;
            case WT_DIRTY: rep = in, arm = !wt_heat(b, t); break;
            case WT_HOT:  // (its time is up: watched again, and hot again at its next dirty query)
                rep = in;
                arm = (uint16_t)(t - wt_time[b]) >= wt_rearm_ticks(b) && rearmed < WT_REARM_MAX;
                break;
            default: rep = in; break;  // (busy, off: written, for all anyone knows)
            }
        }
        for (unsigned p = 0; p < WT_PAGES; p++)  // (a full array: the caller takes the whole range as written)
            if (rep >> p & 1 && n < max) pages[n++] = base + p * PLAT_PAGE;
        bool claim = false;
        if (arm && !atomic_load(&g_wt_full)) {
            if (re > rb || wt_runs + atomic_load_explicit(&wt_splits, memory_order_relaxed) < wt_max_runs) {
                unsigned char e = s;
                claim = atomic_compare_exchange_strong(&wt_state[b], &e, WT_BUSY);
            } else {
                over = true;
            }
        }
        if (claim && s == WT_HOT) rearmed++, wt_strikes[b] = WT_STRIKES - 1, wt_time[b] = t, wt_back[b] |= WT_AGAIN;
        if (claim) {
            if (re == rb) rb = b;
            re = b + 1;
        } else if (re > rb) {
            wt_arm(rb, re, lo, hi);
            rb = re;
        }
    }
    if (re > rb) wt_arm(rb, re, lo, hi);
    static bool said_over;
    if (over && !said_over) {  // (here: no block busy)
        said_over = true;
        fprintf(stderr, "[plat] write tracking: budget of %d read-only runs (vm.max_map_count) reached: more blocks are "
                        "armed only as others are written or go idle\n", wt_max_runs);
    }
    ww_diag_record(n);
    return n;
}

const char *plat_write_watch_mode(void) {
    bool android_default = false;
#ifdef HAVE_UFFD_WP
    int mode = atomic_load_explicit(&g_ww, memory_order_acquire);
    if (mode == 1) return "userfaultfd, synchronous write-protect (experimental)";
    if (mode == -2) return "off (disabled by environment)";
    android_default = mode == -10;
#endif
    pthread_once(&wt_once, wt_init);
    if (atomic_load(&g_wt) <= 0) return "off (page write tracking unavailable)";
    if (atomic_load(&g_wt_dead)) return "mprotect, 16 KB blocks (stopped after protection failure)";
    return android_default ? "mprotect, 16 KB blocks (Android safe default)"
                           : "mprotect, 16 KB blocks (fallback)";
}

uint64_t plat_write_watch_faults(void) {
    return atomic_load_explicit(&wt_faults_total, memory_order_relaxed)
#ifdef HAVE_UFFD_WP
         + atomic_load_explicit(&g_ww_faults, memory_order_relaxed)
#endif
        ;
}

// pread for buffers that may be guest memory: an armed page there makes the kernel fail (EFAULT) or stop short where a
// store would just fault, so the range is disarmed first and again on EFAULT (a query may arm it meanwhile), and a short
// read goes on (only the end of the file stops it). Refused again and again: through a buffer of ours, whose copy into
// guest memory faults like any store - only into guest memory: anywhere else EFAULT is a bad pointer, the caller's.
ssize_t plat_pread_guest(int fd, void *buf, size_t n, off_t off) {
    uint64_t a = (uint64_t)(uintptr_t)buf;
#ifdef HAVE_UFFD_WP
    // UFFD_USER_MODE_ONLY cannot service kernel-mode writes to protected pages. Read to a host buffer, then
    // memcpy into guest memory so the synchronous fault worker can mark/unprotect those pages.
    uint64_t end = n > UINT64_MAX - a ? UINT64_MAX : a + n;
    if (atomic_load_explicit(&g_ww, memory_order_acquire) == 1 && n && a < g_hi && end > g_lo) {
        static __thread uint8_t *bounce;
        enum { BOUNCE_SIZE = 256 << 10 };
        if (!bounce && !(bounce = malloc(BOUNCE_SIZE))) { errno = ENOMEM; return -1; }
        size_t done = 0;
        while (done < n) {
            uint64_t at = a + done;
            size_t step = n - done < BOUNCE_SIZE ? n - done : BOUNCE_SIZE;
            bool guest = at >= g_lo && at < g_hi;
            if (guest && step > g_hi - at) step = (size_t)(g_hi - at);
            if (!guest && at < g_lo && step > g_lo - at) step = (size_t)(g_lo - at);
            ssize_t r = pread(fd, guest ? bounce : (uint8_t *)buf + done, step, off + (off_t)done);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return done ? (ssize_t)done : -1;
            if (r == 0) break;
            if (guest) memcpy((uint8_t *)buf + done, bounce, (size_t)r);
            done += (size_t)r;
        }
        return (ssize_t)done;
    }
#endif
    // (not decided yet, -1: the careful way, the first query may be arming right now)
    if (!atomic_load(&g_wt) || a >= g_hi || a + n <= g_lo) return pread(fd, buf, n, off);
    size_t done = 0;
    for (int refused = 0; done < n;) {
        wt_disarm(a + done, n - done);
        ssize_t r = pread(fd, (char *)buf + done, n - done, off + (off_t)done);
        if (r > 0) { done += (size_t)r; refused = 0; continue; }
        if (r == 0) break;
        if (errno == EINTR) continue;
        if (errno != EFAULT) return done ? (ssize_t)done : -1;
        atomic_fetch_add_explicit(&wt_n_efault, 1, memory_order_relaxed);
        if (++refused < 8) continue;
        char tmp[4096];
        uint64_t d = a + done;
        size_t len = n - done < sizeof tmp ? n - done : sizeof tmp;
        if (d < g_lo || d >= g_hi) { errno = EFAULT; return done ? (ssize_t)done : -1; }
        if (len > g_hi - d) len = (size_t)(g_hi - d);  // (up to the window's end: past it, not ours)
        r = pread(fd, tmp, len, off + (off_t)done);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return done ? (ssize_t)done : r;
        memcpy((char *)buf + done, tmp, (size_t)r);
        done += (size_t)r;
        refused = 0;
    }
    return (ssize_t)done;
}

bool plat_committed(uint64_t addr, uint64_t *end) {
    if (!g_lo || addr < g_lo || addr >= g_hi) { *end = addr + PLAT_PAGE; return false; }
    uint64_t idx = (addr - g_lo) / COMMIT_CHUNK;
    if (atomic_load(&g_chunk[idx]) != CHUNK_READY) {
        *end = g_lo + (idx + 1) * COMMIT_CHUNK;
        return false;
    }
    uint64_t n = idx;
    while (n + 1 < MAX_CHUNKS && n - idx < 4096 && atomic_load(&g_chunk[n + 1]) == CHUNK_READY) n++;
    *end = g_lo + (n + 1) * COMMIT_CHUNK;
    return true;
}

int plat_protect(uint64_t addr, uint64_t size, int prot) {
    int p = prot == PLAT_PROT_NONE ? PROT_NONE : prot == PLAT_PROT_READ ? PROT_READ : PROT_READ | PROT_WRITE;
    if (addr >= g_lo && addr < g_hi) {
        plat_commit(addr, size);
        ww_forget(addr, size);
        wt_forget(addr, size);
    }
    return mprotect((void *)(uintptr_t)addr, size, p) == 0 ? 0 : -1;
}

// ---- time
uint64_t plat_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void plat_sleep_until_ns(uint64_t t) {
    // A 1 us timer slack (50 us by default) ends the sleep close to t, so the spin at the end can be short: spinning
    // keeps a big core awake, which costs battery and thermal headroom on a phone.
    static __thread bool slack_set;
    if (!slack_set) { prctl(PR_SET_TIMERSLACK, 1UL, 0, 0, 0); slack_set = true; }
    for (;;) {
        uint64_t now = plat_now_ns();
        if (now >= t) return;
        uint64_t left = t - now;
        if (left < 50000) { sched_yield(); continue; }  // (the last bit: spinning beats a syscall)
        // Asleep until 50 us before t (an absolute time on plat_now_ns's clock). (It was given the time left as if it
        // were absolute: long past, so it returned at once and every sleep was a busy loop of syscalls.)
        uint64_t wake = t - 50000;
        struct timespec due = {(time_t)(wake / 1000000000ull), (long)(wake % 1000000000ull)};
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL);  // (EINTR: the loop re-reads the clock)
    }
}

// (MHGU_PERF_SLEEP_COARSE) No 1 us timer slack set (a thread that never asked for a precise sleep keeps the system's
// 50 us, and the kernel may wake it with others) and no yield spin over the last 50 us: one syscall, a little later.
void plat_sleep_coarse_until_ns(uint64_t t) {
    struct timespec due = {(time_t)(t / 1000000000ull), (long)(t % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL) == EINTR) {}
}

// ---- process
static int g_thread_names;  // MHGU_PERF_THREADNAMES (plat_thread_name; set by plat_init, before the runtime's threads)

void plat_init(void) {
    // send() on a dropped Local Play connection gives EPIPE here instead of killing the process: Windows reports
    // WSAEPIPE to the caller, which is what nn::socket expects.
    signal(SIGPIPE, SIG_IGN);
    const char *e = getenv("MHGU_PERF_THREADNAMES");
    __atomic_store_n(&g_thread_names, e ? atoi(e) > 0 : true, __ATOMIC_RELEASE);  // (unset: on)
    ww_start_late();  // environment is loaded before plat_init; register any already-backed guest chunks
#ifdef HAVE_UFFD_WP
    int ww_reason = atomic_load(&g_ww);
    int ww_error = atomic_load(&g_ww_errno);
    if (ww_reason == -10) {
        fprintf(stderr, "[plat] Android safe default: mprotect write tracking; MHGU_WRITE_WATCH=sync opts in to experimental userfaultfd\n");
        diag_log_detail("[write-watch] Android safe default is mprotect; synchronous userfaultfd is opt-in\n");
    } else if (ww_reason != 1 && ww_reason != -2 && ww_reason != -9) {
        const char *why = ww_reason == -3 ? "userfaultfd syscall failed or was denied" :
                          ww_reason == -4 ? "UFFDIO_API failed or write-protect is unavailable" :
                          ww_reason == -5 ? "page geometry, allocation or worker-thread setup failed" :
                          ww_reason == -6 ? "guest-memory chunk registration failed" :
                          ww_reason == -8 ? "write-protect fault recovery failed" : "write-watch initialization failed";
        const char *err_text = ww_error ? strerror(ww_error) : "no errno captured";
        fprintf(stderr, "[plat] userfaultfd unavailable (reason %d: %s, error %d: %s); mprotect is the fallback\n",
                ww_reason, why, ww_error, err_text);
        diag_log_detail("[write-watch] userfaultfd unavailable: reason=%d (%s), error %d: %s); mprotect fallback active\n",
                        ww_reason, why, ww_error, err_text);
    }
#endif
    fprintf(stderr, "[plat] page write tracking mode: %s\n", plat_write_watch_mode());
    diag_log_detail("[write-watch] backend initialized: %s; cumulative protection faults=%llu; renderer query summaries enabled\n",
                    plat_write_watch_mode(), (unsigned long long)plat_write_watch_faults());
}

// (platform.h) The kernel keeps 15 characters of it: a longer name is cut, never refused.
void plat_thread_name(const char *name) {
    if (!__atomic_load_n(&g_thread_names, __ATOMIC_ACQUIRE)) return;
    char n[16];
    snprintf(n, sizeof n, "%s", name);
    pthread_setname_np(pthread_self(), n);
}

unsigned long plat_process_id(void) { return (unsigned long)getpid(); }
bool plat_wait_process(unsigned long pid) {
    struct timespec pause = {0, 10000000};
    for (int i = 0; i < 3000; ++i) {
        if (kill((pid_t)pid, 0) < 0) return errno == ESRCH;
        nanosleep(&pause, NULL);
    }
    return false;
}

bool plat_exe_path(char *buf, size_t size) {
    const char *home = getenv("MHGU_HOME");
    if (!home || !*home) return false;
    return snprintf(buf, size, "%s/mhgurecomp", home) < (int)size;
}

// Started on its own: run in the executable's folder (MHGU_HOME: in that folder instead); with nobody watching stderr (a launcher, a .desktop entry, `&`)
// the log goes to log.txt and plat_fatal_notice then points the player at it.
static bool g_own_log;

// (1.0.1, diag) log.txt never grows past LOG_CAP: past it, what came after its first LOG_KEEP bytes is cut and the log goes
// on from a line that says so. The start (the phone, the GPU, the settings) and the latest lines (what led to an error)
// stay; Share log takes the start and the end too, and a log of tens of MB was no use to anyone (Discord takes 25 MB).
#define LOG_CAP (32ll << 20)
#define LOG_KEEP (4ll << 20)

// Mod, Forge and guest-plugin diagnostics can be very chatty (a probe may log every animation frame).
// The setting is read atomically once per line so it can be changed from the settings menu without restarting.
static bool log_tee_mod_line(const char *line, size_t n) {
    if (config_live_mod_logging()) return false;
    // The concise enabled-mod list is useful even when verbose mod logging is off.
    static const char keep[] = "[mods] enabled:";
    if (n >= sizeof keep - 1 && !memcmp(line, keep, sizeof keep - 1)) return false;
    // Routine mod, Forge, and guest/plugin diagnostics stay behind ModLogging.
    static const char *const prefixes[] = {"[mods]", "[forge]", "[guest]", "[plugin-perf]", "[forge-fs]"};
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++) {
        size_t len = strlen(prefixes[i]);
        if (n >= len && !memcmp(line, prefixes[i], len)) return true;
    }
    return false;
}

static void log_tee_write(FILE *log, const char *data, size_t n, long long *written, int *cuts) {
    if (!n) return;
    fwrite(data, 1, n, log);
    *written += (long long)n;
    if (*written > LOG_CAP) {
        fflush(log);
        if (ftruncate(fileno(log), LOG_KEEP) == 0 && fseek(log, LOG_KEEP, SEEK_SET) == 0) {
            *written = LOG_KEEP + fprintf(log, "\n[log] (cut %d) the lines after the first %lld MB up to here were left out: "
                                               "the log stays under %lld MB\n", ++*cuts, LOG_KEEP >> 20, LOG_CAP >> 20);
            fflush(log);
        }
    }
}

static void *log_tee(void *arg) {
    plat_thread_name("logtee");
    struct { int fd; FILE *log; } *t = arg;
    char buf[4096], line[4096];
    size_t n = 0;
    long long written = 0;
    int cuts = 0;
    bool checked = false, drop_line = false;
    for (;;) {
        ssize_t r = read(t->fd, buf, sizeof buf);
        if (r <= 0) { if (r < 0 && errno == EINTR) continue; break; }
        for (ssize_t i = 0; i < r; i++) {
            char ch = buf[i];
            if (!drop_line) {
                line[n++] = ch;
                // The longest filtered prefix is shorter than this. Short lines are classified at newline.
                if (!checked && (n >= 16 || ch == '\n')) {
                    drop_line = log_tee_mod_line(line, n);
                    checked = true;
                    if (drop_line) n = 0;
                }
                // Keep long unfiltered lines bounded, as the old tee did.
                if (!drop_line && n == sizeof line - 1 && ch != '\n') {
                    line[n] = 0;
                    log_tee_write(t->log, line, n, &written, &cuts);
                    __android_log_write(ANDROID_LOG_INFO, "MHGU", line);
                    n = 0;
                }
            }
            if (ch == '\n') {
                if (!drop_line && n) {
                    log_tee_write(t->log, line, n, &written, &cuts);
                    if (line[n - 1] == '\n') line[n - 1] = 0;
                    else line[n] = 0;
                    __android_log_write(ANDROID_LOG_INFO, "MHGU", line);
                }
                n = 0;
                checked = false;
                drop_line = false;
            }
        }
        fflush(t->log);
    }
    if (n && !drop_line) {
        line[n] = 0;
        log_tee_write(t->log, line, n, &written, &cuts);
        __android_log_write(ANDROID_LOG_INFO, "MHGU", line);
        fflush(t->log);
    }
    return NULL;
}
void plat_standalone(void) {
    char exe[PATH_MAX];
    const char *home = getenv("MHGU_HOME");
    if (home && *home) {
        mkdir(home, 0755);
        if (chdir(home) != 0) { /* the folder we are in will do */ }
    } else if (plat_exe_path(exe, sizeof exe)) {
        char *s = strrchr(exe, '/');
        if (s) { *s = 0; if (chdir(exe) != 0) { /* the folder we are in will do */ } }
    }
    // log.txt in the home folder and every retained line to logcat (adb logcat -s MHGU): stderr goes to a pipe a
    // thread reads. ModLogging Off keeps enabled-mod names but filters routine mod/Forge/plugin details. Crash reports remain.
    int fds[2];
    // (kept: after a crash the share screen sends them; 1.0.1: two sessions back, so a crash's log outlives one more start)
    rename("log_prev.txt", "log_prev2.txt");
    rename("log.txt", "log_prev.txt");
    FILE *log = fopen("log.txt", "w");
    if (log && pipe(fds) == 0) {
        setvbuf(log, NULL, _IOLBF, 0);
        dup2(fds[1], STDERR_FILENO);
        close(fds[1]);
        static struct { int fd; FILE *log; } tee;
        tee.fd = fds[0], tee.log = log;
        pthread_t th;
        pthread_create(&th, NULL, log_tee, &tee);
        pthread_detach(th);
        setvbuf(stderr, NULL, _IONBF, 0);
        g_own_log = true;
    } else if (log) {
        fclose(log);
        if (freopen("log.txt", "w", stderr)) { setvbuf(stderr, NULL, _IONBF, 0); g_own_log = true; }
    }
}

// $XDG_DATA_HOME/MHGURecomp, else ~/.local/share/MHGURecomp (docs/STATUS.md "Save data", runtime/platform.h).
static bool mkdir_p(const char *path) {
    char buf[PATH_MAX];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *s = buf + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        if (mkdir(buf, 0777) != 0 && errno != EEXIST) return false;
        *s = '/';
    }
    return mkdir(buf, 0777) == 0 || errno == EEXIST;
}

bool plat_user_dir(char *buf, size_t size) {
    const char *base = getenv("XDG_DATA_HOME");
    char fallback[PATH_MAX];
    if (!base || !*base) {
        const char *home = getenv("HOME");
        if (!home || !*home) return false;
        snprintf(fallback, sizeof fallback, "%s/.local/share", home);
        base = fallback;
    }
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof dir, "%s/MHGURecomp", base) >= (int)sizeof dir) return false;
    if (!mkdir_p(dir)) return false;
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    snprintf(buf, size, "%s", dir);
    return true;
}

static int count_files(const char *dir, int depth) {
    DIR *dd = depth > 32 ? NULL : opendir(dir);
    if (!dd) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        char sub[PATH_MAX];
        if (snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name) >= (int)sizeof sub) continue;
        int type = e->d_type;
        if (type == DT_UNKNOWN || type == DT_LNK) {  // (file systems without types; links: what they point at)
            struct stat st;
            type = stat(sub, &st) != 0 ? DT_UNKNOWN : S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_UNKNOWN;
        }
        if (type == DT_DIR) n += count_files(sub, depth + 1);
        else if (type == DT_REG) n++;
    }
    closedir(dd);
    return n;
}
int plat_count_files(const char *dir) { return count_files(dir, 0); }
// (paths are UTF-8 here already)
bool plat_path_from_utf8(const char *utf8, char *out, size_t size) { return snprintf(out, size, "%s", utf8) < (int)size; }
bool plat_path_to_utf8(const char *native, char *out, size_t size) { return snprintf(out, size, "%s", native) < (int)size; }

void plat_error_box(const char *msg) {
    fprintf(stderr, "\n*** %s\n", msg);
    __android_log_write(ANDROID_LOG_ERROR, "MHGU", msg);
    // SDL's message box (an Android dialog over the activity), looked up at run time: the platform layer does not link
    // to SDL. In the game's window colours: wine-dark, cream text, a bronze button.
    typedef bool (*Box)(const SDL_MessageBoxData *, int *);
    Box box = (Box)dlsym(RTLD_DEFAULT, "SDL_ShowMessageBox");
    if (!box) return;
    static const SDL_MessageBoxColorScheme look = {{{38, 18, 14}, {240, 228, 200}, {196, 150, 70}, {62, 38, 22}, {112, 76, 28}}};
    const SDL_MessageBoxButtonData ok = {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "OK"};
    const SDL_MessageBoxData data = {SDL_MESSAGEBOX_ERROR, NULL, "MHGU", msg, 1, &ok, &look};
    int pressed;
    box(&data, &pressed);
}

// The game's error screen, in a process of its own (LogShareActivity): this one is about to end, and sharing the log
// must outlive it. SDL looked up at run time, as in plat_error_box. why: what went wrong, for the screen to say
// (GameActivity.crashReportWhy; NULL: crashReport)
static bool crash_screen(const char *why) {
    typedef void *(*Get)(void);
    Get get_env = (Get)dlsym(RTLD_DEFAULT, "SDL_GetAndroidJNIEnv"), get_act = (Get)dlsym(RTLD_DEFAULT, "SDL_GetAndroidActivity");
    JNIEnv *env = get_env ? (JNIEnv *)get_env() : NULL;
    jobject act = env && get_act ? (jobject)get_act() : NULL;
    if (!act) return false;
    jclass cls = (*env)->GetObjectClass(env, act);
    bool ok = false;
    if (cls && why) {
        jmethodID m = (*env)->GetStaticMethodID(env, cls, "crashReportWhy", "(Ljava/lang/String;)V");
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env), m = NULL;
        jstring s = m ? (*env)->NewStringUTF(env, why) : NULL;
        if (s) (*env)->CallStaticVoidMethod(env, cls, m, s);
        ok = s && !(*env)->ExceptionCheck(env);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (s) (*env)->DeleteLocalRef(env, s);
    }
    if (cls && !ok) {
        jmethodID m = (*env)->GetStaticMethodID(env, cls, "crashReport", "()V");
        if (m) (*env)->CallStaticVoidMethod(env, cls, m);
        ok = m && !(*env)->ExceptionCheck(env);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->DeleteLocalRef(env, act);
    return ok;
}

int plat_thread_create(void *(*fn)(void *), void *arg, size_t stack) {
    pthread_attr_t attr;
    pthread_t th;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);  // (mapped, not committed: pages come as the stack grows)
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);  // (nobody joins it: its stack goes when it ends)
    int err = pthread_create(&th, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return err;
}

void plat_fatal_notice_why(const char *why) {
    int config_language(void);
    if (!g_own_log) return;
    const char *msg = settings_text(config_language(), "The game stopped because of an error. The details are in log.txt, "
                                                       "in Android/data/com.mhgu.recomp/files.");
    if (why && !strcmp(why, "file_cut"))
        msg = settings_text(config_language(), "The game stopped: one of its files is shorter than it should be, or damaged (cut "
                                               "short when it was copied). Copy the romfs folder to the device again; System › "
                                               "Your game › Verify game files names the file.");
    if (crash_screen(why)) {
        fprintf(stderr, "\n*** %s\n", msg);
        usleep(300000);  // (the log's last lines on their way to the file: stderr is a pipe, log_tee)
        return;
    }
    plat_error_box(msg);
}

void plat_fatal_notice(void) { plat_fatal_notice_why(NULL); }

// (1.0.1, diag) An ARM core's name by its implementer and part (/proc/cpuinfo), for the [device] cpus line
static const char *core_name(unsigned impl, unsigned part) {
    if (impl == 0x41) switch (part) {
        case 0xd03: return "Cortex-A53"; case 0xd04: return "Cortex-A35"; case 0xd05: return "Cortex-A55";
        case 0xd07: return "Cortex-A57"; case 0xd08: return "Cortex-A72"; case 0xd09: return "Cortex-A73";
        case 0xd0a: return "Cortex-A75"; case 0xd0b: return "Cortex-A76"; case 0xd0d: return "Cortex-A77";
        case 0xd41: return "Cortex-A78"; case 0xd44: return "Cortex-X1"; case 0xd46: return "Cortex-A510";
        case 0xd47: return "Cortex-A710"; case 0xd48: return "Cortex-X2"; case 0xd4d: return "Cortex-A715";
        case 0xd4e: return "Cortex-X3"; case 0xd80: return "Cortex-A520"; case 0xd81: return "Cortex-A720";
        case 0xd82: return "Cortex-X4"; case 0xd85: return "Cortex-X925"; case 0xd87: return "Cortex-A725";
        default: return NULL;
    }
    if (impl == 0x51) switch (part) {
        case 0x800: return "Kryo 2xx Gold"; case 0x801: return "Kryo 2xx Silver"; case 0x802: return "Kryo 3xx Gold";
        case 0x803: return "Kryo 3xx Silver"; case 0x804: return "Kryo 4xx Gold"; case 0x805: return "Kryo 4xx Silver";
        default: return NULL;
    }
    return NULL;
}

static long sys_long(const char *path) {
    FILE *f = fopen(path, "re");
    long v = -1;
    if (f) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); }
    return v;
}

static long meminfo_kb(const char *name) {
    FILE *f = fopen("/proc/meminfo", "re");
    if (!f) return -1;
    char line[160];
    long v = -1;
    size_t len = strlen(name);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, name, len)) { v = atol(line + len); break; }
    fclose(f);
    return v;
}

// The rest of the phone for the log, once at the start (system properties, /proc and /sys: a few ms): its build and
// security patch, kernel, ABIs, page size, the board, the system's GPU libraries and its updatable driver, low-RAM mode,
// each CPU cluster (cores, kind, top clock), memory and swap, and the free storage where the app keeps its files
static void log_device_more(void) {
    static const char *const props[][2] = {
        {"ro.build.version.security_patch", "security patch"}, {"ro.build.fingerprint", "build"},
        {"ro.product.cpu.abilist", "ABIs"}, {"ro.board.platform", "board"}, {"ro.hardware.vulkan", "vulkan HAL"},
        {"ro.hardware.egl", "EGL"}, {"ro.gfx.driver.0", "updatable GPU driver"}, {"ro.config.low_ram", "low RAM"},
        {"ro.product.first_api_level", "first API level"}, {"ro.vendor.build.security_patch", "vendor patch"}};
    char line[1200];
    int o = snprintf(line, sizeof line, "[device] system:");
    for (size_t i = 0; i < sizeof props / sizeof *props; i++) {
        char v[PROP_VALUE_MAX] = "";
        __system_property_get(props[i][0], v);
        if (*v && o < (int)sizeof line - 40) o += snprintf(line + o, sizeof line - o, "%s %s %s", i ? ";" : "", props[i][1], v);
    }
    struct utsname u;
    if (uname(&u) == 0) o += snprintf(line + o, sizeof line - o, "; kernel %s %s", u.release, u.machine);
    snprintf(line + o, sizeof line - o, "; page size %ld KB", sysconf(_SC_PAGESIZE) >> 10);
    fprintf(stderr, "%s\n", line);
    // CPU clusters: a cpufreq policy per cluster, its cores (related_cpus) and its top clock; the cores' kind from /proc/cpuinfo
    unsigned impl[32] = {0}, part[32] = {0};
    FILE *ci = fopen("/proc/cpuinfo", "re");
    if (ci) {
        int cpu = -1;
        char l[256];
        while (fgets(l, sizeof l, ci)) {
            if (!strncmp(l, "processor", 9)) { const char *c = strchr(l, ':'); cpu = c ? atoi(c + 1) : -1; }
            else if (cpu >= 0 && cpu < 32 && !strncmp(l, "CPU implementer", 15)) { const char *c = strchr(l, ':'); if (c) impl[cpu] = (unsigned)strtoul(c + 1, NULL, 0); }
            else if (cpu >= 0 && cpu < 32 && !strncmp(l, "CPU part", 8)) { const char *c = strchr(l, ':'); if (c) part[cpu] = (unsigned)strtoul(c + 1, NULL, 0); }
        }
        fclose(ci);
    }
    o = snprintf(line, sizeof line, "[device] cpus:");
    int clusters = 0;
    for (int p = 0; p < 32 && o < (int)sizeof line - 80; p++) {
        char path[96], rel[64] = "";
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/related_cpus", p);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (!fgets(rel, sizeof rel, f)) rel[0] = 0;
        fclose(f);
        rel[strcspn(rel, "\n")] = 0;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_max_freq", p);
        long top = sys_long(path);
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_min_freq", p);
        long low = sys_long(path);
        const char *name = p < 32 ? core_name(impl[p], part[p]) : NULL;
        char kind[48];
        if (name) snprintf(kind, sizeof kind, "%s", name);
        else snprintf(kind, sizeof kind, "0x%x:0x%x", p < 32 ? impl[p] : 0, p < 32 ? part[p] : 0);
        char lows[16] = "?", tops[16] = "?";  // (one that can't be read says "?", not a number)
        if (low > 0) snprintf(lows, sizeof lows, "%ld", low / 1000);
        if (top > 0) snprintf(tops, sizeof tops, "%ld", top / 1000);
        o += snprintf(line + o, sizeof line - o, "%s cores %s %s %s-%s MHz", clusters++ ? "," : "", rel, kind, lows, tops);
    }
    if (!clusters) snprintf(line + o, sizeof line - o, " no cpufreq policies readable");
    fprintf(stderr, "%s\n", line);
    struct statvfs vs;
    char storage[96] = "?";
    if (statvfs(".", &vs) == 0)  // (the app's home folder: the current one)
        snprintf(storage, sizeof storage, "%llu MB free of %llu MB", (unsigned long long)vs.f_bavail * vs.f_frsize >> 20,
                 (unsigned long long)vs.f_blocks * vs.f_frsize >> 20);
    fprintf(stderr, "[device] memory: %ld MB, available %ld MB, swap %ld MB (%ld free); the app's folder: %s\n",
            meminfo_kb("MemTotal:") / 1024, meminfo_kb("MemAvailable:") / 1024, meminfo_kb("SwapTotal:") / 1024,
            meminfo_kb("SwapFree:") / 1024, storage);
}

// (1.0.1, diag) A line from the app's Java side into this log (com.mhgu.recomp.Diag.nativeLine: the phone's state the
// system gives Java - battery, power saving, the network's kind, the screen - and its events - trimmed memory, the
// thermal status, the network changing). false: the log is not this process's yet (the line went nowhere)
JNIEXPORT jboolean JNICALL Java_com_mhgu_recomp_Diag_nativeLine(JNIEnv *env, jclass cls, jstring text) {
    (void)cls;
    if (!g_own_log || !text) return JNI_FALSE;
    const char *s = (*env)->GetStringUTFChars(env, text, NULL);
    if (!s) return JNI_FALSE;
    char line[4096];
    snprintf(line, sizeof line, "%s\n", s);  // (one write: whole lines between the game's)
    fputs(line, stderr);
    (*env)->ReleaseStringUTFChars(env, text, s);
    return JNI_TRUE;
}

// (1.0.1, diag) The battery's temperature, tenths of a degree C, as the Java side gets it (Diag.java: each
// ACTION_BATTERY_CHANGED while the game runs): the heat line's where its sysfs file can't be read (platform/android_perf.c)
static atomic_int g_battery_tenths = INT_MIN;
int diag_battery_tenths(void) { return atomic_load_explicit(&g_battery_tenths, memory_order_relaxed); }
JNIEXPORT void JNICALL Java_com_mhgu_recomp_Diag_nativeBattery(JNIEnv *env, jclass cls, jint tenths) {
    (void)env, (void)cls;
    atomic_store_explicit(&g_battery_tenths, tenths, memory_order_relaxed);
}

// (1.0.1, diag) The same, as an event of the session's: "[app] 0:12:34: <text>" (Diag.event)
JNIEXPORT jboolean JNICALL Java_com_mhgu_recomp_Diag_nativeEvent(JNIEnv *env, jclass cls, jstring text) {
    (void)cls;
    if (!g_own_log || !text) return JNI_FALSE;
    const char *s = (*env)->GetStringUTFChars(env, text, NULL);
    if (!s) return JNI_FALSE;
    const char *diag_clock(void);
    char line[4096];
    snprintf(line, sizeof line, "[app] %s: %s\n", diag_clock(), s);
    fputs(line, stderr);
    (*env)->ReleaseStringUTFChars(env, text, s);
    return JNI_TRUE;
}

// Which phone, for a log someone else reads (not everyone who sends one knows its chip)
void plat_log_device(void) {
    char maker[PROP_VALUE_MAX] = "", model[PROP_VALUE_MAX] = "", soc[PROP_VALUE_MAX] = "", hw[PROP_VALUE_MAX] = "", ver[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.manufacturer", maker);
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.soc.model", soc);
    __system_property_get("ro.hardware", hw);
    __system_property_get("ro.build.version.release", ver);
    extern bool gamelib_cpu_lse(void);
    fprintf(stderr, "[device] %s %s, Android %s (API %d), chip %s (%s), %ld CPUs, %lld MB, LSE atomics %s\n", maker, model, ver,
            android_get_device_api_level(), soc[0] ? soc : "?", hw, sysconf(_SC_NPROCESSORS_CONF),
            (long long)sysconf(_SC_PHYS_PAGES) * sysconf(_SC_PAGESIZE) >> 20, gamelib_cpu_lse() ? "yes" : "no");
    log_device_more();
}

// ---- diagnostics
const char *plat_symbol(uint64_t pc, uint64_t *offset) {
    static __thread char name[PATH_MAX], exe[PATH_MAX];
    Dl_info di;
    if (!dladdr((void *)(uintptr_t)pc, &di) || !di.dli_fname) return NULL;
    if (!exe[0] && !plat_exe_path(exe, sizeof exe)) snprintf(exe, sizeof exe, "-");
    if (!strcmp(di.dli_fname, exe)) return NULL;  // (the caller prints "mhgurecomp+<off>" for the executable itself)
    const char *slash = strrchr(di.dli_fname, '/');
    snprintf(name, sizeof name, "%s", slash ? slash + 1 : di.dli_fname);
    if (offset) *offset = pc - (uint64_t)(uintptr_t)di.dli_fbase;
    return name;
}

const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);  // runtime/dispatch.c

typedef struct { void **bt; int n, max; } BtState;
static _Unwind_Reason_Code bt_step(struct _Unwind_Context *ctx, void *arg) {
    BtState *s = arg;
    uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc && s->n < s->max) s->bt[s->n++] = (void *)pc;
    return s->n < s->max ? _URC_NO_REASON : _URC_END_OF_STACK;
}

void plat_print_backtrace(void) {
    void *bt[64];
    BtState st = {bt, 0, 64};
    _Unwind_Backtrace(bt_step, &st);
    int n = st.n;
    Dl_info self;
    uint64_t exe = dladdr((void *)(uintptr_t)&plat_print_backtrace, &self) ? (uint64_t)(uintptr_t)self.dli_fbase : 0;
    for (int i = 0; i < n; i++) {
        uint64_t pc = (uint64_t)(uintptr_t)bt[i], off = 0;
        const char *s = rt_host_fn_name(pc, &off);
        if (!s) s = plat_symbol(pc, &off);
        if (s) fprintf(stderr, "  #%-2d %016llx %s+%llx\n", i, (unsigned long long)pc, s, (unsigned long long)off);
        else fprintf(stderr, "  #%-2d %016llx mhgurecomp+%llx\n", i, (unsigned long long)pc,
                     (unsigned long long)(exe ? pc - exe : 0));
    }
}

static const char *sig_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGILL: return "SIGILL";
    default: return "signal";
    }
}

// 1 write, 0 read, -1 unknown
#if defined(__aarch64__)
// (the ESR record the kernel puts in the signal frame: data abort, WnR is bit 6)
static int fault_is_write(ucontext_t *ctx) {
    struct _aarch64_ctx *h = (struct _aarch64_ctx *)(void *)ctx->uc_mcontext.__reserved;
    for (int i = 0; i < 64 && h->magic; i++) {
        if (h->magic == ESR_MAGIC) return (((struct esr_context *)h)->esr >> 6) & 1;
        if (!h->size) break;
        h = (struct _aarch64_ctx *)((char *)h + h->size);
    }
    return -1;
}
#define FAULT_PC(ctx) ((uint64_t)(ctx)->uc_mcontext.pc)
#define FAULT_LR(ctx) ((uint64_t)(ctx)->uc_mcontext.regs[30])
#else  // x86_64 (the emulator)
static int fault_is_write(ucontext_t *ctx) { return (ctx->uc_mcontext.gregs[REG_ERR] & 2) != 0; }
#define FAULT_PC(ctx) ((uint64_t)(ctx)->uc_mcontext.gregs[REG_RIP])
static uint64_t fault_lr(ucontext_t *ctx) {
    uint64_t sp = (uint64_t)ctx->uc_mcontext.gregs[REG_RSP], end = 0;
    return plat_committed(sp, &end) && end - sp >= 8 ? *(const uint64_t *)(uintptr_t)sp : 0;
}
#define FAULT_LR(ctx) fault_lr(ctx)
#endif

static void fault_handler(int sig, siginfo_t *si, void *uc) {
    ucontext_t *ctx = (ucontext_t *)uc;
    uint64_t fa = si && si->si_addr ? (uint64_t)(uintptr_t)si->si_addr : 0;
    int saved_errno = errno;  // (the interrupted code may be between a call and its errno check)
    // A write to a block the renderer watches. Before lazy_commit: that one resumes any fault in a backed chunk, and a
    // read-only page would fault again forever.
    if (sig == SIGSEGV && wt_fault(fa)) { errno = saved_errno; return; }
    if ((sig == SIGSEGV || sig == SIGBUS) && !wt_protected(fa) && lazy_commit(fa)) {  // (a guest page first touched: back it, resume)
        if (plat_touch_hook) plat_touch_hook(fa - g_lo, fault_is_write(ctx));
        errno = saved_errno;
        return;
    }
    uint64_t pc = FAULT_PC(ctx);
    uint64_t lr = FAULT_LR(ctx);
    char what[80];
    snprintf(what, sizeof what, "%s (code %d, addr %llx)", sig_name(sig), si ? si->si_code : 0,
             (unsigned long long)fa);
    rt_fault_report(what, fa, pc, lr);
    _exit(139);  // (rt_fault_report does not return)
}

void plat_crash_handler_install(void) {
    // A guard page under an exhausted stack faults with no room left to run a handler, so run it on its own stack.
    // Signal stacks are per thread: this covers the calling thread, guest threads keep theirs.
    // Signal stacks are per thread, and guest threads fault into fresh pages all the time: each gets its own (bionic's
    // default one is small for the fault report).
    static __thread void *altstack;
    stack_t old;
    if (!altstack && sigaltstack(NULL, &old) == 0 && !(old.ss_flags & SS_ONSTACK)) {
        size_t size = 256 * 1024;
        void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            stack_t ss = {.ss_sp = p, .ss_size = size};
            if (sigaltstack(&ss, NULL) == 0) altstack = p;
            else munmap(p, size);
        }
    }
    struct sigaction sa = {0};
    sa.sa_sigaction = fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}
