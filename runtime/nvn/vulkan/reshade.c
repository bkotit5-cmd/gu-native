#include "reshade.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __ANDROID__
#include <errno.h>
#include <dirent.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <android/bitmap.h>
#include <android/imagedecoder.h>
#endif

#include "../../diag.h"
#include "../../config.h"
#include "../../reshade_fx.h"
#include "../../reshade_preset_runtime.h"
#include "shaders.h"

extern bool vk_window_hdr(void);
extern bool vk_framegen_enabled(void);
extern TexBackend *vk_present_depth_texture(void);
extern const char *vk_present_depth_status(void);
extern uint32_t vk_present_depth_level(void);
extern uint32_t vk_present_depth_layer(void);
extern void vk_gpuprof_reshade_mark(VkCommandBuffer cb, const char *technique, const char *pass, bool compute, bool begin);

#define RESHADE_MAX_BINDINGS 96
#define RESHADE_MAX_SAMPLERS 96
#define RESHADE_MAX_STORAGE_BINDINGS 96
#define RESHADE_MAX_TEXTURES 128
#define RESHADE_MAX_PASSES 128
#define RESHADE_MAX_TARGETS 48
#define RESHADE_MAX_SPIRV_BYTES (16u << 20)
#define RESHADE_MAX_UNIFORM_BYTES (1u << 20)
#define RESHADE_MAX_EFFECT_BYTES (8u << 20)
#define RESHADE_MAX_PRESET_EFFECTS 256
#define RESHADE_MAX_TARGET_BYTES (256ull << 20)
#define RESHADE_MAX_STENCIL_TARGETS 8
#define RESHADE_MAX_FRAMECOUNT_UNIFORMS 512

typedef struct {
    MhguReshadeFxTextureInfo info;
    TexBackend backend;
    VmaAllocation memory;
    bool allocated;
    bool external;
    bool scene_depth;
    char source_path[1600];
    uint64_t source_file_size;
    int64_t source_mtime;
    int64_t source_ctime;
    uint64_t source_inode;
} ReshadeTexture;

typedef struct {
    uint32_t binding;
    int32_t texture_index; /* -1 = current COLOR, -2 = current DEPTH */
    uint32_t level;
} ReshadeStorageBinding;

typedef struct {
    uint32_t binding;
    int32_t texture_index; /* -1 = the current COLOR/BackBuffer */
    VkSampler sampler;
    VkSampler nearest_sampler;
    uint32_t filter;
    bool srgb;
    bool scene_depth;
    bool anisotropy_requested;
    bool anisotropy_active;
    bool linear_filter_requested;
    bool filter_fallback_active;
    bool filter_state_known;
} ReshadeSampler;

typedef struct {
    VkShaderModule vertex;
    VkShaderModule fragment;
    VkShaderModule compute;
    VkDescriptorSetLayout set_layouts[3];
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkRenderPass render_pass;
    ReshadeSampler samplers[RESHADE_MAX_SAMPLERS];
    size_t sampler_count;
    ReshadeStorageBinding storage_bindings[RESHADE_MAX_STORAGE_BINDINGS];
    size_t storage_binding_count;
    bool is_compute;
    uint32_t dispatch_x, dispatch_y, dispatch_z;
    uint32_t vertex_count;
    VkPrimitiveTopology topology;
    int32_t output_textures[MHGU_RESHADEFX_RENDER_TARGETS]; /* -1 = default backbuffer */
    uint32_t output_count;
    bool clear_output;
    bool generate_mipmaps;
    bool srgb_write;
    bool stencil_enable;
    bool stencil_clear_before;
    int32_t stencil_target_index;
    uint32_t stencil_read_mask, stencil_write_mask, stencil_reference;
    VkCompareOp stencil_compare_op;
    VkStencilOp stencil_pass_op, stencil_fail_op, stencil_depth_fail_op;
    uint32_t blend_enable[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t source_color_blend_factor[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t dest_color_blend_factor[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t color_blend_op[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t source_alpha_blend_factor[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t dest_alpha_blend_factor[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t alpha_blend_op[MHGU_RESHADEFX_RENDER_TARGETS];
    uint32_t color_write_mask[MHGU_RESHADEFX_RENDER_TARGETS];
    bool uses_uniforms;
    size_t texture_base;
    size_t texture_count;
    size_t uniform_offset;
    size_t uniform_size;
    uint32_t technique_order;
    uint32_t pass_order;
    char technique_name[MHGU_RESHADEFX_NAME_MAX];
    char pass_name[MHGU_RESHADEFX_NAME_MAX];
} ReshadePass;

typedef struct {
    TexBackend backend;
    VmaAllocation memory;
    bool allocated;
} ReshadeBackbuffer;

typedef struct {
    TexBackend backend;
    VmaAllocation memory;
    uint32_t width, height;
    VkFormat format;
} ReshadeStencilTarget;

typedef struct {
    uint32_t offset;
    uint32_t size;
    int32_t kind;
    char name[MHGU_RESHADEFX_NAME_MAX];
} ReshadeFrameCountUniform;

typedef struct {
    uint64_t key;
    bool key_valid;
    bool ready;
    bool needs_depth;
    char effect_path[512];
    ReshadeTexture textures[RESHADE_MAX_TEXTURES];
    size_t texture_count;
    ReshadePass passes[RESHADE_MAX_PASSES];
    size_t pass_count;
    ReshadeBackbuffer backbuffers[2];
    ReshadeStencilTarget stencil_targets[RESHADE_MAX_STENCIL_TARGETS];
    size_t stencil_target_count;
    VkFormat backbuffer_format;
    uint8_t *uniform_data;
    size_t uniform_size;
    ReshadeFrameCountUniform framecount_uniforms[RESHADE_MAX_FRAMECOUNT_UNIFORMS];
    size_t framecount_uniform_count;
    uint64_t frame_count;
    uint64_t estimated_target_bytes;
    uint32_t input_width, input_height;
    uint32_t target_scale_percent;
} ReshadeRuntime;

static ReshadeRuntime g_reshade;
static uint64_t g_reshade_execution_logged_key;
static bool g_reshade_memory_retry_pending;
static uint64_t g_reshade_memory_retry_base_key;
static uint64_t g_reshade_memory_retry_frame;
static uint64_t g_reshade_memory_retry_submission;
static uint32_t g_reshade_memory_retry_scale;

typedef struct {
    uint32_t technique_order;
    uint32_t pass_order;
    uint32_t event_kind;
} ReshadeLoggedEvent;

static ReshadeLoggedEvent g_reshade_logged_events[RESHADE_MAX_PASSES * 2];
static size_t g_reshade_logged_event_count;
static uint64_t g_reshade_logged_event_key;

typedef struct {
    bool valid;
    VkImage image;
    uint32_t width, height;
    VkFormat format;
    uint64_t interval_clears;
    uint64_t total_clears;
} ReshadeStencilClearTargetStats;

typedef struct {
    bool enabled;
    bool runtime_key_valid;
    uint64_t runtime_key;
    uint64_t interval_start_ns;
    uint64_t interval_clears;
    uint64_t total_clears;
    ReshadeStencilClearTargetStats targets[RESHADE_MAX_STENCIL_TARGETS];
} ReshadeStencilClearStats;

static ReshadeStencilClearStats g_reshade_stencil_clear_stats;

/* Diagnostics only: the Vulkan clear command is always recorded by execute_pass.
   Detailed logging reports resource changes and five-second command-count summaries. */
static void reshade_stencil_clear_summary(uint64_t now_ns, const char *reason) {
    ReshadeStencilClearStats *stats = &g_reshade_stencil_clear_stats;
    if (!stats->interval_clears) return;

    const uint64_t elapsed_ns = now_ns >= stats->interval_start_ns
        ? now_ns - stats->interval_start_ns : 0;
    diag_log_detail("[shader][reshade][detail] stencil clear interval reason=%s duration_ms=%.1f recorded_commands=%llu runtime_total=%llu\n",
                    reason ? reason : "periodic", elapsed_ns / 1e6,
                    (unsigned long long)stats->interval_clears,
                    (unsigned long long)stats->total_clears);
    for (size_t i = 0; i < RESHADE_MAX_STENCIL_TARGETS; ++i) {
        ReshadeStencilClearTargetStats *target = &stats->targets[i];
        if (!target->interval_clears) continue;
        diag_log_detail("[shader][reshade][detail] stencil clear target interval index=%zu recorded_commands=%llu runtime_total=%llu image=%#llx extent=%ux%u format=%d\n",
                        i, (unsigned long long)target->interval_clears,
                        (unsigned long long)target->total_clears,
                        (unsigned long long)(uintptr_t)target->image,
                        target->width, target->height, (int)target->format);
        target->interval_clears = 0;
    }
    stats->interval_clears = 0;
    stats->interval_start_ns = now_ns;
}

static void reshade_stencil_clear_record(const ReshadePass *pass,
                                         const TexBackend *target) {
    ReshadeStencilClearStats *stats = &g_reshade_stencil_clear_stats;
    if (!diag_detailed_log_enabled()) {
        stats->enabled = false;
        return;
    }
    if (!pass || !target || !target->image) return;

    const uint64_t now_ns = plat_now_ns();
    if (!stats->enabled) {
        memset(stats, 0, sizeof *stats);
        stats->enabled = true;
    }
    if (!stats->runtime_key_valid || stats->runtime_key != g_reshade.key) {
        reshade_stencil_clear_summary(now_ns, "runtime-change");
        memset(stats->targets, 0, sizeof stats->targets);
        stats->runtime_key = g_reshade.key;
        stats->runtime_key_valid = true;
        stats->interval_start_ns = 0;
        stats->interval_clears = 0;
        stats->total_clears = 0;
    }

    const int32_t index = pass->stencil_target_index;
    if (index < 0 || (size_t)index >= RESHADE_MAX_STENCIL_TARGETS) return;
    ReshadeStencilClearTargetStats *state = &stats->targets[index];
    const bool changed = !state->valid || state->image != target->image ||
        state->width != target->width || state->height != target->height ||
        state->format != target->format;
    if (changed) {
        reshade_stencil_clear_summary(now_ns, "target-state-change");
        diag_log_detail("[shader][reshade][detail] stencil target state changed event=%s index=%d image=%#llx extent=%ux%u format=%d first_technique=%s first_pass=%s\n",
                        state->valid ? "resource-or-extent-format" : "first-use", index,
                        (unsigned long long)(uintptr_t)target->image,
                        target->width, target->height, (int)target->format,
                        pass->technique_name, pass->pass_name);
        state->valid = true;
        state->image = target->image;
        state->width = target->width;
        state->height = target->height;
        state->format = target->format;
    }

    if (!stats->interval_clears) stats->interval_start_ns = now_ns;
    ++stats->interval_clears;
    ++stats->total_clears;
    ++state->interval_clears;
    ++state->total_clears;
    if (now_ns >= stats->interval_start_ns &&
        now_ns - stats->interval_start_ns >= 5000000000ull)
        reshade_stencil_clear_summary(now_ns, "periodic");
}

static bool reshade_log_event_once(uint32_t technique_order,
                                   uint32_t pass_order,
                                   uint32_t event_kind) {
    if (g_reshade_logged_event_key != g_reshade.key) {
        g_reshade_logged_event_key = g_reshade.key;
        g_reshade_logged_event_count = 0;
    }
    for (size_t i = 0; i < g_reshade_logged_event_count; ++i) {
        const ReshadeLoggedEvent *event = &g_reshade_logged_events[i];
        if (event->technique_order == technique_order &&
            event->pass_order == pass_order &&
            event->event_kind == event_kind)
            return false;
    }
    if (g_reshade_logged_event_count >=
        sizeof g_reshade_logged_events / sizeof g_reshade_logged_events[0])
        return false;
    g_reshade_logged_events[g_reshade_logged_event_count++] =
        (ReshadeLoggedEvent){technique_order, pass_order, event_kind};
    return true;
}

static bool reshade_pass_uses_scene_depth(const ReshadePass *pass) {
    if (!pass) return false;
    for (size_t i = 0; i < pass->sampler_count; ++i)
        if (pass->samplers[i].texture_index == -2 || pass->samplers[i].scene_depth)
            return true;
    return false;
}

static bool reshade_technique_uses_scene_depth(uint32_t technique_order) {
    for (size_t i = 0; i < g_reshade.pass_count; ++i)
        if (g_reshade.passes[i].technique_order == technique_order &&
            reshade_pass_uses_scene_depth(&g_reshade.passes[i]))
            return true;
    return false;
}

static void reshade_refresh_depth_requirement(void) {
    g_reshade.needs_depth = false;
    for (size_t i = 0; i < g_reshade.pass_count; ++i) {
        if (reshade_pass_uses_scene_depth(&g_reshade.passes[i])) {
            g_reshade.needs_depth = true;
            break;
        }
    }
}

static uint32_t reshade_next_target_scale(uint32_t current) {
    switch (current) {
    case 100u: return 75u;
    case 75u: return 67u;
    case 67u: return 50u;
    case 50u: return 40u;
    case 40u: return 33u;
    default: return 0u;
    }
}

static size_t reshade_compute_pass_count(void) {
    size_t count = 0;
    for (size_t i = 0; i < g_reshade.pass_count; ++i)
        if (g_reshade.passes[i].is_compute) ++count;
    return count;
}

static uint64_t reshade_hash_bytes(uint64_t h, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < size; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t reshade_hash_string(uint64_t h, const char *s) {
    return reshade_hash_bytes(h, s, strlen(s));
}

static uint64_t reshade_hash_external_texture_files(uint64_t key) {
    for (size_t i = 0; i < g_reshade.texture_count; ++i) {
        const ReshadeTexture *texture = &g_reshade.textures[i];
        if (!texture->external || !texture->source_path[0]) continue;
        key = reshade_hash_string(key, texture->source_path);
        struct stat st = {0};
        if (stat(texture->source_path, &st) == 0 && st.st_size > 0) {
            key = reshade_hash_bytes(key, &st.st_size, sizeof st.st_size);
            key = reshade_hash_bytes(key, &st.st_mtime, sizeof st.st_mtime);
            key = reshade_hash_bytes(key, &st.st_ctime, sizeof st.st_ctime);
            key = reshade_hash_bytes(key, &st.st_ino, sizeof st.st_ino);
        } else {
            key = reshade_hash_string(key, "external-texture-missing");
        }
    }
    return key;
}

static bool same_text_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a; ++b;
    }
    return *a == *b;
}

static bool read_marker(const char *root, const char *name, char *out, size_t capacity) {
    if (!root || !name || !out || capacity < 2) return false;
    char path[1400];
    int n = snprintf(path, sizeof path, "%s/%s", root, name);
    if (n <= 0 || (size_t)n >= sizeof path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t got = fread(out, 1, capacity - 1, f);
    bool overflow = !feof(f);
    fclose(f);
    if (overflow) { out[0] = '\0'; return false; }
    out[got] = '\0';
    while (got && (out[got - 1] == '\n' || out[got - 1] == '\r' ||
                   out[got - 1] == ' ' || out[got - 1] == '\t'))
        out[--got] = '\0';
    return got != 0;
}

static bool safe_shader_relative(const char *source, char *out, size_t capacity,
                                 const char *extension) {
    if (!source || !*source || !out || capacity < 2 || !extension || !*extension)
        return false;
    size_t length = strlen(source);
    if (length > 480 || source[0] == '/' || source[0] == '\\') return false;
    size_t part_start = 0;
    for (size_t i = 0; i <= length; ++i) {
        unsigned char ch = (unsigned char)source[i];
        if (i < length && (ch < 0x20 || ch == 0x7f || ch == ':')) return false;
        if (i < length && ch != '/' && ch != '\\') continue;
        size_t part_length = i - part_start;
        if (!part_length || (part_length == 1 && source[part_start] == '.') ||
            (part_length == 2 && source[part_start] == '.' && source[part_start + 1] == '.'))
            return false;
        part_start = i + 1;
    }
    const char *leaf = strrchr(source, '/');
    const char *back = strrchr(source, '\\');
    if (!leaf || (back && back > leaf)) leaf = back;
    leaf = leaf ? leaf + 1 : source;
    size_t leaf_len = strlen(leaf), extension_len = strlen(extension);
    if (leaf_len < extension_len ||
        !same_text_ci(leaf + leaf_len - extension_len, extension))
        return false;
    if (length + 1 > capacity) return false;
    for (size_t i = 0; i < length; ++i) out[i] = source[i] == '\\' ? '/' : source[i];
    out[length] = '\0';
    return true;
}

static bool safe_fx_relative(const char *source, char *out, size_t capacity) {
    return safe_shader_relative(source, out, capacity, ".fx");
}

static bool safe_ini_relative(const char *source, char *out, size_t capacity) {
    return safe_shader_relative(source, out, capacity, ".ini");
}

static bool safe_asset_relative(const char *source, char *out, size_t capacity) {
    if (!source || !*source || !out || capacity < 2) return false;
    size_t length = strlen(source);
    if (length > 480 || source[0] == '/' || source[0] == '\\') return false;
    size_t part_start = 0;
    for (size_t i = 0; i <= length; ++i) {
        unsigned char ch = (unsigned char)source[i];
        if (i < length && (ch < 0x20 || ch == 0x7f || ch == ':')) return false;
        if (i < length && ch != '/' && ch != '\\') continue;
        size_t part_length = i - part_start;
        if (!part_length || (part_length == 1 && source[part_start] == '.') ||
            (part_length == 2 && source[part_start] == '.' && source[part_start + 1] == '.'))
            return false;
        part_start = i + 1;
    }
    if (length + 1 > capacity) return false;
    for (size_t i = 0; i < length; ++i) out[i] = source[i] == '\\' ? '/' : source[i];
    out[length] = '\0';
    return true;
}

#ifdef __ANDROID__
#define RESHADE_MAX_TEXTURE_ROOTS 160
#define RESHADE_MAX_PACKAGE_SCAN_ENTRIES 4096
#define RESHADE_MAX_PACKAGE_SCAN_DEPTH 12

static void add_texture_root(char roots[RESHADE_MAX_TEXTURE_ROOTS][1600],
                             size_t *count, const char *directory) {
    if (!roots || !count || !directory || !*directory ||
        *count >= RESHADE_MAX_TEXTURE_ROOTS) return;
    size_t length = strlen(directory);
    while (length > 1 && (directory[length - 1] == '/' || directory[length - 1] == '\\')) --length;
    if (!length || length >= sizeof roots[0]) return;
    char candidate[1600];
    memcpy(candidate, directory, length);
    candidate[length] = '\0';
    for (size_t i = 0; i < *count; ++i)
        if (same_text_ci(roots[i], candidate)) return;
    snprintf(roots[*count], sizeof roots[*count], "%s", candidate);
    ++*count;
}

static void add_texture_root_child(char roots[RESHADE_MAX_TEXTURE_ROOTS][1600],
                                   size_t *count, const char *directory,
                                   const char *child) {
    if (!directory || !*directory || !child || !*child ||
        *count >= RESHADE_MAX_TEXTURE_ROOTS) return;
    char path[1600];
    int n = snprintf(path, sizeof path, "%s/%s", directory, child);
    if (n > 0 && (size_t)n < sizeof path) add_texture_root(roots, count, path);
}

static bool derive_library_package_root(const char *effect_path, const char *shader_root,
                                        char *package_root, size_t capacity) {
    if (!effect_path || !shader_root || !package_root || !capacity) return false;
    package_root[0] = '\0';
    size_t root_length = strlen(shader_root);
    if (!root_length || strncmp(effect_path, shader_root, root_length) != 0 ||
        effect_path[root_length] != '/') return false;
    const char *relative = effect_path + root_length + 1;
    if (strlen(relative) < 9 ||
        tolower((unsigned char)relative[0]) != 'l' ||
        tolower((unsigned char)relative[1]) != 'i' ||
        tolower((unsigned char)relative[2]) != 'b' ||
        tolower((unsigned char)relative[3]) != 'r' ||
        tolower((unsigned char)relative[4]) != 'a' ||
        tolower((unsigned char)relative[5]) != 'r' ||
        tolower((unsigned char)relative[6]) != 'y' ||
        relative[7] != '/')
        return false;
    const char *name = relative + 8;
    const char *slash = strchr(name, '/');
    if (!slash || slash == name) return false;
    size_t name_length = (size_t)(slash - name);
    int n = snprintf(package_root, capacity, "%s/library/%.*s",
                     shader_root, (int)name_length, name);
    return n > 0 && (size_t)n < capacity;
}

/* Resolve each component case-insensitively without following symlinks. This handles
   Windows-authored TextureSearchPaths on Android's case-sensitive filesystem. */
static bool resolve_asset_case_insensitive(const char *root, const char *relative,
                                           char *resolved, size_t resolved_capacity) {
    if (!root || !*root || !relative || !*relative || !resolved || !resolved_capacity)
        return false;
    struct stat root_stat = {0};
    if (lstat(root, &root_stat) != 0 || !S_ISDIR(root_stat.st_mode) || S_ISLNK(root_stat.st_mode))
        return false;

    char current[1600];
    if (snprintf(current, sizeof current, "%s", root) <= 0) return false;
    size_t root_length = strlen(current);
    while (root_length > 1 && current[root_length - 1] == '/') current[--root_length] = '\0';

    const char *part = relative;
    while (*part) {
        const char *slash = strchr(part, '/');
        size_t part_length = slash ? (size_t)(slash - part) : strlen(part);
        if (!part_length || part_length >= 512) return false;

        DIR *directory = opendir(current);
        if (!directory) return false;
        char match[512] = {0};
        size_t matches = 0;
        struct dirent *entry;
        while ((entry = readdir(directory)) != NULL) {
            if (entry->d_name[0] == '.' && (!entry->d_name[1] ||
                (entry->d_name[1] == '.' && !entry->d_name[2]))) continue;
            if (strlen(entry->d_name) == part_length &&
                strncasecmp(entry->d_name, part, part_length) == 0) {
                if (++matches > 1) break;
                snprintf(match, sizeof match, "%s", entry->d_name);
            }
        }
        closedir(directory);
        if (matches != 1 || !match[0]) return false;

        size_t current_length = strlen(current);
        int n = snprintf(current + current_length, sizeof current - current_length,
                         "%s%s", current_length == 1 && current[0] == '/' ? "" : "/", match);
        if (n <= 0 || (size_t)n >= sizeof current - current_length) return false;

        struct stat item_stat = {0};
        if (lstat(current, &item_stat) != 0 || S_ISLNK(item_stat.st_mode)) return false;
        if (slash) {
            if (!S_ISDIR(item_stat.st_mode)) return false;
            part = slash + 1;
        } else {
            if (!S_ISREG(item_stat.st_mode) || item_stat.st_size <= 0 ||
                (uint64_t)item_stat.st_size > (64u << 20)) return false;
            if (strlen(current) + 1 > resolved_capacity) return false;
            snprintf(resolved, resolved_capacity, "%s", current);
            return true;
        }
    }
    return false;
}

typedef struct {
    const char *wanted;
    char *match;
    size_t match_capacity;
    size_t entries;
    size_t matches;
} TextureBasenameSearch;

static void find_texture_basename_recursive(const char *root, const char *directory,
                                            unsigned depth, TextureBasenameSearch *search) {
    (void)root; // All child paths are formed only beneath the already selected package root.
    if (!root || !directory || !search || depth > RESHADE_MAX_PACKAGE_SCAN_DEPTH ||
        search->entries >= RESHADE_MAX_PACKAGE_SCAN_ENTRIES || search->matches > 1)
        return;
    DIR *dir = opendir(directory);
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL &&
           search->entries < RESHADE_MAX_PACKAGE_SCAN_ENTRIES && search->matches <= 1) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") ||
            entry->d_name[0] == '.') continue;
        ++search->entries;
        char path[1600];
        int n = snprintf(path, sizeof path, "%s/%s", directory, entry->d_name);
        if (n <= 0 || (size_t)n >= sizeof path) continue;
        struct stat item_stat = {0};
        if (lstat(path, &item_stat) != 0 || S_ISLNK(item_stat.st_mode)) continue;
        if (S_ISDIR(item_stat.st_mode)) {
            find_texture_basename_recursive(root, path, depth + 1, search);
        } else if (S_ISREG(item_stat.st_mode) && item_stat.st_size > 0 &&
                   (uint64_t)item_stat.st_size <= (64u << 20) &&
                   same_text_ci(entry->d_name, search->wanted)) {
            ++search->matches;
            if (search->matches == 1 && strlen(path) + 1 <= search->match_capacity)
                snprintf(search->match, search->match_capacity, "%s", path);
        }
    }
    closedir(dir);
}

static bool find_unique_texture_basename(const char *package_root, const char *relative,
                                         char *resolved, size_t resolved_capacity) {
    if (!package_root || !*package_root || !relative || !*relative ||
        !resolved || !resolved_capacity) return false;
    resolved[0] = '\0';
    struct stat root_stat = {0};
    if (lstat(package_root, &root_stat) != 0 || !S_ISDIR(root_stat.st_mode) ||
        S_ISLNK(root_stat.st_mode)) return false;
    const char *leaf = strrchr(relative, '/');
    leaf = leaf ? leaf + 1 : relative;
    TextureBasenameSearch search = {leaf, resolved, resolved_capacity, 0, 0};
    find_texture_basename_recursive(package_root, package_root, 0, &search);
    return search.matches == 1 && resolved[0] != '\0';
}

#endif

static bool backbuffer_semantic(const MhguReshadeFxTextureInfo *texture) {
    if (!texture) return false;
    if (same_text_ci(texture->semantic, "COLOR") ||
        same_text_ci(texture->semantic, "BACKBUFFER"))
        return true;
    return !texture->semantic[0] &&
           (same_text_ci(texture->name, "BackBuffer") ||
            same_text_ci(texture->name, "BackBufferTex") ||
            same_text_ci(texture->unique_name, "BackBuffer") ||
            same_text_ci(texture->unique_name, "BackBufferTex"));
}

static bool depth_semantic(const MhguReshadeFxTextureInfo *texture) {
    if (!texture) return false;
    if (same_text_ci(texture->semantic, "DEPTH") ||
        same_text_ci(texture->semantic, "DEPTHBUFFER"))
        return true;
    return !texture->semantic[0] &&
           (same_text_ci(texture->name, "DepthBuffer") ||
            same_text_ci(texture->name, "DepthBufferTex") ||
            same_text_ci(texture->unique_name, "DepthBuffer") ||
            same_text_ci(texture->unique_name, "DepthBufferTex"));
}

static int find_texture_index(const char *name, size_t texture_base, size_t texture_count) {
    if (!name || texture_base > g_reshade.texture_count ||
        texture_count > g_reshade.texture_count - texture_base)
        return -1;
    /* ReShade pass/sampler references use unique_name; keep lookups effect-local
       because separate .fx files commonly reuse names such as BackBuffer and Color. */
    for (size_t i = texture_base; i < texture_base + texture_count; ++i)
        if (same_text_ci(g_reshade.textures[i].info.unique_name, name))
            return (int)i;
    for (size_t i = texture_base; i < texture_base + texture_count; ++i)
        if (same_text_ci(g_reshade.textures[i].info.name, name))
            return (int)i;
    return -1;
}

/* ReShadeFX texture_format values are DXGI_FORMAT values, not VkFormat values. */
static VkFormat reshade_vk_format(int32_t format) {
    switch (format) {
    case 61: return VK_FORMAT_R8_UNORM;
    case 54: return VK_FORMAT_R16_SFLOAT;
    case 56: return VK_FORMAT_R16_UNORM;
    case 41: return VK_FORMAT_R32_SFLOAT;
    case 42: return VK_FORMAT_R32_UINT;
    case 43: return VK_FORMAT_R32_SINT;
    case 49: return VK_FORMAT_R8G8_UNORM;
    case 34: return VK_FORMAT_R16G16_SFLOAT;
    case 35: return VK_FORMAT_R16G16_UNORM;
    case 16: return VK_FORMAT_R32G32_SFLOAT;
    case 28: return VK_FORMAT_R8G8B8A8_UNORM;
    case 10: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 11: return VK_FORMAT_R16G16B16A16_UNORM;
    case 2: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 3: return VK_FORMAT_R32G32B32A32_UINT;
    case 4: return VK_FORMAT_R32G32B32A32_SINT;
    case 24: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 26: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 0: return VK_FORMAT_R8G8B8A8_UNORM; /* unknown: ReShade's default */
    default: return VK_FORMAT_UNDEFINED;
    }
}

static uint32_t format_bytes(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R8_UNORM: return 1;
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16_SFLOAT: return 2;
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R32_SFLOAT:
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 4;
    case VK_FORMAT_R32G32_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
    case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_R32G32B32A32_SINT: return 16;
    default: return 0;
    }
}

/* Estimate the complete mip chain instead of charging every mipmapped image
   twice its base level. Keep a 12.5% reserve for implementation-specific tiling,
   allocation alignment and image metadata before applying the aggregate budget. */
static bool target_bytes_with_headroom(uint64_t raw_bytes, uint64_t *guarded_bytes) {
    if (!guarded_bytes) return false;
    const uint64_t reserve = raw_bytes / 8u + (raw_bytes % 8u != 0u);
    if (raw_bytes > UINT64_MAX - reserve) return false;
    *guarded_bytes = raw_bytes + reserve;
    return true;
}

static bool estimate_target_bytes(uint32_t width, uint32_t height, uint32_t levels,
                                  uint32_t bytes_per_pixel, uint64_t *guarded_bytes) {
    if (!width || !height || !levels || !bytes_per_pixel || !guarded_bytes)
        return false;

    uint64_t total_texels = 0;
    uint32_t mip_width = width;
    uint32_t mip_height = height;
    for (uint32_t level = 0; level < levels; ++level) {
        const uint64_t level_texels = (uint64_t)mip_width * mip_height;
        if (total_texels > UINT64_MAX - level_texels)
            return false;
        total_texels += level_texels;
        if (mip_width > 1) mip_width /= 2;
        if (mip_height > 1) mip_height /= 2;
    }

    if (total_texels > UINT64_MAX / bytes_per_pixel)
        return false;
    return target_bytes_with_headroom(total_texels * bytes_per_pixel, guarded_bytes);
}


/* Adaptive ReShade scale applies to screen-relative effect targets, large screen-like
   overlay images, FX buffer dimensions and both ping-pong backbuffers. The original
   game input remains full resolution; the presentation pass upscales the final result.
   Fixed LUT/noise textures are not scaled. */
static bool reshade_is_screen_relative_extent(uint32_t width, uint32_t height,
                                               uint32_t reference_width, uint32_t reference_height) {
    if (!width || !height || !reference_width || !reference_height)
        return false;
    if ((uint64_t)width * 8u < reference_width ||
        (uint64_t)height * 8u < reference_height)
        return false;
    const uint64_t lhs = (uint64_t)width * reference_height;
    const uint64_t rhs = (uint64_t)height * reference_width;
    const uint64_t larger = lhs > rhs ? lhs : rhs;
    const uint64_t difference = lhs > rhs ? lhs - rhs : rhs - lhs;
    return difference <= larger / 4u;
}

static uint32_t reshade_scale_dimension(uint32_t value, uint32_t scale_percent) {
    if (scale_percent >= 100u) return value;
    uint64_t scaled = ((uint64_t)value * scale_percent + 50u) / 100u;
    if (!scaled) scaled = 1;
    if (scaled > UINT32_MAX) scaled = UINT32_MAX;
    return (uint32_t)scaled;
}

static bool reshade_scaled_screen_extent(uint32_t width, uint32_t height,
                                          uint32_t reference_width, uint32_t reference_height,
                                          uint32_t scale_percent,
                                          uint32_t *scaled_width, uint32_t *scaled_height) {
    if (scaled_width) *scaled_width = width;
    if (scaled_height) *scaled_height = height;
    if (scale_percent >= 100u ||
        !reshade_is_screen_relative_extent(width, height, reference_width, reference_height))
        return false;
    if (scaled_width) *scaled_width = reshade_scale_dimension(width, scale_percent);
    if (scaled_height) *scaled_height = reshade_scale_dimension(height, scale_percent);
    return true;
}

/* Bilinear RGBA8 downsampling for large screen-like external overlays. */
static bool reshade_resize_rgba8(uint8_t **pixels, uint32_t source_width, uint32_t source_height,
                                 size_t source_stride, uint32_t target_width, uint32_t target_height,
                                 size_t *target_stride) {
    if (!pixels || !*pixels || !source_width || !source_height ||
        !target_width || !target_height || !target_stride ||
        target_width > source_width || target_height > source_height)
        return false;
    if (target_width == source_width && target_height == source_height) {
        *target_stride = source_stride;
        return true;
    }
    if (source_width > SIZE_MAX / 4u || source_stride < (size_t)source_width * 4u ||
        target_width > SIZE_MAX / 4u)
        return false;
    const size_t row_bytes = (size_t)target_width * 4u;
    if (target_height > SIZE_MAX / row_bytes) return false;
    uint8_t *resized = (uint8_t *)malloc(row_bytes * target_height);
    if (!resized) return false;

    const uint8_t *input = *pixels;
    for (uint32_t y = 0; y < target_height; ++y) {
        float sy = ((float)y + 0.5f) * (float)source_height / (float)target_height - 0.5f;
        if (sy < 0.0f) sy = 0.0f;
        uint32_t y0 = (uint32_t)floorf(sy);
        if (y0 >= source_height) y0 = source_height - 1u;
        uint32_t y1 = y0 + 1u < source_height ? y0 + 1u : y0;
        const float fy = sy - (float)y0;
        const uint8_t *row0 = input + (size_t)y0 * source_stride;
        const uint8_t *row1 = input + (size_t)y1 * source_stride;
        uint8_t *output = resized + (size_t)y * row_bytes;
        for (uint32_t x = 0; x < target_width; ++x) {
            float sx = ((float)x + 0.5f) * (float)source_width / (float)target_width - 0.5f;
            if (sx < 0.0f) sx = 0.0f;
            uint32_t x0 = (uint32_t)floorf(sx);
            if (x0 >= source_width) x0 = source_width - 1u;
            uint32_t x1 = x0 + 1u < source_width ? x0 + 1u : x0;
            const float fx = sx - (float)x0;
            const uint8_t *p00 = row0 + (size_t)x0 * 4u;
            const uint8_t *p10 = row0 + (size_t)x1 * 4u;
            const uint8_t *p01 = row1 + (size_t)x0 * 4u;
            const uint8_t *p11 = row1 + (size_t)x1 * 4u;
            uint8_t *dst = output + (size_t)x * 4u;
            for (unsigned channel = 0; channel < 4; ++channel) {
                const float top = (float)p00[channel] * (1.0f - fx) + (float)p10[channel] * fx;
                const float bottom = (float)p01[channel] * (1.0f - fx) + (float)p11[channel] * fx;
                float value = top * (1.0f - fy) + bottom * fy;
                if (value < 0.0f) value = 0.0f;
                if (value > 255.0f) value = 255.0f;
                dst[channel] = (uint8_t)(value + 0.5f);
            }
        }
    }
    free(*pixels);
    *pixels = resized;
    *target_stride = row_bytes;
    return true;
}

static bool reshade_pass_viewport_matches(uint32_t viewport_width, uint32_t viewport_height,
                                           const TexBackend *output, bool output_is_backbuffer) {
    if (!output || !output->image) return false;
    if (!viewport_width && !viewport_height) return true;
    if (!viewport_width) viewport_width = g_reshade.input_width;
    if (!viewport_height) viewport_height = g_reshade.input_height;
    if (viewport_width == output->width && viewport_height == output->height)
        return true;
    if (output_is_backbuffer && g_reshade.target_scale_percent >= 100u)
        return false;
    if (!reshade_is_screen_relative_extent(viewport_width, viewport_height,
                                            g_reshade.input_width, g_reshade.input_height))
        return false;
    return reshade_scale_dimension(viewport_width, g_reshade.target_scale_percent) == output->width &&
           reshade_scale_dimension(viewport_height, g_reshade.target_scale_percent) == output->height;
}

static bool reshade_memory_pressure_failure(const char *reason) {
    return reason &&
           (strstr(reason, "safety budget") != NULL ||
            strstr(reason, "ran out of memory") != NULL);
}

static uint32_t reshade_dxgi_format(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R32G32B32A32_SFLOAT: return 2;   /* DXGI_FORMAT_R32G32B32A32_FLOAT */
    case VK_FORMAT_R32G32B32A32_UINT: return 3;
    case VK_FORMAT_R32G32B32A32_SINT: return 4;
    case VK_FORMAT_R16G16B16A16_SFLOAT: return 10;
    case VK_FORMAT_R16G16B16A16_UNORM: return 11;
    case VK_FORMAT_R32G32_SFLOAT: return 16;
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return 24;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return 26;
    case VK_FORMAT_R8G8B8A8_UNORM: return 28;
    case VK_FORMAT_R8G8B8A8_SRGB: return 29;
    case VK_FORMAT_R16G16_SFLOAT: return 34;
    case VK_FORMAT_R16G16_UNORM: return 35;
    case VK_FORMAT_R32_SFLOAT: return 41;
    case VK_FORMAT_R32_UINT: return 42;
    case VK_FORMAT_R32_SINT: return 43;
    case VK_FORMAT_R8G8_UNORM: return 49;
    case VK_FORMAT_R16_SFLOAT: return 54;
    case VK_FORMAT_R16_UNORM: return 56;
    case VK_FORMAT_R8_UNORM: return 61;
    case VK_FORMAT_B8G8R8A8_UNORM: return 87;
    case VK_FORMAT_B8G8R8A8_SRGB: return 91;
    default: return 0;
    }
}

static uint32_t reshade_color_bit_depth(VkFormat format) {
    switch (format) {
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        return 10;
    case VK_FORMAT_R16_SFLOAT:
    case VK_FORMAT_R16_UNORM:
    case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UNORM:
        return 16;
    case VK_FORMAT_R8_UNORM:
    case VK_FORMAT_R8G8_UNORM:
    case VK_FORMAT_R8G8B8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_SRGB:
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_B8G8R8A8_SRGB:
        return 8;
    default:
        return 16; /* Higher-precision floating-point formats use ReShade's 16-bit tier. */
    }
}

static uint32_t reshade_color_space(VkColorSpaceKHR color_space) {
    switch (color_space) {
    case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: return 1;
    case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return 2;
    case VK_COLOR_SPACE_HDR10_ST2084_EXT: return 3;
    case VK_COLOR_SPACE_HDR10_HLG_EXT: return 4;
    default: return 0;
    }
}

static VkFormat view_format(VkFormat format, bool srgb, bool *ok) {
    *ok = true;
    if (format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB)
        return srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB)
        return srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM;
    if (srgb) *ok = false;
    return format;
}

static bool format_supports_target(VkFormat format, uint32_t levels,
                                   VkImageUsageFlags required) {
    if (vk_usage_supported(format, required) != required) return false;
    if ((required & VK_IMAGE_USAGE_STORAGE_BIT) &&
        !(vk_format_features(format) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
        return false;
    if (levels > 1) {
        VkFormatFeatureFlags features = vk_format_features(format);
        if (!(features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
            !(features & VK_FORMAT_FEATURE_BLIT_DST_BIT))
            return false;
    }
    return true;
}

static void release_target(TexBackend *backend, VmaAllocation memory) {
    if (!backend || !backend->image) return;
    vk_views_forget(backend);
    vk_defer_image(backend->image, memory);
    memset(backend, 0, sizeof *backend);
}

static void reshade_release_pass(ReshadePass *pass) {
    if (!pass) return;
    if (pass->pipeline) vkDestroyPipeline(g_vk.dev, pass->pipeline, NULL);
    if (pass->layout) vkDestroyPipelineLayout(g_vk.dev, pass->layout, NULL);
    for (int s = 0; s < 3; ++s)
        if (pass->set_layouts[s])
            vkDestroyDescriptorSetLayout(g_vk.dev, pass->set_layouts[s], NULL);
    if (pass->vertex) vkDestroyShaderModule(g_vk.dev, pass->vertex, NULL);
    if (pass->fragment) vkDestroyShaderModule(g_vk.dev, pass->fragment, NULL);
    if (pass->compute) vkDestroyShaderModule(g_vk.dev, pass->compute, NULL);
    for (size_t j = 0; j < pass->sampler_count; ++j) {
        if (pass->samplers[j].sampler)
            vkDestroySampler(g_vk.dev, pass->samplers[j].sampler, NULL);
        if (pass->samplers[j].nearest_sampler)
            vkDestroySampler(g_vk.dev, pass->samplers[j].nearest_sampler, NULL);
    }
    memset(pass, 0, sizeof *pass);
}

static void reshade_rollback_to(size_t pass_count, size_t texture_count,
                                size_t stencil_target_count, size_t uniform_size,
                                uint64_t estimated_target_bytes) {
    if (pass_count > g_reshade.pass_count) pass_count = g_reshade.pass_count;
    for (size_t i = pass_count; i < g_reshade.pass_count; ++i)
        reshade_release_pass(&g_reshade.passes[i]);
    g_reshade.pass_count = pass_count;

    if (texture_count > g_reshade.texture_count) texture_count = g_reshade.texture_count;
    for (size_t i = texture_count; i < g_reshade.texture_count; ++i) {
        ReshadeTexture *texture = &g_reshade.textures[i];
        if (texture->backend.image)
            release_target(&texture->backend, texture->memory);
        memset(texture, 0, sizeof *texture);
    }
    g_reshade.texture_count = texture_count;

    if (stencil_target_count > g_reshade.stencil_target_count)
        stencil_target_count = g_reshade.stencil_target_count;
    for (size_t i = stencil_target_count; i < g_reshade.stencil_target_count; ++i) {
        ReshadeStencilTarget *target = &g_reshade.stencil_targets[i];
        if (target->backend.image)
            release_target(&target->backend, target->memory);
        memset(target, 0, sizeof *target);
    }
    g_reshade.stencil_target_count = stencil_target_count;
    g_reshade.uniform_size = uniform_size <= g_reshade.uniform_size
        ? uniform_size : g_reshade.uniform_size;
    g_reshade.estimated_target_bytes = estimated_target_bytes;
    reshade_refresh_depth_requirement();
}

static void reshade_release(bool wait_for_gpu) {
    bool have_objects = g_reshade.pass_count || g_reshade.texture_count ||
                        g_reshade.backbuffers[0].allocated ||
                        g_reshade.backbuffers[1].allocated ||
                        g_reshade.stencil_target_count;
    if (wait_for_gpu && have_objects && g_vk.dev) {
        (void)vkDeviceWaitIdle(g_vk.dev);
        /* A preset/effect rebuild invalidates the pass layouts; discard cached sets
           only after every submission that could bind them has completed. */
        vk_reshade_descriptor_cache_clear();
    }

    for (size_t i = 0; i < g_reshade.pass_count; ++i) {
        ReshadePass *pass = &g_reshade.passes[i];
        if (pass->pipeline) vkDestroyPipeline(g_vk.dev, pass->pipeline, NULL);
        if (pass->layout) vkDestroyPipelineLayout(g_vk.dev, pass->layout, NULL);
        for (int s = 0; s < 3; ++s)
            if (pass->set_layouts[s])
                vkDestroyDescriptorSetLayout(g_vk.dev, pass->set_layouts[s], NULL);
        if (pass->vertex) vkDestroyShaderModule(g_vk.dev, pass->vertex, NULL);
        if (pass->fragment) vkDestroyShaderModule(g_vk.dev, pass->fragment, NULL);
        if (pass->compute) vkDestroyShaderModule(g_vk.dev, pass->compute, NULL);
        for (size_t j = 0; j < pass->sampler_count; ++j) {
            if (pass->samplers[j].sampler)
                vkDestroySampler(g_vk.dev, pass->samplers[j].sampler, NULL);
            if (pass->samplers[j].nearest_sampler)
                vkDestroySampler(g_vk.dev, pass->samplers[j].nearest_sampler, NULL);
        }
    }

    for (size_t i = 0; i < g_reshade.texture_count; ++i)
        if (g_reshade.textures[i].allocated)
            release_target(&g_reshade.textures[i].backend, g_reshade.textures[i].memory);
    for (int i = 0; i < 2; ++i)
        if (g_reshade.backbuffers[i].allocated)
            release_target(&g_reshade.backbuffers[i].backend, g_reshade.backbuffers[i].memory);
    for (size_t i = 0; i < g_reshade.stencil_target_count; ++i)
        release_target(&g_reshade.stencil_targets[i].backend,
                       g_reshade.stencil_targets[i].memory);
    free(g_reshade.uniform_data);
    memset(&g_reshade, 0, sizeof g_reshade);
    g_reshade_execution_logged_key = 0;
    g_reshade_logged_event_count = 0;
    g_reshade_logged_event_key = 0;
}

static bool reshade_texture_type_supported(int32_t type) {
    return type == 1 || type == 2; /* ReShadeFX texture_1d / texture_2d */
}

static VkImageViewType reshade_texture_view_type(int32_t type) {
    return type == 1 ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;
}

static uint32_t reshade_texture_spirv_dim(int32_t type) {
    return type == 1 ? 0u : 1u; /* SPIR-V Dim1D / Dim2D */
}

static bool create_target(TexBackend *backend, VmaAllocation *memory,
                          uint32_t width, uint32_t height, uint32_t levels,
                          int32_t texture_type, VkFormat format,
                          bool render_target, bool storage_access,
                          uint64_t *estimated_bytes,
                          char *reason, size_t reason_capacity) {
    const bool is_1d = texture_type == 1;
    const uint32_t image_height = is_1d ? 1u : height;
    const uint32_t max_width = is_1d ? g_vk.props.limits.maxImageDimension1D
                                    : g_vk.props.limits.maxImageDimension2D;
    if (!backend || !memory || !width || !image_height || !levels ||
        !reshade_texture_type_supported(texture_type) ||
        width > max_width ||
        (!is_1d && height > g_vk.props.limits.maxImageDimension2D) ||
        (is_1d && (height != 1u || render_target || levels != 1u)) || levels > 16) {
        snprintf(reason, reason_capacity,
                 "invalid or oversized ReShade %s target dimensions/state",
                 is_1d ? "1D storage" : "2D");
        return false;
    }
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (render_target) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (storage_access) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (!format_supports_target(format, levels, usage)) {
        snprintf(reason, reason_capacity,
                 "Vulkan format %d lacks the required %s%s texture features",
                 format, render_target ? "render-target/" : "",
                 storage_access ? "storage/sampling" : "sampling");
        return false;
    }
    uint32_t bpp = format_bytes(format);
    if (!bpp) {
        snprintf(reason, reason_capacity, "unsupported ReShade render-target format %d", format);
        return false;
    }
    uint64_t bytes = 0;
    if (!estimate_target_bytes(width, image_height, levels, bpp, &bytes)) {
        snprintf(reason, reason_capacity, "ReShade target mip-chain memory estimate overflowed");
        return false;
    }
    const uint64_t raw_bytes = (uint64_t)width * image_height * bpp;
    diag_log_detail("[shader][reshade][detail] target memory estimate extent=%ux%u levels=%u format=%d raw_base_level_bytes=%llu guarded_mip_chain_bytes=%llu reserve=12.5%%\n",
                    width, image_height, levels, format,
                    (unsigned long long)raw_bytes, (unsigned long long)bytes);
    if (bytes > RESHADE_MAX_TARGET_BYTES ||
        *estimated_bytes > RESHADE_MAX_TARGET_BYTES - bytes) {
        snprintf(reason, reason_capacity, "ReShade render targets exceed the %llu MB safety budget",
                 (unsigned long long)(RESHADE_MAX_TARGET_BYTES >> 20));
        return false;
    }

    VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
        .imageType = is_1d ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, image_height, 1},
        .mipLevels = levels,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkResult result = vk_create_image(&image_info, &image, &allocation);
    if (result != VK_SUCCESS) {
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
            snprintf(reason, reason_capacity,
                     "ReShade target allocation ran out of memory at %ux%u (VkResult %d)",
                     width, height, result);
        } else {
            snprintf(reason, reason_capacity, "could not allocate ReShade target %ux%u (%d)",
                     width, height, result);
        }
        return false;
    }

    memset(backend, 0, sizeof *backend);
    backend->image = image;
    backend->mem = allocation;
    backend->format = format;
    backend->base_type = reshade_texture_view_type(texture_type);
    backend->width = width;
    backend->height = image_height;
    backend->depth = 1;
    backend->layers = 1;
    backend->levels = levels;
    backend->samples = 1;
    backend->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    backend->gpu_owned = true;
    backend->uploaded = true;
    *memory = allocation;

    VkCommandBuffer cb = vk_cmd();
    vk_image_init_layout(cb, image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue zero = {{0.0f, 0.0f, 0.0f, 0.0f}};
    VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    vkCmdClearColorImage(cb, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    vk_full_barrier(cb);
    *estimated_bytes += bytes;
    return true;
}

/* Dedicated depth-stencil images for ReShade effects. These never alias the game's
   depth attachment: stencil writes remain local to the effect and can be shared by
   consecutive passes of the same technique. Targets are reused by extent. */
static bool get_stencil_target(uint32_t width, uint32_t height, int32_t *index_out,
                               char *reason, size_t reason_capacity) {
    if (index_out) *index_out = -1;
    if (!index_out || !width || !height ||
        width > g_vk.props.limits.maxImageDimension2D ||
        height > g_vk.props.limits.maxImageDimension2D) {
        snprintf(reason, reason_capacity, "invalid stencil attachment dimensions");
        return false;
    }
    for (size_t i = 0; i < g_reshade.stencil_target_count; ++i) {
        ReshadeStencilTarget *target = &g_reshade.stencil_targets[i];
        if (target->width == width && target->height == height) {
            *index_out = (int32_t)i;
            return true;
        }
    }
    if (g_reshade.stencil_target_count >= RESHADE_MAX_STENCIL_TARGETS) {
        snprintf(reason, reason_capacity, "ReShade exceeded the %u stencil-target safety limit",
                 RESHADE_MAX_STENCIL_TARGETS);
        return false;
    }

    static const VkFormat candidates[] = {
        VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_D32_SFLOAT_S8_UINT,
        VK_FORMAT_D16_UNORM_S8_UINT
    };
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormat format = VK_FORMAT_UNDEFINED;
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; ++i) {
        if (!(vk_format_features(candidates[i]) & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            continue;
        if (vk_usage_supported(candidates[i], usage) != usage) continue;
        format = candidates[i];
        break;
    }
    if (format == VK_FORMAT_UNDEFINED) {
        snprintf(reason, reason_capacity,
                 "Vulkan device exposes no compatible depth-stencil attachment format");
        return false;
    }

    const uint64_t bytes_per_pixel = format == VK_FORMAT_D32_SFLOAT_S8_UINT ? 8u : 4u;
    const uint64_t pixels = (uint64_t)width * height;
    if (pixels > UINT64_MAX / bytes_per_pixel) {
        snprintf(reason, reason_capacity, "stencil attachment allocation size overflows");
        return false;
    }
    const uint64_t raw_bytes = pixels * bytes_per_pixel;
    uint64_t bytes = 0;
    if (!target_bytes_with_headroom(raw_bytes, &bytes)) {
        snprintf(reason, reason_capacity, "ReShade stencil memory estimate overflowed");
        return false;
    }
    diag_log_detail("[shader][reshade][detail] stencil memory estimate extent=%ux%u format=%d raw_bytes=%llu guarded_bytes=%llu reserve=12.5%%\n",
                    width, height, format,
                    (unsigned long long)raw_bytes, (unsigned long long)bytes);
    if (bytes > RESHADE_MAX_TARGET_BYTES ||
        g_reshade.estimated_target_bytes > RESHADE_MAX_TARGET_BYTES - bytes) {
        snprintf(reason, reason_capacity,
                 "ReShade color plus stencil targets exceed the %llu MB safety budget",
                 (unsigned long long)(RESHADE_MAX_TARGET_BYTES >> 20));
        return false;
    }

    VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VkResult result = vk_create_image(&image_info, &image, &allocation);
    if (result != VK_SUCCESS) {
        snprintf(reason, reason_capacity,
                 "could not allocate ReShade stencil target %ux%u format=%d (%d)",
                 width, height, format, result);
        return false;
    }

    const size_t index = g_reshade.stencil_target_count;
    ReshadeStencilTarget *target = &g_reshade.stencil_targets[index];
    memset(target, 0, sizeof *target);
    target->backend.image = image;
    target->backend.mem = allocation;
    target->backend.format = format;
    target->backend.base_type = VK_IMAGE_VIEW_TYPE_2D;
    target->backend.width = width;
    target->backend.height = height;
    target->backend.depth = 1;
    target->backend.layers = 1;
    target->backend.levels = 1;
    target->backend.samples = 1;
    target->backend.aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    target->backend.gpu_owned = true;
    target->backend.uploaded = true;
    target->memory = allocation;
    target->width = width;
    target->height = height;
    target->format = format;

    VkCommandBuffer cb = vk_cmd();
    vk_image_init_layout(cb, image, target->backend.aspect);
    VkClearDepthStencilValue clear = {1.0f, 0};
    VkImageSubresourceRange range = {target->backend.aspect, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cb, image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    vk_full_barrier(cb);

    g_reshade.stencil_target_count++;
    g_reshade.estimated_target_bytes += bytes;
    *index_out = (int32_t)index;
    diag_log_detail("[shader][reshade][detail] allocated stencil attachment index=%zu size=%ux%u format=%d bytes=%llu total_target_bytes=%llu\n",
                    index, width, height, format, (unsigned long long)bytes,
                    (unsigned long long)g_reshade.estimated_target_bytes);
    return true;
}

static VkCompareOp reshade_stencil_compare(uint32_t value) {
    static const VkCompareOp map[] = {
        VK_COMPARE_OP_NEVER, VK_COMPARE_OP_LESS, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL,
        VK_COMPARE_OP_GREATER, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL, VK_COMPARE_OP_ALWAYS
    };
    return value < sizeof map / sizeof map[0] ? map[value] : VK_COMPARE_OP_ALWAYS;
}

static VkStencilOp reshade_stencil_operation(uint32_t value) {
    static const VkStencilOp map[] = {
        VK_STENCIL_OP_ZERO, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE,
        VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP,
        VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP
    };
    return value < sizeof map / sizeof map[0] ? map[value] : VK_STENCIL_OP_KEEP;
}

#ifdef __ANDROID__
static uint32_t dds_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t dds_channel(uint32_t value, uint32_t mask, uint8_t fallback) {
    if (!mask) return fallback;
    unsigned shift = 0;
    while (shift < 32 && ((mask >> shift) & 1u) == 0) ++shift;
    uint32_t channel_mask = mask >> shift;
    uint32_t channel = (value & mask) >> shift;
    if (!channel_mask) return fallback;
    return (uint8_t)(((uint64_t)channel * 255u + channel_mask / 2u) / channel_mask);
}

static bool read_exact_fd(int fd, void *buffer, size_t bytes) {
    uint8_t *out = (uint8_t *)buffer;
    size_t done = 0;
    while (done < bytes) {
        ssize_t n = read(fd, out + done, bytes - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        done += (size_t)n;
    }
    return true;
}

/* The supplied Stormshade SMAA assets use ordinary DDS RGB24 and L8 data.
   Decode only the base image to RGBA8; ReShade samples these LUTs without mip chains. */
static bool decode_dds_texture_rgba(const char *path, uint32_t max_dimension,
                                    uint8_t **pixels_out, uint32_t *width_out,
                                    uint32_t *height_out, size_t *stride_out,
                                    char *reason, size_t reason_capacity) {
    if (pixels_out) *pixels_out = NULL;
    if (width_out) *width_out = 0;
    if (height_out) *height_out = 0;
    if (stride_out) *stride_out = 0;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(reason, reason_capacity, "could not open DDS texture '%s'", path);
        return false;
    }
    struct stat st = {0};
    uint8_t header[128];
    bool ok = false;
    uint8_t *row = NULL, *pixels = NULL;
    if (fstat(fd, &st) != 0 || st.st_size < (off_t)sizeof header ||
        (uint64_t)st.st_size > (64u << 20)) {
        snprintf(reason, reason_capacity, "DDS file is truncated or exceeds the 64 MB safety limit");
        goto done;
    }
    if (!read_exact_fd(fd, header, sizeof header)) {
        snprintf(reason, reason_capacity, "could not read the DDS header");
        goto done;
    }
    if (memcmp(header, "DDS ", 4) != 0 || dds_u32(header + 4) != 124 ||
        dds_u32(header + 76) != 32) {
        snprintf(reason, reason_capacity, "DDS header or pixel-format header is invalid");
        goto done;
    }

    uint32_t flags = dds_u32(header + 8);
    uint32_t height = dds_u32(header + 12);
    uint32_t width = dds_u32(header + 16);
    uint32_t pitch_or_linear = dds_u32(header + 20);
    uint32_t pixel_flags = dds_u32(header + 80);
    uint32_t fourcc = dds_u32(header + 84);
    uint32_t bits = dds_u32(header + 88);
    uint32_t red_mask = dds_u32(header + 92);
    uint32_t green_mask = dds_u32(header + 96);
    uint32_t blue_mask = dds_u32(header + 100);
    uint32_t alpha_mask = dds_u32(header + 104);
    const bool rgb = (pixel_flags & 0x40u) != 0;
    const bool luminance = (pixel_flags & 0x20000u) != 0;
    if (!width || !height || width > max_dimension || height > max_dimension ||
        (uint64_t)width * height > (16ull << 20)) {
        snprintf(reason, reason_capacity, "DDS dimensions are invalid or exceed the 16-megapixel safety limit");
        goto done;
    }
    if ((pixel_flags & 0x4u) || fourcc != 0) {
        snprintf(reason, reason_capacity, "compressed/DX10 DDS formats are not supported by the Android LUT decoder");
        goto done;
    }
    if ((!rgb && !luminance) || (bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
        (bits & 7u) != 0 || !red_mask || (rgb && (!green_mask || !blue_mask))) {
        snprintf(reason, reason_capacity, "DDS pixel format is unsupported (flags=%#x, bits=%u)", pixel_flags, bits);
        goto done;
    }

    const size_t source_bpp = bits / 8u;
    if ((size_t)width > SIZE_MAX / source_bpp || (size_t)width > SIZE_MAX / 4u) {
        snprintf(reason, reason_capacity, "DDS row size overflows the address space");
        goto done;
    }
    const size_t minimum_pitch = (size_t)width * source_bpp;
    size_t source_pitch = (flags & 0x8u) ? (size_t)pitch_or_linear : minimum_pitch;
    if (source_pitch < minimum_pitch || source_pitch > (64u << 20) ||
        (uint64_t)sizeof header + (uint64_t)source_pitch * height > (uint64_t)st.st_size) {
        snprintf(reason, reason_capacity, "DDS row pitch or pixel payload is invalid");
        goto done;
    }
    const size_t output_stride = (size_t)width * 4u;
    if ((size_t)height > SIZE_MAX / output_stride ||
        output_stride * (size_t)height > (64u << 20)) {
        snprintf(reason, reason_capacity, "decoded DDS exceeds the 64 MB RGBA upload limit");
        goto done;
    }
    row = (uint8_t *)malloc(source_pitch);
    pixels = (uint8_t *)malloc(output_stride * (size_t)height);
    if (!row || !pixels) {
        snprintf(reason, reason_capacity, "could not allocate DDS decode buffers");
        goto done;
    }

    for (uint32_t y = 0; y < height; ++y) {
        if (!read_exact_fd(fd, row, source_pitch)) {
            snprintf(reason, reason_capacity, "DDS pixel data ended before row %u", y);
            goto done;
        }
        uint8_t *dst = pixels + (size_t)y * output_stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *src = row + (size_t)x * source_bpp;
            uint32_t value = src[0];
            if (source_bpp > 1) value |= (uint32_t)src[1] << 8;
            if (source_bpp > 2) value |= (uint32_t)src[2] << 16;
            if (source_bpp > 3) value |= (uint32_t)src[3] << 24;
            uint8_t r, g, b;
            if (luminance) {
                r = dds_channel(value, red_mask, 0);
                g = b = r;
            } else {
                r = dds_channel(value, red_mask, 0);
                g = dds_channel(value, green_mask, 0);
                b = dds_channel(value, blue_mask, 0);
            }
            dst[x * 4u + 0u] = r;
            dst[x * 4u + 1u] = g;
            dst[x * 4u + 2u] = b;
            dst[x * 4u + 3u] = dds_channel(value, alpha_mask, 255);
        }
    }

    *pixels_out = pixels;
    *width_out = width;
    *height_out = height;
    *stride_out = output_stride;
    pixels = NULL;
    ok = true;
done:
    free(row);
    free(pixels);
    close(fd);
    return ok;
}
#endif

#ifdef __ANDROID__
typedef int (*MhguImageDecoderCreateFromFd)(int, AImageDecoder **);
typedef void (*MhguImageDecoderDelete)(AImageDecoder *);
typedef const AImageDecoderHeaderInfo *(*MhguImageDecoderGetHeader)(const AImageDecoder *);
typedef int32_t (*MhguImageDecoderGetDimension)(const AImageDecoderHeaderInfo *);
typedef int (*MhguImageDecoderSetFormat)(AImageDecoder *, int32_t);
typedef int (*MhguImageDecoderSetUnpremultiplied)(AImageDecoder *, bool);
typedef size_t (*MhguImageDecoderGetStride)(AImageDecoder *);
typedef int (*MhguImageDecoderDecode)(AImageDecoder *, void *, size_t, size_t);

static bool decode_android_texture_rgba(const char *path, uint32_t max_dimension,
                                        uint8_t **pixels_out, uint32_t *width_out,
                                        uint32_t *height_out, size_t *stride_out,
                                        char *reason, size_t reason_capacity) {
    const char *extension = path ? strrchr(path, '.') : NULL;
    if (extension && same_text_ci(extension, ".dds"))
        return decode_dds_texture_rgba(path, max_dimension, pixels_out, width_out,
                                       height_out, stride_out, reason, reason_capacity);
    if (pixels_out) *pixels_out = NULL;
    if (width_out) *width_out = 0;
    if (height_out) *height_out = 0;
    if (stride_out) *stride_out = 0;

    void *library = dlopen("libjnigraphics.so", RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        snprintf(reason, reason_capacity, "Android ImageDecoder is unavailable on this OS version");
        return false;
    }

    MhguImageDecoderCreateFromFd create_from_fd =
        (MhguImageDecoderCreateFromFd)dlsym(library, "AImageDecoder_createFromFd");
    MhguImageDecoderDelete destroy =
        (MhguImageDecoderDelete)dlsym(library, "AImageDecoder_delete");
    MhguImageDecoderGetHeader get_header =
        (MhguImageDecoderGetHeader)dlsym(library, "AImageDecoder_getHeaderInfo");
    MhguImageDecoderGetDimension get_width =
        (MhguImageDecoderGetDimension)dlsym(library, "AImageDecoderHeaderInfo_getWidth");
    MhguImageDecoderGetDimension get_height =
        (MhguImageDecoderGetDimension)dlsym(library, "AImageDecoderHeaderInfo_getHeight");
    MhguImageDecoderSetFormat set_format =
        (MhguImageDecoderSetFormat)dlsym(library, "AImageDecoder_setAndroidBitmapFormat");
    MhguImageDecoderSetUnpremultiplied set_unpremultiplied =
        (MhguImageDecoderSetUnpremultiplied)dlsym(library, "AImageDecoder_setUnpremultipliedRequired");
    MhguImageDecoderGetStride get_stride =
        (MhguImageDecoderGetStride)dlsym(library, "AImageDecoder_getMinimumStride");
    MhguImageDecoderDecode decode =
        (MhguImageDecoderDecode)dlsym(library, "AImageDecoder_decodeImage");

    if (!create_from_fd || !destroy || !get_header || !get_width || !get_height ||
        !set_format || !set_unpremultiplied || !get_stride || !decode) {
        dlclose(library);
        snprintf(reason, reason_capacity, "Android ImageDecoder symbols are unavailable (API 30 or newer required)");
        return false;
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        dlclose(library);
        snprintf(reason, reason_capacity, "could not open external texture source '%s'", path);
        return false;
    }

    AImageDecoder *decoder = NULL;
    int result = create_from_fd(fd, &decoder);
    if (result != 0 || !decoder) {
        if (decoder) destroy(decoder);
        close(fd);
        dlclose(library);
        snprintf(reason, reason_capacity, "Android ImageDecoder rejected '%s' (error %d)", path, result);
        return false;
    }

    bool ok = false;
    uint8_t *pixels = NULL;
    const AImageDecoderHeaderInfo *header = get_header(decoder);
    int32_t width = header ? get_width(header) : 0;
    int32_t height = header ? get_height(header) : 0;
    if (width <= 0 || height <= 0 || (uint32_t)width > max_dimension ||
        (uint32_t)height > max_dimension ||
        (uint64_t)width * (uint64_t)height > (16ull << 20)) {
        snprintf(reason, reason_capacity, "external texture dimensions are invalid or exceed the 16-megapixel safety limit");
        goto done;
    }
    result = set_format(decoder, ANDROID_BITMAP_FORMAT_RGBA_8888);
    if (result != 0) {
        snprintf(reason, reason_capacity, "Android ImageDecoder cannot output RGBA8888 (error %d)", result);
        goto done;
    }
    result = set_unpremultiplied(decoder, true);
    if (result != 0) {
        snprintf(reason, reason_capacity, "Android ImageDecoder cannot preserve straight alpha (error %d)", result);
        goto done;
    }

    size_t stride = get_stride(decoder);
    if (stride < (size_t)width * 4 || (stride & 3u) != 0 ||
        (size_t)height > SIZE_MAX / stride) {
        snprintf(reason, reason_capacity, "Android ImageDecoder returned an invalid RGBA stride");
        goto done;
    }
    size_t bytes = stride * (size_t)height;
    if (bytes > (64u << 20)) {
        snprintf(reason, reason_capacity, "decoded external texture exceeds the 64 MB upload limit");
        goto done;
    }
    pixels = (uint8_t *)malloc(bytes);
    if (!pixels) {
        snprintf(reason, reason_capacity, "could not allocate external texture decode buffer");
        goto done;
    }
    result = decode(decoder, pixels, stride, bytes);
    if (result != 0) {
        snprintf(reason, reason_capacity, "Android ImageDecoder failed to decode '%s' (error %d)", path, result);
        goto done;
    }

    *pixels_out = pixels;
    *width_out = (uint32_t)width;
    *height_out = (uint32_t)height;
    *stride_out = stride;
    pixels = NULL;
    ok = true;

done:
    free(pixels);
    destroy(decoder);
    close(fd);
    dlclose(library);
    return ok;
}
#endif

static bool resolve_external_texture_path(const char *source, const char *effect_path,
                                           const char *shader_root,
                                           const char *const *texture_search_paths,
                                           size_t texture_search_count,
                                           char *resolved, size_t resolved_capacity,
                                           char *reason, size_t reason_capacity) {
    char relative[512] = {0};
    diag_log_detail("[shader][reshade][detail] texture resolve begin source=%s effect=%s shader_root=%s texture_search_paths=%zu\n",
                    source ? source : "<null>", effect_path ? effect_path : "<null>",
                    shader_root ? shader_root : "<null>", texture_search_count);
    if (texture_search_count && !texture_search_paths) {
        snprintf(reason, reason_capacity, "TextureSearchPaths metadata is unavailable");
        return false;
    }
    if (!safe_asset_relative(source, relative, sizeof relative)) {
        snprintf(reason, reason_capacity, "external texture source path is unsafe or invalid: '%s'",
                 source ? source : "");
        return false;
    }

#ifdef __ANDROID__
    char effect_directory[1600] = {0};
    if (effect_path && *effect_path) {
        snprintf(effect_directory, sizeof effect_directory, "%s", effect_path);
        char *slash = strrchr(effect_directory, '/');
        char *backslash = strrchr(effect_directory, '\\');
        if (!slash || (backslash && backslash > slash)) slash = backslash;
        if (slash) {
            if (slash == effect_directory) slash[1] = '\0';
            else *slash = '\0';
        } else {
            effect_directory[0] = '\0';
        }
    }

    char package_root[1600] = {0};
    const bool has_package_root = derive_library_package_root(
        effect_path, shader_root, package_root, sizeof package_root);
    char roots[RESHADE_MAX_TEXTURE_ROOTS][1600] = {{0}};
    size_t root_count = 0;
    add_texture_root(roots, &root_count, effect_directory);

    /* ReShade/GShade commonly place Shaders (or Shader Library) beside Textures.
       Walk only the selected package's ancestors, never another installed package. */
    if (has_package_root) {
        char ancestor[1600];
        snprintf(ancestor, sizeof ancestor, "%s", effect_directory);
        for (unsigned depth = 0; depth <= RESHADE_MAX_PACKAGE_SCAN_DEPTH; ++depth) {
            add_texture_root(roots, &root_count, ancestor);
            add_texture_root_child(roots, &root_count, ancestor, "Textures");
            add_texture_root_child(roots, &root_count, ancestor, "textures");
            if (same_text_ci(ancestor, package_root)) break;
            char *separator = strrchr(ancestor, '/');
            if (!separator || separator < ancestor + strlen(package_root)) break;
            if (separator == ancestor) separator[1] = '\0';
            else *separator = '\0';
            if (strlen(ancestor) < strlen(package_root)) break;
        }
        add_texture_root(roots, &root_count, package_root);
        add_texture_root_child(roots, &root_count, package_root, "Textures");
        add_texture_root_child(roots, &root_count, package_root, "textures");
    }

    for (size_t i = 0; i < texture_search_count; ++i) {
        add_texture_root(roots, &root_count, texture_search_paths[i]);
        add_texture_root_child(roots, &root_count, texture_search_paths[i], "Textures");
        add_texture_root_child(roots, &root_count, texture_search_paths[i], "textures");
    }
    add_texture_root(roots, &root_count, shader_root);
    add_texture_root_child(roots, &root_count, shader_root, "Textures");
    add_texture_root_child(roots, &root_count, shader_root, "textures");

    for (size_t i = 0; i < root_count; ++i) {
        if (resolve_asset_case_insensitive(roots[i], relative, resolved, resolved_capacity)) {
            diag_log_detail("[shader][reshade][detail] texture resolve success source=%s resolved=%s matched_root=%s package_root=%s candidates=%zu\n",
                            relative, resolved, roots[i], has_package_root ? package_root : "<none>", root_count);
            return true;
        }
    }
    if (has_package_root &&
        find_unique_texture_basename(package_root, relative, resolved, resolved_capacity)) {
        diag_log_detail("[shader][reshade][detail] texture resolve success source=%s resolved=%s method=unique-package-basename package_root=%s\n",
                        relative, resolved, package_root);
        return true;
    }
#else
    char effect_directory[1600] = {0};
    if (effect_path && *effect_path) {
        snprintf(effect_directory, sizeof effect_directory, "%s", effect_path);
        char *slash = strrchr(effect_directory, '/');
        char *backslash = strrchr(effect_directory, '\\');
        if (!slash || (backslash && backslash > slash)) slash = backslash;
        if (slash) {
            if (slash == effect_directory) slash[1] = '\0';
            else *slash = '\0';
        }
    }
    for (size_t i = 0; i < texture_search_count + 2; ++i) {
        const char *directory = i == 0 ? effect_directory
            : i <= texture_search_count ? texture_search_paths[i - 1] : shader_root;
        if (!directory || !*directory) continue;
        int n = snprintf(resolved, resolved_capacity, "%s/%s", directory, relative);
        if (n <= 0 || (size_t)n >= resolved_capacity) continue;
        struct stat st = {0};
        if (stat(resolved, &st) == 0 && st.st_size > 0 &&
            (uint64_t)st.st_size <= (64u << 20)) return true;
    }
#endif

    snprintf(reason, reason_capacity,
             "external texture '%s' was not found in the effect folder, package Textures folders, or TextureSearchPaths",
             relative);
#ifdef __ANDROID__
    diag_log_detail("[shader][reshade][detail] texture resolve failed source=%s effect=%s package_root=%s candidates=%zu reason=%s\n",
                    relative, effect_path ? effect_path : "", has_package_root ? package_root : "<none>",
                    root_count, reason);
#else
    /* Desktop path does not build Android's package-root search list. */
    diag_log_detail("[shader][reshade][detail] texture resolve failed source=%s effect=%s reason=%s\n",
                    relative, effect_path ? effect_path : "", reason);
#endif
    return false;
}

static VkSamplerAddressMode address_mode(int32_t mode, bool *ok) {
    switch (mode) {
    case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    default: *ok = false; return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

static VkSampler create_reshade_sampler(const MhguReshadeFxSamplerInfo *info, uint32_t levels,
                                        bool force_nearest, bool *anisotropy_active) {
    if (anisotropy_active) *anisotropy_active = false;
    if (!info) return VK_NULL_HANDLE;
    bool ok = true;
    VkSamplerAddressMode u = address_mode(info->address_u, &ok);
    VkSamplerAddressMode v = address_mode(info->address_v, &ok);
    VkSamplerAddressMode w = address_mode(info->address_w, &ok);
    if (!ok) return VK_NULL_HANDLE;
    uint32_t filter = (uint32_t)info->filter;
    /* ReShadeFX filter_mode is a bit field: mip=0x01, mag=0x04,
       min=0x10, and anisotropic=0x40. Reject undefined bits instead of
       silently creating a sampler with different semantics. */
    if (filter & ~0x55u) return VK_NULL_HANDLE;
    const bool anisotropy_requested = (filter & 0x40u) != 0 && !force_nearest;
    if (force_nearest) filter &= ~0x15u; /* min, mag and mip filtering -> point */
    const float device_anisotropy = g_vk.props.limits.maxSamplerAnisotropy;
    const bool use_anisotropy = anisotropy_requested &&
                                isfinite(device_anisotropy) && device_anisotropy > 1.0f;
    float max_lod = levels ? (float)(levels - 1) : 0.0f;
    if (isfinite(info->max_lod) && info->max_lod >= 0.0f && info->max_lod < max_lod)
        max_lod = info->max_lod;
    float min_lod = isfinite(info->min_lod) && info->min_lod > 0.0f ? info->min_lod : 0.0f;
    if (min_lod > max_lod) min_lod = max_lod;
    VkSamplerCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = (filter & 0x04u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = (filter & 0x10u) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = (filter & 0x01u) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = u, .addressModeV = v, .addressModeW = w,
        .mipLodBias = info->lod_bias,
        .anisotropyEnable = use_anisotropy ? VK_TRUE : VK_FALSE,
        .maxAnisotropy = use_anisotropy ? fminf(device_anisotropy, 16.0f) : 1.0f,
        .compareEnable = VK_FALSE,
        .minLod = min_lod,
        .maxLod = max_lod,
        .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
        .unnormalizedCoordinates = VK_FALSE
    };
    VkSampler sampler = VK_NULL_HANDLE;
    if (vkCreateSampler(g_vk.dev, &ci, NULL, &sampler) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (anisotropy_active) *anisotropy_active = use_anisotropy;
    return sampler;
}

static VkBlendFactor reshade_blend_factor(uint32_t value) {
    static const VkBlendFactor map[] = {
        VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA
    };
    return value < sizeof map / sizeof map[0] ? map[value] : VK_BLEND_FACTOR_ONE;
}

static VkBlendOp reshade_blend_operation(uint32_t value) {
    static const VkBlendOp map[] = {
        VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT,
        VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX
    };
    return value < sizeof map / sizeof map[0] ? map[value] : VK_BLEND_OP_ADD;
}

static bool add_reflected_bindings(VkBindingInfo *all, int *all_count,
                                   const uint32_t *spv, size_t words) {
    VkBindingInfo current[RESHADE_MAX_BINDINGS];
    int count = vk_reflect(spv, words, current, RESHADE_MAX_BINDINGS);
    if (count < 0 || count > RESHADE_MAX_BINDINGS) return false;
    for (int i = 0; i < count; ++i) {
        const VkBindingInfo item = current[i];
        if (item.set > 2) return false;
        if (item.set == 0 && (item.type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || item.binding != 0))
            return false;
        if (item.set == 1 && item.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
            return false;
        if (item.set == 2 && item.type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
            return false;
        bool found = false;
        for (int j = 0; j < *all_count; ++j) {
            if (all[j].set != item.set || all[j].binding != item.binding) continue;
            if (all[j].type != item.type) return false;
            found = true;
            break;
        }
        if (!found) {
            if (*all_count >= RESHADE_MAX_BINDINGS) return false;
            all[(*all_count)++] = item;
        }
    }
    return true;
}

static bool has_binding(const VkBindingInfo *bindings, int count, uint32_t set, uint32_t binding) {
    for (int i = 0; i < count; ++i)
        if (bindings[i].set == set && bindings[i].binding == binding) return true;
    return false;
}

static bool compile_entry_point(const MhguReshadeFx *effect, const char *name,
                                VkShaderModule *module, uint32_t **words_out,
                                size_t *word_count_out, char *error, size_t error_capacity) {
    size_t required = 0;
    int result = mhgu_reshade_fx_get_spirv(effect, name, NULL, 0, &required, error, error_capacity);
    if (result != 0 || !required || required > RESHADE_MAX_SPIRV_BYTES / sizeof(uint32_t))
        return false;
    uint32_t *words = malloc(required * sizeof(uint32_t));
    if (!words) return false;
    result = mhgu_reshade_fx_get_spirv(effect, name, words, required, &required, error, error_capacity);
    if (result != 0) { free(words); return false; }
    VkShaderModule shader = vk_module(words, required);
    if (!shader) { free(words); return false; }
    *module = shader;
    *words_out = words;
    *word_count_out = required;
    return true;
}

static bool create_set_layout(const VkBindingInfo *bindings, int binding_count,
                              uint32_t set, VkShaderStageFlags stages,
                              VkDescriptorSetLayout *layout) {
    VkDescriptorSetLayoutBinding layout_bindings[RESHADE_MAX_BINDINGS];
    uint32_t count = 0;
    for (int i = 0; i < binding_count; ++i) {
        if (bindings[i].set != set) continue;
        if (count >= RESHADE_MAX_BINDINGS) return false;
        layout_bindings[count++] = (VkDescriptorSetLayoutBinding){
            .binding = bindings[i].binding,
            .descriptorType = bindings[i].type,
            .descriptorCount = 1,
            .stageFlags = stages
        };
    }
    VkDescriptorSetLayoutCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = count,
        .pBindings = layout_bindings
    };
    return vkCreateDescriptorSetLayout(g_vk.dev, &info, NULL, layout) == VK_SUCCESS;
}

static bool load_external_texture(ReshadeTexture *texture,
                                   const char *effect_path, const char *shader_root,
                                   const char *const *texture_search_paths,
                                   size_t texture_search_count,
                                   uint64_t *estimated_bytes,
                                   char *reason, size_t reason_capacity) {
    const uint64_t upload_started_ns = plat_now_ns();
    if (!texture || !texture->info.source[0]) {
        snprintf(reason, reason_capacity, "external texture '%s' has no Source annotation",
                 texture ? texture->info.name : "<unknown>");
        return false;
    }
    char source_path[1600] = {0};
    if (!resolve_external_texture_path(texture->info.source, effect_path, shader_root,
                                       texture_search_paths, texture_search_count,
                                       source_path, sizeof source_path, reason, reason_capacity))
        return false;

#ifdef __ANDROID__
    uint8_t *pixels = NULL;
    uint32_t width = 0, height = 0;
    size_t stride = 0;
    if (!decode_android_texture_rgba(source_path, g_vk.props.limits.maxImageDimension2D,
                                     &pixels, &width, &height, &stride,
                                     reason, reason_capacity)) {
        diag_log_detail("[shader][reshade][detail] texture decode failed source=%s resolved=%s reason=%s\n",
                        texture->info.source, source_path, reason);
        return false;
    }
    diag_log_detail("[shader][reshade][detail] texture decode complete source=%s resolved=%s extent=%ux%u stride=%zu elapsed_ms=%.2f\n",
                    texture->info.source, source_path, width, height, stride,
                    (plat_now_ns() - upload_started_ns) / 1e6);

    const uint32_t decoded_width = width, decoded_height = height;
    uint32_t scaled_width = width, scaled_height = height;
    if (reshade_scaled_screen_extent(width, height, g_reshade.input_width, g_reshade.input_height,
                                     g_reshade.target_scale_percent, &scaled_width, &scaled_height)) {
        size_t scaled_stride = 0;
        if (!reshade_resize_rgba8(&pixels, width, height, stride,
                                  scaled_width, scaled_height, &scaled_stride)) {
            free(pixels);
            snprintf(reason, reason_capacity,
                     "ReShade external texture downscale ran out of memory or failed (%ux%u -> %ux%u)",
                     width, height, scaled_width, scaled_height);
            return false;
        }
        width = scaled_width;
        height = scaled_height;
        stride = scaled_stride;
        diag_log_detail("[shader][reshade] scaled external overlay %s: %ux%u -> %ux%u at %u%%\n",
            texture->info.source, decoded_width, decoded_height, width, height,
            g_reshade.target_scale_percent);
    }

    if (!create_target(&texture->backend, &texture->memory, width, height, 1, 2,
                       VK_FORMAT_R8G8B8A8_UNORM, false, false, estimated_bytes,
                       reason, reason_capacity)) {
        free(pixels);
        return false;
    }
    texture->allocated = true;
    VkSpan staging = vk_transient_copy(pixels, stride * (uint64_t)height, 16);
    free(pixels);
    if (!staging.buf) {
        snprintf(reason, reason_capacity, "could not stage external texture '%s'", texture->info.source);
        return false;
    }
    VkBufferImageCopy copy = {
        .bufferOffset = staging.off,
        .bufferRowLength = (uint32_t)(stride / 4),
        .bufferImageHeight = height,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {width, height, 1}
    };
    VkCommandBuffer cb = vk_cmd();
    vkCmdCopyBufferToImage(cb, staging.buf, texture->backend.image,
                           VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    vk_full_barrier(cb);
    diag_log_detail("[shader][reshade][detail] texture Vulkan upload recorded source=%s resolved=%s extent=%ux%u stride=%zu staging_offset=%llu vk_format=%d image=%p buffer=%p\n",
                    texture->info.source, source_path, width, height, stride,
                    (unsigned long long)staging.off, texture->backend.format,
                    (void *)texture->backend.image, (void *)staging.buf);

    struct stat source_stat = {0};
    if (stat(source_path, &source_stat) != 0 || source_stat.st_size <= 0) {
        snprintf(reason, reason_capacity, "external texture source disappeared after decode: '%s'",
                 texture->info.source);
        return false;
    }
    snprintf(texture->source_path, sizeof texture->source_path, "%s", source_path);
    texture->source_file_size = (uint64_t)source_stat.st_size;
    texture->source_mtime = (int64_t)source_stat.st_mtime;
    texture->source_ctime = (int64_t)source_stat.st_ctime;
    texture->source_inode = (uint64_t)source_stat.st_ino;
    texture->info.width = width;
    texture->info.height = height;
    texture->info.levels = 1;
    texture->info.format = 28; /* DXGI_FORMAT_R8G8B8A8_UNORM */
    texture->info.type = 2;
    texture->external = true;
    texture->allocated = true;
    diag_log_detail("[shader][reshade] loaded external texture %s (%ux%u RGBA8)\n",
        texture->info.source, width, height);
    diag_log_detail("[shader][reshade][detail] texture upload complete source=%s resolved=%s file_bytes=%llu extent=%ux%u decoded_extent=%ux%u vk_format=%d estimated_target_bytes=%llu elapsed_ms=%.2f\n",
                    texture->info.source, source_path,
                    (unsigned long long)texture->source_file_size, width, height,
                    decoded_width, decoded_height, texture->backend.format,
                    (unsigned long long)*estimated_bytes,
                    (plat_now_ns() - upload_started_ns) / 1e6);
    return true;
#else
    (void)estimated_bytes;
    snprintf(reason, reason_capacity, "external ReShade textures currently require the Android ImageDecoder runtime");
    return false;
#endif
}

static bool load_effect_textures(const MhguReshadeFx *effect, TexBackend *input,
                                 const char *effect_path, const char *shader_root,
                                 const char *const *texture_search_paths,
                                 size_t texture_search_count,
                                 const size_t *selected_technique_indices,
                                 size_t selected_technique_count,
                                 size_t *texture_base, size_t *texture_count,
                                 char *reason, size_t reason_capacity) {
    size_t count = mhgu_reshade_fx_texture_count(effect);
    size_t base = g_reshade.texture_count;
    if (count > RESHADE_MAX_TEXTURES - base) {
        snprintf(reason, reason_capacity, "preset effects exceed the %u-texture safety limit",
                 RESHADE_MAX_TEXTURES);
        return false;
    }
    g_reshade.texture_count = base + count;
    if (texture_base) *texture_base = base;
    if (texture_count) *texture_count = count;

    uint64_t estimated = g_reshade.estimated_target_bytes;
    for (size_t i = 0; i < count; ++i) {
        ReshadeTexture *texture = &g_reshade.textures[base + i];
        if (!mhgu_reshade_fx_get_texture(effect, i, &texture->info)) {
            snprintf(reason, reason_capacity, "could not read texture metadata %zu", i);
            return false;
        }
        uint32_t usage = 0;
        if (!mhgu_reshade_fx_get_texture_usage(effect, i, selected_technique_indices,
                                                selected_technique_count, &usage)) {
            snprintf(reason, reason_capacity, "could not resolve active-pass usage for texture '%s'",
                     texture->info.name);
            return false;
        }
        if (!(usage & (MHGU_RESHADEFX_TEXTURE_USED_AS_SAMPLED |
                       MHGU_RESHADEFX_TEXTURE_USED_AS_RENDER_TARGET |
                       MHGU_RESHADEFX_TEXTURE_USED_AS_STORAGE))) {
            diag_log_detail("[shader][reshade][detail] unused texture declaration skipped effect=%s name=%s unique=%s source=%s declared_target=%u declared_storage=%u\n",
                            effect_path ? effect_path : "", texture->info.name,
                            texture->info.unique_name, texture->info.source,
                            texture->info.render_target, texture->info.storage_access);
            continue;
        }
        texture->info.render_target =
            (usage & (MHGU_RESHADEFX_TEXTURE_USED_AS_RENDER_TARGET |
                      MHGU_RESHADEFX_TEXTURE_DECLARED_RENDER_TARGET)) != 0;
        texture->info.storage_access =
            (usage & MHGU_RESHADEFX_TEXTURE_USED_AS_STORAGE) != 0;
        diag_log_detail("[shader][reshade][detail] texture declaration effect=%s name=%s unique=%s semantic=%s source=%s size=%ux%u dxgi=%d type=%d render_target=%u storage=%u active_usage=%#x\n",
                        effect_path ? effect_path : "", texture->info.name,
                        texture->info.unique_name, texture->info.semantic,
                        texture->info.source, texture->info.width, texture->info.height,
                        texture->info.format, texture->info.type,
                        texture->info.render_target, texture->info.storage_access, usage);

        if (backbuffer_semantic(&texture->info)) {
            diag_log_detail("[shader][reshade][detail] texture binding %s -> current COLOR/backbuffer\n",
                            texture->info.unique_name);
            continue;
        }

        /* DEPTH is supplied by the currently presented game scene, not an imported
           Source file or an effect-owned render target. Capture happens in exec.c. */
        if (depth_semantic(&texture->info)) {
            if (texture->info.render_target || texture->info.storage_access ||
                texture->info.type != 2) {
                snprintf(reason, reason_capacity,
                         "DEPTH texture '%s' must be a sampled 2D texture, not a render/storage target",
                         texture->info.name);
                return false;
            }
            texture->scene_depth = true;
            /* Merely declaring the global DEPTH semantic does not require capture.
               The requirement is set later, when a compiled pass actually binds it. */
            diag_log_detail("[shader][reshade][detail] texture declaration %s exposes scene DEPTH to passes\n",
                            texture->info.unique_name);
            continue;
        }

        if (texture->info.render_target || texture->info.storage_access) {
            if (!reshade_texture_type_supported(texture->info.type) ||
                (texture->info.type == 1 &&
                 (texture->info.render_target || !texture->info.storage_access))) {
                snprintf(reason, reason_capacity,
                         "texture '%s' type %d is unsupported for an internal render/storage target",
                         texture->info.name, texture->info.type);
                return false;
            }
            const bool is_1d = texture->info.type == 1;
            uint32_t width = texture->info.width ? texture->info.width : input->width;
            uint32_t height = is_1d ? 1u :
                (texture->info.height ? texture->info.height : input->height);
            uint32_t levels = texture->info.levels ? texture->info.levels : 1;
            VkFormat format = reshade_vk_format(texture->info.format);
            if (format == VK_FORMAT_UNDEFINED) {
                snprintf(reason, reason_capacity, "texture '%s' uses unsupported DXGI format %d",
                         texture->info.name, texture->info.format);
                return false;
            }
            const uint32_t max_dimension = is_1d ? g_vk.props.limits.maxImageDimension1D
                                                : g_vk.props.limits.maxImageDimension2D;
            if (!width || !height || width > max_dimension || height > max_dimension ||
                (is_1d && levels != 1u)) {
                snprintf(reason, reason_capacity,
                         "texture '%s' dimensions/mip count exceed Vulkan %s limits",
                         texture->info.name, is_1d ? "1D" : "2D");
                return false;
            }
            uint32_t max_levels = 1, dimension = is_1d ? width : (width > height ? width : height);
            while (dimension > 1) { dimension >>= 1; max_levels++; }
            if (levels > max_levels) {
                snprintf(reason, reason_capacity, "texture '%s' requests too many mip levels", texture->info.name);
                return false;
            }

            const uint32_t declared_width = width, declared_height = height;
            const uint32_t internal_buffer_width =
                reshade_scale_dimension(g_reshade.input_width, g_reshade.target_scale_percent);
            const uint32_t internal_buffer_height =
                reshade_scale_dimension(g_reshade.input_height, g_reshade.target_scale_percent);
            const bool already_at_internal_extent =
                width == internal_buffer_width && height == internal_buffer_height;
            uint32_t scaled_width = width, scaled_height = height;
            if (!already_at_internal_extent &&
                reshade_scaled_screen_extent(width, height, g_reshade.input_width, g_reshade.input_height,
                                             g_reshade.target_scale_percent, &scaled_width, &scaled_height)) {
                width = scaled_width;
                height = scaled_height;
                uint32_t scaled_max_levels = 1;
                uint32_t scaled_dimension = is_1d ? width : (width > height ? width : height);
                while (scaled_dimension > 1) { scaled_dimension >>= 1; scaled_max_levels++; }
                if (levels > scaled_max_levels) {
                    diag_log_detail("[shader][reshade][detail] target %s mip levels clamped %u -> %u after scaling\n",
                                    texture->info.unique_name, levels, scaled_max_levels);
                    levels = scaled_max_levels;
                }
                texture->info.width = width;
                texture->info.height = height;
                texture->info.levels = levels;
                diag_log_detail("[shader][reshade][detail] scaled screen-relative target %s %ux%u -> %ux%u at %u%%\n",
                                texture->info.unique_name, declared_width, declared_height,
                                width, height, g_reshade.target_scale_percent);
            }
            if (!create_target(&texture->backend, &texture->memory, width, height, levels,
                               texture->info.type, format,
                               texture->info.render_target != 0,
                               texture->info.storage_access != 0,
                               &estimated, reason, reason_capacity))
                return false;
            texture->allocated = true;
            diag_log_detail("[shader][reshade][detail] effect target %s type=%s size=%ux%u vk_format=%d levels=%u render_target=%u storage_access=%u allocation_total=%llu bytes\n",
                            texture->info.unique_name, is_1d ? "1D" : "2D",
                            width, height, format, levels,
                            texture->info.render_target, texture->info.storage_access,
                            (unsigned long long)estimated);
            continue;
        }

        if (texture->info.storage_access || texture->info.type != 2) {
            snprintf(reason, reason_capacity, "external texture '%s' is not a supported 2D sampled texture",
                     texture->info.name);
            return false;
        }
        if (!texture->info.source[0]) {
            snprintf(reason, reason_capacity,
                     "active sampled texture '%s' has no Source annotation and is not an active render/storage target (usage=%#x)",
                     texture->info.name, usage);
            diag_log_detail("[shader][reshade][detail] texture rejected name=%s unique=%s active_usage=%#x render_target=%u storage=%u source=<empty>; checked active pass bindings before requiring an external Source\n",
                            texture->info.name, texture->info.unique_name, usage,
                            texture->info.render_target, texture->info.storage_access);
            return false;
        }
        if (!load_external_texture(texture, effect_path, shader_root,
                                   texture_search_paths, texture_search_count,
                                   &estimated, reason, reason_capacity))
            return false;
        diag_log_detail("[shader][reshade][detail] external texture ready name=%s source=%s resolved=%s size=%ux%u file_bytes=%llu vk_format=%d\n",
                        texture->info.name, texture->info.source, texture->source_path,
                        texture->info.width, texture->info.height,
                        (unsigned long long)texture->source_file_size, texture->backend.format);
    }

    const VkImageUsageFlags backbuffer_usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                   VK_IMAGE_USAGE_SAMPLED_BIT |
                                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                                   VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormat backbuffer_format = input->format;
    if (!format_supports_target(backbuffer_format, 1, backbuffer_usage))
        backbuffer_format = VK_FORMAT_R8G8B8A8_UNORM;
    if (!format_supports_target(backbuffer_format, 1, backbuffer_usage)) {
        snprintf(reason, reason_capacity, "no supported color format for ReShade's internal backbuffer");
        return false;
    }

    const uint32_t backbuffer_width =
        reshade_scale_dimension(input->width, g_reshade.target_scale_percent);
    const uint32_t backbuffer_height =
        reshade_scale_dimension(input->height, g_reshade.target_scale_percent);
    if (!g_reshade.backbuffers[0].allocated && !g_reshade.backbuffers[1].allocated) {
        g_reshade.backbuffer_format = backbuffer_format;
        for (int i = 0; i < 2; ++i) {
            ReshadeBackbuffer *backbuffer = &g_reshade.backbuffers[i];
            if (!create_target(&backbuffer->backend, &backbuffer->memory,
                               backbuffer_width, backbuffer_height, 1, 2, backbuffer_format,
                               true, false, &estimated, reason, reason_capacity))
                return false;
            backbuffer->allocated = true;
        }
    } else if (!g_reshade.backbuffers[0].allocated || !g_reshade.backbuffers[1].allocated ||
               g_reshade.backbuffer_format != backbuffer_format ||
               g_reshade.backbuffers[0].backend.width != backbuffer_width ||
               g_reshade.backbuffers[0].backend.height != backbuffer_height) {
        snprintf(reason, reason_capacity, "preset effects disagree on the internal backbuffer configuration");
        return false;
    }

    g_reshade.estimated_target_bytes = estimated;
    return true;
}

static bool resolve_sampler_texture(const char *texture_name,
                                    size_t texture_base, size_t texture_count,
                                    int32_t *texture_index, uint32_t *levels,
                                    bool *is_backbuffer, bool *is_depth,
                                    char *reason, size_t reason_capacity) {
    int index = find_texture_index(texture_name, texture_base, texture_count);
    if (index < 0) {
        snprintf(reason, reason_capacity, "sampler references unknown effect-local texture '%s'", texture_name);
        return false;
    }
    ReshadeTexture *texture = &g_reshade.textures[index];
    if (is_depth) *is_depth = false;
    if (texture->scene_depth || depth_semantic(&texture->info)) {
        if (texture->info.type != 2 || texture->info.render_target ||
            texture->info.storage_access) {
            snprintf(reason, reason_capacity, "DEPTH sampler '%s' has an unsupported texture declaration",
                     texture_name);
            return false;
        }
        *texture_index = -2; /* current game depth attachment from exec.c */
        *levels = 1;
        *is_backbuffer = false;
        if (is_depth) *is_depth = true;
        return true;
    }
    if (backbuffer_semantic(&texture->info)) {
        if (texture->info.type != 2 || texture->info.storage_access) {
            snprintf(reason, reason_capacity, "COLOR/BackBuffer '%s' has an unsupported texture type",
                     texture_name);
            return false;
        }
        *texture_index = -1;
        *levels = 1;
        *is_backbuffer = true;
        return true;
    }
    if ((!texture->info.render_target && !texture->external && !texture->info.storage_access) ||
        !texture->allocated || !texture->backend.image ||
        !reshade_texture_type_supported(texture->info.type)) {
        snprintf(reason, reason_capacity, "sampler '%s' references an unallocated or unsupported texture",
                 texture_name);
        return false;
    }
    *texture_index = index;
    *levels = texture->backend.levels;
    *is_backbuffer = false;
    return true;
}

static bool build_pass_sampler_bindings(const MhguReshadeFx *effect,
                                        size_t technique_index, size_t pass_index,
                                        size_t texture_base, size_t texture_count,
                                        ReshadePass *pass,
                                        char *reason, size_t reason_capacity) {
    size_t sampler_count = mhgu_reshade_fx_pass_sampler_binding_count(effect, technique_index, pass_index);
    size_t texture_binding_count = mhgu_reshade_fx_pass_texture_binding_count(effect, technique_index, pass_index);
    if (sampler_count != texture_binding_count || sampler_count > RESHADE_MAX_SAMPLERS) {
        snprintf(reason, reason_capacity, "pass has unsupported separate sampler/image bindings");
        return false;
    }
    pass->sampler_count = 0;
    for (size_t i = 0; i < sampler_count; ++i) {
        MhguReshadeFxBindingInfo sampler_binding = {0}, texture_binding = {0};
        if (!mhgu_reshade_fx_get_pass_sampler_binding(effect, technique_index, pass_index, i, &sampler_binding) ||
            !mhgu_reshade_fx_get_pass_texture_binding(effect, technique_index, pass_index, i, &texture_binding)) {
            snprintf(reason, reason_capacity, "could not read pass sampler/texture binding metadata");
            return false;
        }
        if (sampler_binding.index != texture_binding.index ||
            sampler_binding.binding != texture_binding.binding ||
            sampler_binding.binding >= RESHADE_MAX_BINDINGS) {
            snprintf(reason, reason_capacity, "sampler and texture bindings are not a combined Vulkan descriptor");
            return false;
        }

        MhguReshadeFxSamplerInfo sampler_info = {0};
        if (!mhgu_reshade_fx_get_sampler(effect, sampler_binding.index, &sampler_info)) {
            snprintf(reason, reason_capacity, "pass references an invalid sampler index");
            return false;
        }

        ReshadeSampler *sampler = &pass->samplers[pass->sampler_count];
        uint32_t source_levels = 1;
        bool is_backbuffer = false, is_depth = false;
        if (!resolve_sampler_texture(sampler_info.texture_name, texture_base, texture_count,
                                     &sampler->texture_index, &source_levels, &is_backbuffer, &is_depth,
                                     reason, reason_capacity))
            return false;
        sampler->binding = sampler_binding.binding;
        sampler->scene_depth = is_depth;
        if (is_depth) {
            g_reshade.needs_depth = true;
            diag_log_detail("[shader][reshade][detail] compiled pass sampler %s binds scene DEPTH; capture required\n",
                            sampler_info.name);
        }
        sampler->srgb = sampler_info.srgb != 0;
        if (is_depth && sampler->srgb) {
            snprintf(reason, reason_capacity, "DEPTH sampler '%s' cannot request an sRGB view",
                     sampler_info.name);
            return false;
        }
        if (!is_depth) {
            VkFormat source_format = is_backbuffer ? g_reshade.backbuffer_format
                                                   : g_reshade.textures[sampler->texture_index].backend.format;
            bool view_ok = true;
            (void)view_format(source_format, sampler->srgb, &view_ok);
            if (!view_ok) {
                snprintf(reason, reason_capacity, "sampler '%s' requests an unavailable sRGB view",
                         sampler_info.name);
                return false;
            }
        }
        sampler->filter = (uint32_t)sampler_info.filter;
        sampler->anisotropy_requested = (sampler->filter & 0x40u) != 0;
        sampler->linear_filter_requested = (sampler->filter & (0x01u | 0x04u | 0x10u | 0x40u)) != 0;
        sampler->sampler = create_reshade_sampler(&sampler_info, source_levels, false,
                                                   &sampler->anisotropy_active);
        if (!sampler->sampler) {
            snprintf(reason, reason_capacity, "could not create sampler '%s' (filter=%#x, address=%d/%d/%d)",
                     sampler_info.name, sampler->filter,
                     sampler_info.address_u, sampler_info.address_v, sampler_info.address_w);
            return false;
        }
        /* Count the sampler as soon as its first Vulkan handle exists so a later
           fallback-allocation error is covered by reshade_release(). */
        pass->sampler_count++;
        if (sampler->linear_filter_requested) {
            sampler->nearest_sampler = create_reshade_sampler(&sampler_info, source_levels, true, NULL);
            if (!sampler->nearest_sampler) {
                snprintf(reason, reason_capacity,
                         "could not create nearest-filter fallback sampler '%s' (filter=%#x)",
                         sampler_info.name, sampler->filter);
                return false;
            }
        }
        const char *source_kind = is_depth ? "scene-depth" : is_backbuffer ? "current-color" : "effect-texture";
        diag_log_detail("[shader][reshade][detail] sampler technique=%zu pass=%zu name=%s texture=%s binding=%u source=%s srgb=%u filter=%#x address=%d/%d/%d lod=%.3f..%.3f anisotropy=%s\n",
                        technique_index, pass_index, sampler_info.name, sampler_info.texture_name,
                        sampler_binding.binding, source_kind, (unsigned)sampler->srgb,
                        (unsigned)sampler_info.filter, sampler_info.address_u, sampler_info.address_v,
                        sampler_info.address_w, sampler_info.min_lod, sampler_info.max_lod,
                        !sampler->anisotropy_requested ? "not-requested" :
                            sampler->anisotropy_active ? "enabled" : "requested-but-unavailable");
    }
    return true;
}


/* The compute path supports typed 2D storage images and workgroup-scope atomics.
   Atomics targeting storage images/buffers remain rejected until their device-feature
   and synchronization requirements have a dedicated implementation. */

static bool spirv_round_up_u64(uint64_t value, uint64_t alignment, uint64_t *out) {
    if (!alignment || !out) return false;
    const uint64_t remainder = value % alignment;
    if (!remainder) { *out = value; return true; }
    const uint64_t add = alignment - remainder;
    if (value > UINT64_MAX - add) return false;
    *out = value + add;
    return true;
}

/* Conservative std430-like layout for the scalar/vector/array types emitted by
   ReShadeFX groupshared declarations. Structs/runtime arrays are rejected rather
   than guessed; callers can safely fall back to a graphics variant. */
static bool spirv_workgroup_type_layout(uint32_t type_id, uint32_t id_bound,
                                        const uint32_t *type_opcode,
                                        const uint32_t *type_element,
                                        const uint32_t *type_count,
                                        const uint32_t *type_stride,
                                        const uint32_t *constant_value,
                                        uint64_t *size, uint64_t *alignment,
                                        unsigned depth) {
    if (type_id >= id_bound || depth > 32u || !size || !alignment)
        return false;
    const uint32_t opcode = type_opcode[type_id];
    uint64_t element_size = 0, element_alignment = 0, padded = 0;
    switch (opcode) {
    case 20u: /* OpTypeBool: ReShadeFX bool occupies a 32-bit shared slot. */
        *size = 4;
        *alignment = 4;
        return true;
    case 21u: /* OpTypeInt */
    case 22u: { /* OpTypeFloat */
        const uint32_t width = type_count[type_id];
        if (!width || (width & 7u) || width > 64u) return false;
        *size = width / 8u;
        *alignment = *size;
        return true;
    }
    case 23u: { /* OpTypeVector */
        const uint32_t components = type_count[type_id];
        if (components < 2u || components > 4u ||
            !spirv_workgroup_type_layout(type_element[type_id], id_bound,
                                         type_opcode, type_element, type_count,
                                         type_stride, constant_value,
                                         &element_size, &element_alignment, depth + 1u))
            return false;
        if (element_size > UINT64_MAX / components) return false;
        *size = element_size * components;
        const uint64_t align_components = components == 2u ? 2u : 4u;
        if (element_alignment > UINT64_MAX / align_components) return false;
        *alignment = element_alignment * align_components;
        return true;
    }
    case 24u: { /* OpTypeMatrix: column vectors with aligned column stride. */
        const uint32_t columns = type_count[type_id];
        if (columns < 2u || columns > 4u ||
            !spirv_workgroup_type_layout(type_element[type_id], id_bound,
                                         type_opcode, type_element, type_count,
                                         type_stride, constant_value,
                                         &element_size, &element_alignment, depth + 1u) ||
            !spirv_round_up_u64(element_size, element_alignment, &padded) ||
            padded > UINT64_MAX / columns)
            return false;
        *size = padded * columns;
        *alignment = element_alignment;
        return true;
    }
    case 28u: { /* OpTypeArray */
        const uint32_t length_id = type_count[type_id];
        if (length_id >= id_bound || constant_value[length_id] == UINT32_MAX ||
            !spirv_workgroup_type_layout(type_element[type_id], id_bound,
                                         type_opcode, type_element, type_count,
                                         type_stride, constant_value,
                                         &element_size, &element_alignment, depth + 1u))
            return false;
        const uint64_t stride = type_stride[type_id] ?
            type_stride[type_id] : (spirv_round_up_u64(element_size, element_alignment, &padded) ? padded : 0);
        if (!stride || stride < element_size || stride % element_alignment ||
            (uint64_t)constant_value[length_id] > UINT64_MAX / stride)
            return false;
        *size = stride * constant_value[length_id];
        *alignment = element_alignment;
        return true;
    }
    case 32u: /* OpTypePointer */
        return spirv_workgroup_type_layout(type_element[type_id], id_bound,
                                           type_opcode, type_element, type_count,
                                           type_stride, constant_value,
                                           size, alignment, depth + 1u);
    default:
        /* Structs, runtime arrays, opaque types and unknown layouts are not guessed. */
        return false;
    }
}

static bool spirv_workgroup_memory_size(const uint32_t *words, size_t word_count,
                                        uint32_t id_bound,
                                        const uint32_t *type_opcode,
                                        const uint32_t *type_element,
                                        const uint32_t *type_count,
                                        const uint32_t *type_stride,
                                        const uint32_t *constant_value,
                                        uint64_t *out_bytes,
                                        char *reason, size_t capacity) {
    uint64_t total = 0;
    for (size_t i = 5; i < word_count;) {
        const uint32_t count = words[i] >> 16;
        const uint32_t opcode = words[i] & 0xFFFFu;
        if (!count || count > word_count - i) {
            snprintf(reason, capacity, "compute SPIR-V became malformed during Workgroup memory reflection");
            return false;
        }
        const uint32_t *w = words + i;
        if (opcode == 59u && count >= 4u && w[3] == 4u) { /* OpVariable Workgroup */
            if (w[1] >= id_bound || type_opcode[w[1]] != 32u) {
                snprintf(reason, capacity, "compute Workgroup variable has an invalid pointer type");
                return false;
            }
            uint64_t size = 0, alignment = 0, aligned_total = 0;
            if (!spirv_workgroup_type_layout(type_element[w[1]], id_bound,
                                             type_opcode, type_element, type_count,
                                             type_stride, constant_value,
                                             &size, &alignment, 0u) ||
                !spirv_round_up_u64(total, alignment, &aligned_total) ||
                size > UINT64_MAX - aligned_total) {
                snprintf(reason, capacity,
                         "compute Workgroup memory layout is unknown or exceeds safe size arithmetic");
                return false;
            }
            total = aligned_total + size;
        }
        i += count;
    }
    if (total > UINT32_MAX) {
        snprintf(reason, capacity, "compute Workgroup memory exceeds the runtime accounting range");
        return false;
    }
    *out_bytes = total;
    return true;
}

static uint32_t spirv_atomic_pointer_operand(uint32_t opcode, const uint32_t *w,
                                             uint32_t word_count) {
    if (opcode == 228u || opcode == 319u) /* OpAtomicStore / OpAtomicFlagClear */
        return word_count >= 2u ? w[1] : 0u;
    if (opcode == 318u || opcode == 227u || (opcode >= 229u && opcode <= 242u))
        return word_count >= 4u ? w[3] : 0u;
    return 0u;
}

static bool inspect_compute_spirv(const uint32_t *words, size_t word_count,
                                  uint32_t local_size[3], uint32_t *workgroup_atomic_count,
                                  uint32_t *storage_image_atomic_count, uint32_t *workgroup_shared_bytes,
                                  bool atomic_storage_bindings[RESHADE_MAX_BINDINGS],
                                  char *reason, size_t capacity) {
    if (workgroup_atomic_count) *workgroup_atomic_count = 0;
    if (storage_image_atomic_count) *storage_image_atomic_count = 0;
    if (atomic_storage_bindings)
        memset(atomic_storage_bindings, 0, RESHADE_MAX_BINDINGS * sizeof(*atomic_storage_bindings));
    if (!words || word_count < 5 || words[0] != 0x07230203u) {
        snprintf(reason, capacity, "compute SPIR-V header is invalid");
        return false;
    }
    const uint32_t id_bound = words[3];
    if (!id_bound || id_bound > (1u << 18)) {
        snprintf(reason, capacity, "compute SPIR-V ID bound exceeds the Android reflection limit");
        return false;
    }

    /* Eight bounded ID tables track resource provenance, SPIR-V types and constants.
       At the maximum ID bound this temporary reflection storage is capped at 8 MiB. */
    uint32_t *id_tables = malloc((size_t)id_bound * 8u * sizeof(*id_tables));
    if (!id_tables) {
        snprintf(reason, capacity, "could not allocate bounded compute resource/type reflection tables");
        return false;
    }
    uint32_t *pointer_storage_class = id_tables;
    uint32_t *image_resource_id = id_tables + id_bound;
    uint32_t *descriptor_meta = id_tables + (size_t)id_bound * 2u;
    uint32_t *type_opcode = id_tables + (size_t)id_bound * 3u;
    uint32_t *type_element = id_tables + (size_t)id_bound * 4u;
    uint32_t *type_count = id_tables + (size_t)id_bound * 5u;
    uint32_t *type_stride = id_tables + (size_t)id_bound * 6u;
    uint32_t *constant_value = id_tables + (size_t)id_bound * 7u;
    memset(id_tables, 0xff, (size_t)id_bound * 8u * sizeof(*id_tables));
    memset(type_stride, 0, (size_t)id_bound * sizeof(*type_stride));

    uint32_t compute_entry = 0;
    bool have_entry = false, have_local_size = false;
    uint32_t allowed_workgroup_atomics = 0;
    uint32_t allowed_storage_image_atomics = 0;
    for (size_t i = 5; i < word_count;) {
        const uint32_t count = words[i] >> 16;
        const uint32_t opcode = words[i] & 0xFFFFu;
        if (!count || count > word_count - i) {
            snprintf(reason, capacity, "compute SPIR-V contains a malformed instruction");
            free(id_tables);
            return false;
        }
        const uint32_t *w = words + i;

        if (opcode == 71u && count >= 4u && w[1] < id_bound) { /* OpDecorate */
            const uint32_t target = w[1], decoration = w[2], value = w[3];
            if (decoration == 6u) { /* ArrayStride */
                type_stride[target] = value;
            } else if (value > 0xffffu && (decoration == 33u || decoration == 34u)) {
                descriptor_meta[target] = UINT32_MAX;
            } else if (decoration == 33u) { /* Binding */
                descriptor_meta[target] =
                    (descriptor_meta[target] & 0xffff0000u) | (value & 0xffffu);
            } else if (decoration == 34u) { /* DescriptorSet */
                descriptor_meta[target] =
                    ((value & 0xffffu) << 16) | (descriptor_meta[target] & 0xffffu);
            }
        }

        /* Record the scalar/vector/array/pointer type information needed to
           account statically declared groupshared variables. */
        if ((opcode == 20u || opcode == 21u || opcode == 22u) && count >= 2u && w[1] < id_bound) {
            type_opcode[w[1]] = opcode;
            if (opcode != 20u && count >= 3u) type_count[w[1]] = w[2]; /* scalar bit width */
        } else if ((opcode == 23u || opcode == 24u || opcode == 28u || opcode == 32u) &&
                   count >= 4u && w[1] < id_bound) {
            type_opcode[w[1]] = opcode;
            type_element[w[1]] = opcode == 32u ? w[3] : w[2];
            type_count[w[1]] = w[3]; /* vector/matrix count or array length ID */
        } else if (opcode == 43u && count >= 4u && w[2] < id_bound) { /* OpConstant */
            if (w[1] < id_bound && type_opcode[w[1]] == 21u &&
                type_count[w[1]] == 64u && count >= 5u && w[4] != 0u)
                constant_value[w[2]] = UINT32_MAX; /* unsupported 64-bit array extent */
            else
                constant_value[w[2]] = w[3];
        } else if (opcode == 46u && count >= 3u && w[2] < id_bound) { /* OpConstantNull */
            constant_value[w[2]] = 0u;
        }

        /* ReShadeFX groupshared pointers resolve to StorageClass Workgroup (4).
           Storage-image atomics resolve through OpImageTexelPointer to a set-2 binding. */
        if (opcode == 59u && count >= 4u) { /* OpVariable */
            if (w[2] < id_bound) {
                pointer_storage_class[w[2]] = w[3];
                if (w[3] == 0u) /* UniformConstant image/sampler descriptor variable */
                    image_resource_id[w[2]] = w[2];
            }
        } else if ((opcode == 65u || opcode == 66u || opcode == 67u || opcode == 70u) &&
                   count >= 4u) { /* OpAccessChain variants */
            if (w[2] < id_bound && w[3] < id_bound) {
                pointer_storage_class[w[2]] = pointer_storage_class[w[3]];
                image_resource_id[w[2]] = image_resource_id[w[3]];
            }
        } else if (opcode == 61u && count >= 4u) { /* OpLoad image object */
            if (w[2] < id_bound && w[3] < id_bound)
                image_resource_id[w[2]] = image_resource_id[w[3]];
        } else if (opcode == 83u && count >= 4u) { /* OpCopyObject */
            if (w[2] < id_bound && w[3] < id_bound) {
                pointer_storage_class[w[2]] = pointer_storage_class[w[3]];
                image_resource_id[w[2]] = image_resource_id[w[3]];
            }
        } else if (opcode == 169u && count >= 6u) { /* OpSelect */
            if (w[2] < id_bound && w[4] < id_bound && w[5] < id_bound) {
                const uint32_t a = pointer_storage_class[w[4]];
                const uint32_t b = pointer_storage_class[w[5]];
                pointer_storage_class[w[2]] = a == b ? a : UINT32_MAX;
                const uint32_t ra = image_resource_id[w[4]];
                const uint32_t rb = image_resource_id[w[5]];
                image_resource_id[w[2]] = ra == rb ? ra : UINT32_MAX;
            }
        } else if (opcode == 245u && count >= 5u) { /* OpPhi */
            if (w[2] < id_bound) {
                uint32_t resolved_class = UINT32_MAX, resolved_resource = UINT32_MAX;
                bool first = true, same_class = true, same_resource = true;
                for (uint32_t operand = 3u; operand + 1u < count; operand += 2u) {
                    const uint32_t value_id = w[operand];
                    const uint32_t incoming_class = value_id < id_bound ?
                        pointer_storage_class[value_id] : UINT32_MAX;
                    const uint32_t incoming_resource = value_id < id_bound ?
                        image_resource_id[value_id] : UINT32_MAX;
                    if (first) {
                        resolved_class = incoming_class;
                        resolved_resource = incoming_resource;
                        first = false;
                    } else {
                        if (incoming_class != resolved_class) same_class = false;
                        if (incoming_resource != resolved_resource) same_resource = false;
                    }
                }
                pointer_storage_class[w[2]] = !first && same_class ? resolved_class : UINT32_MAX;
                image_resource_id[w[2]] = !first && same_resource ? resolved_resource : UINT32_MAX;
            }
        } else if (opcode == 143u && count >= 4u) { /* OpImageTexelPointer */
            if (w[2] < id_bound && w[3] < id_bound) {
                pointer_storage_class[w[2]] = 11u; /* Image */
                image_resource_id[w[2]] = image_resource_id[w[3]];
            }
        }

        if (opcode == 15u && count >= 4u && w[1] == 5u) { /* OpEntryPoint GLCompute */
            if (have_entry) {
                snprintf(reason, capacity, "compute module contains multiple GLCompute entry points");
                free(id_tables);
                return false;
            }
            compute_entry = w[2];
            have_entry = true;
        } else if (opcode == 16u && count >= 6u && w[2] == 17u &&
                   have_entry && w[1] == compute_entry) { /* OpExecutionMode LocalSize */
            local_size[0] = w[3];
            local_size[1] = w[4];
            local_size[2] = w[5];
            have_local_size = true;
        }

        if ((opcode >= 227u && opcode <= 242u) || opcode == 318u || opcode == 319u) {
            const uint32_t pointer_id = spirv_atomic_pointer_operand(opcode, w, count);
            const uint32_t storage_class = pointer_id < id_bound ?
                pointer_storage_class[pointer_id] : UINT32_MAX;
            if (storage_class == 4u) { /* Workgroup */
                ++allowed_workgroup_atomics;
            } else if (storage_class == 11u) { /* Image */
                const uint32_t resource_id = pointer_id < id_bound ?
                    image_resource_id[pointer_id] : UINT32_MAX;
                const uint32_t meta = resource_id < id_bound ?
                    descriptor_meta[resource_id] : UINT32_MAX;
                const uint32_t set = meta == UINT32_MAX ? UINT32_MAX : meta >> 16;
                const uint32_t binding = meta == UINT32_MAX ? UINT32_MAX : meta & 0xffffu;
                if (set != 2u || binding >= RESHADE_MAX_BINDINGS || !atomic_storage_bindings) {
                    snprintf(reason, capacity,
                             "compute storage-image atomic could not resolve a valid set-2 storage binding");
                    free(id_tables);
                    return false;
                }
                atomic_storage_bindings[binding] = true;
                ++allowed_storage_image_atomics;
            } else {
                if (storage_class == UINT32_MAX)
                    snprintf(reason, capacity,
                             "compute atomic pointer provenance is unknown; only Workgroup or reflected set-2 image atomics are enabled");
                else
                    snprintf(reason, capacity,
                             "compute atomic targets SPIR-V storage class %u; storage-buffer/other atomics are unsupported",
                             storage_class);
                free(id_tables);
                return false;
            }
        }
        i += count;
    }
    uint64_t shared_bytes = 0;
    if (!spirv_workgroup_memory_size(words, word_count, id_bound,
                                     type_opcode, type_element, type_count,
                                     type_stride, constant_value, &shared_bytes,
                                     reason, capacity)) {
        free(id_tables);
        return false;
    }
    if (shared_bytes > g_vk.props.limits.maxComputeSharedMemorySize) {
        snprintf(reason, capacity,
                 "compute Workgroup memory %llu bytes exceeds maxComputeSharedMemorySize %u",
                 (unsigned long long)shared_bytes,
                 g_vk.props.limits.maxComputeSharedMemorySize);
        free(id_tables);
        return false;
    }
    free(id_tables);

    if (!have_entry || !have_local_size ||
        !local_size[0] || !local_size[1] || !local_size[2]) {
        snprintf(reason, capacity, "compute SPIR-V has no fixed GLCompute LocalSize declaration");
        return false;
    }
    if (workgroup_atomic_count) *workgroup_atomic_count = allowed_workgroup_atomics;
    if (storage_image_atomic_count) *storage_image_atomic_count = allowed_storage_image_atomics;
    if (workgroup_shared_bytes) *workgroup_shared_bytes = (uint32_t)shared_bytes;
    const VkPhysicalDeviceLimits *limits = &g_vk.props.limits;
    for (unsigned axis = 0; axis < 3; ++axis) {
        if (local_size[axis] > limits->maxComputeWorkGroupSize[axis]) {
            snprintf(reason, capacity, "compute local-size axis %u exceeds the Vulkan device limit", axis);
            return false;
        }
    }
    const uint64_t invocations = (uint64_t)local_size[0] * local_size[1] * local_size[2];
    if (invocations > limits->maxComputeWorkGroupInvocations) {
        snprintf(reason, capacity, "compute local workgroup exceeds maxComputeWorkGroupInvocations");
        return false;
    }
    return true;
}
static bool reflected_image_dimensions_match(const VkBindingInfo *bindings, int binding_count,
                                                const ReshadePass *pass,
                                                bool include_storage,
                                                char *reason, size_t reason_capacity) {
    for (int i = 0; i < binding_count; ++i) {
        const VkBindingInfo *item = &bindings[i];
        if (item->set != 1u && !(include_storage && item->set == 2u))
            continue;
        int32_t texture_type = 2;
        bool found = false;
        if (item->set == 1u) {
            for (size_t j = 0; j < pass->sampler_count; ++j) {
                if (pass->samplers[j].binding != item->binding) continue;
                const int32_t index = pass->samplers[j].texture_index;
                if (index >= 0) {
                    if ((size_t)index >= g_reshade.texture_count) {
                        snprintf(reason, reason_capacity,
                                 "sampled-image binding %u references an invalid texture index", item->binding);
                        return false;
                    }
                    texture_type = g_reshade.textures[index].info.type;
                }
                found = true;
                break;
            }
        } else {
            for (size_t j = 0; j < pass->storage_binding_count; ++j) {
                if (pass->storage_bindings[j].binding != item->binding) continue;
                const int32_t index = pass->storage_bindings[j].texture_index;
                if (index < 0 || (size_t)index >= g_reshade.texture_count) {
                    snprintf(reason, reason_capacity,
                             "storage-image binding %u references an invalid texture index", item->binding);
                    return false;
                }
                texture_type = g_reshade.textures[index].info.type;
                found = true;
                break;
            }
        }
        if (!found || !reshade_texture_type_supported(texture_type)) {
            snprintf(reason, reason_capacity,
                     "SPIR-V image binding %u has no supported 1D/2D ReShade texture declaration",
                     item->binding);
            return false;
        }
        const uint32_t expected_dim = reshade_texture_spirv_dim(texture_type);
        if (item->image_dim != expected_dim) {
            snprintf(reason, reason_capacity,
                     "SPIR-V image binding %u dimension %u does not match ReShade texture type %d (expected Dim%u)",
                     item->binding, item->image_dim, texture_type, expected_dim);
            return false;
        }
        const char *texture_name = "BackBuffer";
        if (item->set == 1u) {
            for (size_t j = 0; j < pass->sampler_count; ++j) {
                if (pass->samplers[j].binding != item->binding) continue;
                const int32_t index = pass->samplers[j].texture_index;
                texture_name = index == -2 ? "DEPTH" :
                    index < 0 ? "BackBuffer" : g_reshade.textures[index].info.unique_name;
                break;
            }
        } else {
            for (size_t j = 0; j < pass->storage_binding_count; ++j) {
                if (pass->storage_bindings[j].binding != item->binding) continue;
                texture_name = g_reshade.textures[pass->storage_bindings[j].texture_index].info.unique_name;
                break;
            }
        }
        diag_log_detail("[shader][reshade][detail] image dimension match technique=%s pass=%s set=%u binding=%u texture=%s type=%d spv_dim=%u image_view_type=%u\n",
                        pass->technique_name, pass->pass_name, item->set, item->binding,
                        texture_name, texture_type, item->image_dim,
                        (unsigned)reshade_texture_view_type(texture_type));
    }
    return true;
}

static bool build_compute_pass(const MhguReshadeFx *effect,
                               size_t technique_index, size_t pass_index,
                               const MhguReshadeFxPassInfo *info,
                               size_t texture_base, size_t texture_count,
                               size_t uniform_offset, size_t uniform_size,
                               ReshadePass *pass,
                               char *reason, size_t reason_capacity) {
    memset(pass, 0, sizeof *pass);
    for (size_t i = 0; i < MHGU_RESHADEFX_RENDER_TARGETS; ++i)
        pass->output_textures[i] = -1;
    pass->is_compute = true;
    pass->texture_base = texture_base;
    pass->texture_count = texture_count;
    pass->uniform_offset = uniform_offset;
    pass->uniform_size = uniform_size;
    pass->generate_mipmaps = (info->flags & 1u) != 0;

    MhguReshadeFxTechniqueInfo technique = {0};
    if (!mhgu_reshade_fx_get_technique(effect, technique_index, &technique)) {
        snprintf(reason, reason_capacity, "could not read compute technique metadata");
        return false;
    }
    snprintf(pass->technique_name, sizeof pass->technique_name, "%s", technique.name);
    snprintf(pass->pass_name, sizeof pass->pass_name, "%s", info->name);
    diag_log_detail("[shader][reshade][detail] compute pass metadata technique=%s index=%zu pass=%s index=%zu entry=%s flags=%#x dispatch_groups=%ux%ux%u sampler_bindings=%zu texture_bindings=%zu storage_bindings=%zu storage_image_extended_formats=%u max_group_count=%ux%ux%u max_group_size=%ux%ux%u max_invocations=%u max_shared_memory_bytes=%u\n",
                    pass->technique_name, technique_index, pass->pass_name, pass_index,
                    info->compute_entry, info->flags, info->viewport_width, info->viewport_height,
                    info->viewport_dispatch_z,
                    mhgu_reshade_fx_pass_sampler_binding_count(effect, technique_index, pass_index),
                    mhgu_reshade_fx_pass_texture_binding_count(effect, technique_index, pass_index),
                    mhgu_reshade_fx_pass_storage_binding_count(effect, technique_index, pass_index),
                    (unsigned)g_vk.shader_storage_image_extended_formats,
                    g_vk.props.limits.maxComputeWorkGroupCount[0],
                    g_vk.props.limits.maxComputeWorkGroupCount[1],
                    g_vk.props.limits.maxComputeWorkGroupCount[2],
                    g_vk.props.limits.maxComputeWorkGroupSize[0],
                    g_vk.props.limits.maxComputeWorkGroupSize[1],
                    g_vk.props.limits.maxComputeWorkGroupSize[2],
                    g_vk.props.limits.maxComputeWorkGroupInvocations,
                    g_vk.props.limits.maxComputeSharedMemorySize);

    if (!info->compute_entry[0] || info->vertex_entry[0] || info->pixel_entry[0]) {
        snprintf(reason, reason_capacity, "compute pass must have one ComputeShader entry point and no graphics entry points");
        return false;
    }
    if (info->flags & ~1u) {
        snprintf(reason, reason_capacity, "compute pass requests graphics-only clear/sRGB/blend/stencil state");
        return false;
    }
    for (size_t i = 0; i < MHGU_RESHADEFX_RENDER_TARGETS; ++i) {
        if (info->render_targets[i][0]) {
            snprintf(reason, reason_capacity, "compute pass cannot declare graphics RenderTarget outputs");
            return false;
        }
    }
    pass->dispatch_x = info->viewport_width;
    pass->dispatch_y = info->viewport_height;
    pass->dispatch_z = info->viewport_dispatch_z ? info->viewport_dispatch_z : 1u;
    if (!pass->dispatch_x || !pass->dispatch_y || !pass->dispatch_z) {
        snprintf(reason, reason_capacity, "compute dispatch dimensions must be non-zero");
        return false;
    }
    for (unsigned axis = 0; axis < 3; ++axis) {
        const uint32_t groups = axis == 0 ? pass->dispatch_x :
                                axis == 1 ? pass->dispatch_y : pass->dispatch_z;
        if (groups > g_vk.props.limits.maxComputeWorkGroupCount[axis]) {
            snprintf(reason, reason_capacity, "compute dispatch group count on axis %u exceeds the Vulkan device limit", axis);
            return false;
        }
    }

    const size_t storage_count = mhgu_reshade_fx_pass_storage_binding_count(effect,
                                                                            technique_index, pass_index);
    if (!storage_count || storage_count > RESHADE_MAX_STORAGE_BINDINGS) {
        snprintf(reason, reason_capacity, "compute pass must have 1..%u typed storage-image bindings",
                 RESHADE_MAX_STORAGE_BINDINGS);
        return false;
    }
    if (!build_pass_sampler_bindings(effect, technique_index, pass_index,
                                     texture_base, texture_count, pass,
                                     reason, reason_capacity))
        return false;

    pass->storage_binding_count = 0;
    for (size_t i = 0; i < storage_count; ++i) {
        MhguReshadeFxBindingInfo binding = {0};
        MhguReshadeFxStorageInfo storage = {0};
        if (!mhgu_reshade_fx_get_pass_storage_binding(effect, technique_index, pass_index, i, &binding) ||
            !mhgu_reshade_fx_get_storage(effect, binding.index, &storage)) {
            snprintf(reason, reason_capacity, "could not read compute storage binding %zu metadata", i);
            return false;
        }
        if (binding.binding >= RESHADE_MAX_BINDINGS) {
            snprintf(reason, reason_capacity, "compute storage binding %u exceeds runtime descriptor limits",
                     binding.binding);
            return false;
        }
        const int texture_index = find_texture_index(storage.texture_name, texture_base, texture_count);
        if (texture_index < 0) {
            snprintf(reason, reason_capacity, "compute storage '%s' references unknown effect-local texture '%s'",
                     storage.name, storage.texture_name);
            return false;
        }
        ReshadeTexture *texture = &g_reshade.textures[texture_index];
        if (!texture->allocated || !texture->backend.image || !texture->info.storage_access ||
            !reshade_texture_type_supported(texture->info.type) ||
            texture->backend.base_type != reshade_texture_view_type(texture->info.type) ||
            texture->backend.samples != VK_SAMPLE_COUNT_1_BIT ||
            !(texture->backend.aspect & VK_IMAGE_ASPECT_COLOR_BIT)) {
            snprintf(reason, reason_capacity, "compute storage '%s' is not an allocated 1D/2D storage image",
                     storage.name);
            return false;
        }
        if (storage.level >= texture->backend.levels) {
            snprintf(reason, reason_capacity, "compute storage '%s' mip level %u exceeds the texture's %u level(s)",
                     storage.name, storage.level, texture->backend.levels);
            return false;
        }
        if (!(vk_format_features(texture->backend.format) & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
            snprintf(reason, reason_capacity, "compute storage '%s' format %d lacks STORAGE_IMAGE support",
                     storage.name, texture->backend.format);
            return false;
        }
        if (!g_vk.shader_storage_image_extended_formats &&
            texture->backend.format != VK_FORMAT_R32_SFLOAT &&
            texture->backend.format != VK_FORMAT_R32_UINT &&
            texture->backend.format != VK_FORMAT_R32_SINT) {
            snprintf(reason, reason_capacity,
                     "compute storage '%s' needs shaderStorageImageExtendedFormats, unavailable on this GPU",
                     storage.name);
            return false;
        }
        for (size_t j = 0; j < pass->sampler_count; ++j) {
            if (pass->samplers[j].texture_index == texture_index) {
                snprintf(reason, reason_capacity,
                         "compute pass reads and writes texture '%s' in the same dispatch; feedback is not supported",
                         storage.name);
                return false;
            }
        }
        for (size_t j = 0; j < pass->storage_binding_count; ++j) {
            if (pass->storage_bindings[j].binding == binding.binding ||
                pass->storage_bindings[j].texture_index == texture_index) {
                snprintf(reason, reason_capacity,
                         "compute pass repeats a storage descriptor binding or aliases one storage image more than once");
                return false;
            }
        }
        ReshadeStorageBinding *target = &pass->storage_bindings[pass->storage_binding_count++];
        target->binding = binding.binding;
        target->texture_index = texture_index;
        target->level = storage.level;
        diag_log_detail("[shader][reshade][detail] compute storage technique=%s pass=%s name=%s texture=%s texture_type=%d view_type=%u binding=%u mip=%u extent=%ux%u vk_format=%d\n",
                        pass->technique_name, pass->pass_name, storage.name,
                        texture->info.unique_name, texture->info.type,
                        (unsigned)texture->backend.base_type, target->binding, target->level,
                        texture->backend.width, texture->backend.height, texture->backend.format);
    }

    char diagnostic[4096] = {0};
    uint32_t *words = NULL;
    size_t word_count = 0;
    if (!compile_entry_point(effect, info->compute_entry, &pass->compute,
                             &words, &word_count, diagnostic, sizeof diagnostic)) {
        snprintf(reason, reason_capacity, "compute SPIR-V: %.3000s",
                 diagnostic[0] ? diagnostic : "compile/module creation failed");
        free(words);
        return false;
    }
    uint32_t local_size[3] = {0};
    uint32_t workgroup_atomic_count = 0, storage_image_atomic_count = 0;
    uint32_t workgroup_shared_bytes = 0;
    bool atomic_storage_bindings[RESHADE_MAX_BINDINGS] = {0};
    if (!inspect_compute_spirv(words, word_count, local_size, &workgroup_atomic_count,
                               &storage_image_atomic_count, &workgroup_shared_bytes,
                               atomic_storage_bindings, reason, reason_capacity)) {
        free(words);
        return false;
    }
    diag_log_detail("[shader][reshade][detail] compute resources technique=%s pass=%s local_size=%ux%ux%u workgroup_shared_bytes=%u max_shared_bytes=%u workgroup_atomic_ops=%u storage_image_atomic_ops=%u atomic_policy=workgroup-or-format-checked-storage-image storage_buffer_atomics=unsupported\n",
                    pass->technique_name, pass->pass_name,
                    local_size[0], local_size[1], local_size[2],
                    workgroup_shared_bytes, g_vk.props.limits.maxComputeSharedMemorySize,
                    workgroup_atomic_count, storage_image_atomic_count);
    size_t matched_storage_atomic_bindings = 0;
    for (size_t i = 0; i < pass->storage_binding_count; ++i) {
        ReshadeStorageBinding *storage_binding = &pass->storage_bindings[i];
        ReshadeTexture *texture = &g_reshade.textures[storage_binding->texture_index];
        const bool requires_atomic = atomic_storage_bindings[storage_binding->binding];
        const bool format_atomic_support =
            (vk_format_features(texture->backend.format) & VK_FORMAT_FEATURE_STORAGE_IMAGE_ATOMIC_BIT) != 0;
        diag_log_detail("[shader][reshade][detail] compute storage atomic technique=%s pass=%s binding=%u texture=%s vk_format=%d atomic_required=%u format_atomic_support=%u\n",
                        pass->technique_name, pass->pass_name, storage_binding->binding,
                        texture->info.unique_name, texture->backend.format,
                        (unsigned)requires_atomic, (unsigned)format_atomic_support);
        if (requires_atomic) {
            if (!format_atomic_support) {
                snprintf(reason, reason_capacity,
                         "compute storage binding %u texture '%s' format %d lacks STORAGE_IMAGE_ATOMIC support",
                         storage_binding->binding, texture->info.unique_name, texture->backend.format);
                free(words);
                return false;
            }
            atomic_storage_bindings[storage_binding->binding] = false;
            ++matched_storage_atomic_bindings;
        }
    }
    for (uint32_t binding = 0; binding < RESHADE_MAX_BINDINGS; ++binding) {
        if (atomic_storage_bindings[binding]) {
            snprintf(reason, reason_capacity,
                     "compute storage-image atomic binding %u is absent from ReShade storage metadata",
                     binding);
            free(words);
            return false;
        }
    }
    if (storage_image_atomic_count && !matched_storage_atomic_bindings) {
        snprintf(reason, reason_capacity,
                 "compute shader uses storage-image atomics but no storage binding was validated");
        free(words);
        return false;
    }
    VkBindingInfo bindings[RESHADE_MAX_BINDINGS];
    int binding_count = 0;
    const bool reflected = add_reflected_bindings(bindings, &binding_count, words, word_count);
    free(words);
    if (!reflected) {
        snprintf(reason, reason_capacity,
                 "compute SPIR-V reflection found unsupported descriptor sets or resource types");
        return false;
    }

    int kept = 0;
    for (int i = 0; i < binding_count; ++i) {
        const VkBindingInfo item = bindings[i];
        bool keep = item.set == 0;
        if (item.set == 1) {
            for (size_t j = 0; j < pass->sampler_count; ++j)
                if (pass->samplers[j].binding == item.binding) { keep = true; break; }
        } else if (item.set == 2) {
            for (size_t j = 0; j < pass->storage_binding_count; ++j)
                if (pass->storage_bindings[j].binding == item.binding) { keep = true; break; }
        }
        if (keep) bindings[kept++] = item;
    }
    binding_count = kept;

    size_t reflected_sampled = 0, reflected_storage = 0;
    for (int i = 0; i < binding_count; ++i) {
        if (bindings[i].set == 1) {
            if (bindings[i].type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) {
                snprintf(reason, reason_capacity, "compute set 1 contains a non-combined sampler descriptor");
                return false;
            }
            ++reflected_sampled;
        } else if (bindings[i].set == 2) {
            if (bindings[i].type != VK_DESCRIPTOR_TYPE_STORAGE_IMAGE) {
                snprintf(reason, reason_capacity, "compute set 2 contains a non-storage-image descriptor");
                return false;
            }
            ++reflected_storage;
        } else if (bindings[i].set > 2 ||
                   (bindings[i].set == 0 &&
                    (bindings[i].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || bindings[i].binding != 0))) {
            snprintf(reason, reason_capacity, "compute shader declares an unsupported descriptor set or type");
            return false;
        }
    }
    if (!reflected_image_dimensions_match(bindings, binding_count, pass, true,
                                          reason, reason_capacity))
        return false;
    if (reflected_sampled != pass->sampler_count ||
        reflected_storage != pass->storage_binding_count) {
        snprintf(reason, reason_capacity,
                 "compute SPIR-V descriptor counts differ from ReShade metadata (sampled %zu/%zu, storage %zu/%zu)",
                 reflected_sampled, pass->sampler_count,
                 reflected_storage, pass->storage_binding_count);
        return false;
    }
    pass->uses_uniforms = has_binding(bindings, binding_count, 0, 0);
    if (pass->uses_uniforms && !uniform_size) {
        snprintf(reason, reason_capacity, "compute SPIR-V uses a uniform block but no host uniform storage exists");
        return false;
    }
    if (pass->uses_uniforms && uniform_size > g_vk.props.limits.maxUniformBufferRange) {
        snprintf(reason, reason_capacity, "compute uniform block exceeds Vulkan maxUniformBufferRange");
        return false;
    }
    for (size_t i = 0; i < pass->sampler_count; ++i) {
        if (!has_binding(bindings, binding_count, 1, pass->samplers[i].binding)) {
            snprintf(reason, reason_capacity, "compute SPIR-V is missing sampled-image binding %u",
                     pass->samplers[i].binding);
            return false;
        }
    }
    for (size_t i = 0; i < pass->storage_binding_count; ++i) {
        if (!has_binding(bindings, binding_count, 2, pass->storage_bindings[i].binding)) {
            snprintf(reason, reason_capacity, "compute SPIR-V is missing storage-image binding %u",
                     pass->storage_bindings[i].binding);
            return false;
        }
    }
    for (int set = 0; set < 3; ++set) {
        if (!create_set_layout(bindings, binding_count, (uint32_t)set,
                               VK_SHADER_STAGE_COMPUTE_BIT, &pass->set_layouts[set])) {
            snprintf(reason, reason_capacity, "vkCreateDescriptorSetLayout failed for compute set %d", set);
            return false;
        }
    }
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 3,
        .pSetLayouts = pass->set_layouts
    };
    if (vkCreatePipelineLayout(g_vk.dev, &layout_info, NULL, &pass->layout) != VK_SUCCESS) {
        snprintf(reason, reason_capacity, "vkCreatePipelineLayout failed for compute pass");
        return false;
    }
    VkPipelineShaderStageCreateInfo stage = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
        .module = pass->compute,
        .pName = info->compute_entry
    };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = stage,
        .layout = pass->layout
    };
    const VkResult result = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1,
                                                      &pipeline_info, NULL, &pass->pipeline);
    if (result != VK_SUCCESS) {
        snprintf(reason, reason_capacity, "vkCreateComputePipelines failed: %d", result);
        return false;
    }
    diag_log_detail("[shader][reshade][detail] compute pass ready technique=%s pass=%s entry=%s local_size=%ux%ux%u dispatch=%ux%ux%u samplers=%zu storage_images=%zu uniforms=%u\n",
                    pass->technique_name, pass->pass_name, info->compute_entry,
                    local_size[0], local_size[1], local_size[2],
                    pass->dispatch_x, pass->dispatch_y, pass->dispatch_z,
                    pass->sampler_count, pass->storage_binding_count,
                    pass->uses_uniforms ? 1u : 0u);
    return true;
}

static bool build_graphics_pass(const MhguReshadeFx *effect,
                                size_t technique_index, size_t pass_index,
                                const MhguReshadeFxPassInfo *info,
                                size_t texture_base, size_t texture_count,
                                size_t uniform_offset, size_t uniform_size,
                                ReshadePass *pass,
                                char *reason, size_t reason_capacity) {
    memset(pass, 0, sizeof *pass);
    for (size_t i = 0; i < MHGU_RESHADEFX_RENDER_TARGETS; ++i)
        pass->output_textures[i] = -1;
    pass->texture_base = texture_base;
    pass->texture_count = texture_count;
    pass->uniform_offset = uniform_offset;
    pass->uniform_size = uniform_size;
    MhguReshadeFxTechniqueInfo detail_technique = {0};
    (void)mhgu_reshade_fx_get_technique(effect, technique_index, &detail_technique);
    snprintf(pass->technique_name, sizeof pass->technique_name, "%s", detail_technique.name);
    snprintf(pass->pass_name, sizeof pass->pass_name, "%s", info->name);
    diag_log_detail("[shader][reshade][detail] pass metadata technique=%s technique_index=%zu pass=%s pass_index=%zu vertex=%s pixel=%s compute=%s topology=%u vertices=%u flags=%#x viewport=%ux%u dispatch_z=%u targets=%s masks=%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x sampler_bindings=%zu texture_bindings=%zu storage_bindings=%zu\n",
                    pass->technique_name, technique_index, pass->pass_name, pass_index,
                    info->vertex_entry, info->pixel_entry, info->compute_entry,
                    info->topology, info->num_vertices, info->flags,
                    info->viewport_width, info->viewport_height, info->viewport_dispatch_z,
                    info->render_targets[0][0] ? info->render_targets[0] : "BackBuffer",
                    info->render_target_write_mask[0], info->render_target_write_mask[1],
                    info->render_target_write_mask[2], info->render_target_write_mask[3],
                    info->render_target_write_mask[4], info->render_target_write_mask[5],
                    info->render_target_write_mask[6], info->render_target_write_mask[7],
                    mhgu_reshade_fx_pass_sampler_binding_count(effect, technique_index, pass_index),
                    mhgu_reshade_fx_pass_texture_binding_count(effect, technique_index, pass_index),
                    mhgu_reshade_fx_pass_storage_binding_count(effect, technique_index, pass_index));
    if (info->compute_entry[0]) {
        snprintf(reason, reason_capacity,
                 "compute pass '%s' requests entry point '%s'; this runtime build currently executes graphics passes only (conditional effects should select their graphics fallback)",
                 info->name, info->compute_entry);
        return false;
    }
    if (!info->vertex_entry[0] || !info->pixel_entry[0]) {
        snprintf(reason, reason_capacity, "graphics pass '%s' is missing a vertex or pixel entry point",
                 info->name);
        return false;
    }
    if (info->num_vertices != 3 || (info->topology != 4 && info->topology != 5)) {
        snprintf(reason, reason_capacity, "only three-vertex fullscreen triangle passes are supported");
        return false;
    }
    if (info->viewport_dispatch_z > 1) {
        snprintf(reason, reason_capacity, "custom dispatch dimensions are not supported");
        return false;
    }

    if (mhgu_reshade_fx_pass_storage_binding_count(effect, technique_index, pass_index) != 0) {
        snprintf(reason, reason_capacity, "storage image bindings require the storage/compute executor");
        return false;
    }
    for (size_t i = 0; i < MHGU_RESHADEFX_RENDER_TARGETS; ++i) {
        if (info->blend_enable[i] &&
            (info->source_color_blend_factor[i] > 9 ||
             info->dest_color_blend_factor[i] > 9 ||
             info->source_alpha_blend_factor[i] > 9 ||
             info->dest_alpha_blend_factor[i] > 9 ||
             info->color_blend_op[i] < 1 || info->color_blend_op[i] > 5 ||
             info->alpha_blend_op[i] < 1 || info->alpha_blend_op[i] > 5)) {
            snprintf(reason, reason_capacity,
                     "render-target slot %zu has an invalid blend factor or operation", i);
            return false;
        }
    }
    bool render_target_gap = false;
    for (size_t i = 0; i < MHGU_RESHADEFX_RENDER_TARGETS; ++i) {
        if (!info->render_targets[i][0]) {
            render_target_gap = true;
            continue;
        }
        if (render_target_gap) {
            snprintf(reason, reason_capacity,
                     "render-target slots must be contiguous from RenderTarget0 (gap before slot %zu)", i);
            return false;
        }
        if ((info->render_target_write_mask[i] & ~0x0Fu) != 0) {
            snprintf(reason, reason_capacity, "render-target slot %zu has invalid channel mask %#x",
                     i, info->render_target_write_mask[i]);
            return false;
        }
        int output = find_texture_index(info->render_targets[i], texture_base, texture_count);
        if (output < 0 || !g_reshade.textures[output].allocated ||
            !g_reshade.textures[output].info.render_target) {
            snprintf(reason, reason_capacity, "pass output slot %zu ('%s') is not an allocated render target",
                     i, info->render_targets[i]);
            return false;
        }
        for (uint32_t previous = 0; previous < pass->output_count; ++previous) {
            if (pass->output_textures[previous] == output) {
                snprintf(reason, reason_capacity, "pass binds render target '%s' to more than one output slot",
                         info->render_targets[i]);
                return false;
            }
        }
        pass->output_textures[pass->output_count++] = output;
    }
    if (pass->output_count == 0) {
        pass->output_count = 1;
        pass->output_textures[0] = -1; /* the ping-pong default backbuffer */
    }
    if (pass->output_count > g_vk.props.limits.maxColorAttachments) {
        snprintf(reason, reason_capacity,
                 "pass requests %u color attachments but this Vulkan device supports %u",
                 pass->output_count, g_vk.props.limits.maxColorAttachments);
        return false;
    }
    if (pass->output_count > 1) {
        VkPhysicalDeviceFeatures supported = {0};
        vkGetPhysicalDeviceFeatures(g_vk.phys, &supported);
        if (!supported.independentBlend) {
            for (uint32_t i = 1; i < pass->output_count; ++i) {
                const bool equal =
                    info->blend_enable[i] == info->blend_enable[0] &&
                    info->source_color_blend_factor[i] == info->source_color_blend_factor[0] &&
                    info->dest_color_blend_factor[i] == info->dest_color_blend_factor[0] &&
                    info->color_blend_op[i] == info->color_blend_op[0] &&
                    info->source_alpha_blend_factor[i] == info->source_alpha_blend_factor[0] &&
                    info->dest_alpha_blend_factor[i] == info->dest_alpha_blend_factor[0] &&
                    info->alpha_blend_op[i] == info->alpha_blend_op[0] &&
                    info->render_target_write_mask[i] == info->render_target_write_mask[0];
                if (!equal) {
                    snprintf(reason, reason_capacity,
                             "MRT attachment %u has different blend/write-mask state, but this Vulkan device lacks independentBlend",
                             i);
                    return false;
                }
            }
            diag_log_detail("[shader][reshade][detail] MRT uses identical blend/write-mask state because independentBlend is unavailable\n");
        }
    }
    pass->srgb_write = (info->flags & 4u) != 0;

    TexBackend *output_backend = pass->output_textures[0] >= 0
        ? &g_reshade.textures[pass->output_textures[0]].backend
        : &g_reshade.backbuffers[0].backend;
    for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index) {
        const int32_t texture_index = pass->output_textures[output_index];
        TexBackend *target = texture_index >= 0
            ? &g_reshade.textures[texture_index].backend
            : &g_reshade.backbuffers[0].backend;
        bool target_view_ok = true;
        const VkFormat target_view_format = view_format(target->format, pass->srgb_write, &target_view_ok);
        const char *target_name = texture_index >= 0
            ? g_reshade.textures[texture_index].info.unique_name : "BackBuffer";
        diag_log_detail("[shader][reshade][detail] output attachment technique=%s pass=%s slot=%u name=%s texture_index=%d extent=%ux%u image_format=%d view_format=%d view_ok=%u levels=%u srgb_write=%u blend=%u src_color=%u dst_color=%u color_op=%u src_alpha=%u dst_alpha=%u alpha_op=%u write_mask=%#x format_features=%#x\n",
                        pass->technique_name, pass->pass_name, output_index, target_name,
                        texture_index, target->width, target->height, target->format,
                        target_view_format, (unsigned)target_view_ok, target->levels,
                        (unsigned)pass->srgb_write, info->blend_enable[output_index],
                        info->source_color_blend_factor[output_index],
                        info->dest_color_blend_factor[output_index],
                        info->color_blend_op[output_index],
                        info->source_alpha_blend_factor[output_index],
                        info->dest_alpha_blend_factor[output_index],
                        info->alpha_blend_op[output_index],
                        info->render_target_write_mask[output_index],
                        vk_format_features(target_view_format));
    }
    pass->stencil_enable = (info->flags & 16u) != 0;
    pass->stencil_target_index = -1;
    if (pass->stencil_enable) {
        if (info->stencil_comparison_func > 7 || info->stencil_pass_op > 7 ||
            info->stencil_fail_op > 7 || info->stencil_depth_fail_op > 7) {
            snprintf(reason, reason_capacity, "pass contains an invalid stencil comparison/operation value");
            return false;
        }
        if (!get_stencil_target(output_backend->width, output_backend->height,
                                &pass->stencil_target_index, reason, reason_capacity))
            return false;
        pass->stencil_read_mask = info->stencil_read_mask & 0xFFu;
        pass->stencil_write_mask = info->stencil_write_mask & 0xFFu;
        pass->stencil_reference = info->stencil_reference & 0xFFu;
        pass->stencil_compare_op = reshade_stencil_compare(info->stencil_comparison_func);
        pass->stencil_pass_op = reshade_stencil_operation(info->stencil_pass_op);
        pass->stencil_fail_op = reshade_stencil_operation(info->stencil_fail_op);
        pass->stencil_depth_fail_op = reshade_stencil_operation(info->stencil_depth_fail_op);
        diag_log_detail("[shader][reshade][detail] stencil state technique=%s pass=%s target=%d compare=%u pass_op=%u fail_op=%u depth_fail_op=%u reference=%u read_mask=%#x write_mask=%#x\n",
                        pass->technique_name, pass->pass_name, pass->stencil_target_index,
                        info->stencil_comparison_func, info->stencil_pass_op,
                        info->stencil_fail_op, info->stencil_depth_fail_op,
                        pass->stencil_reference, pass->stencil_read_mask, pass->stencil_write_mask);
    }
    for (uint32_t i = 1; i < pass->output_count; ++i) {
        TexBackend *other = &g_reshade.textures[pass->output_textures[i]].backend;
        if (other->width != output_backend->width || other->height != output_backend->height) {
            snprintf(reason, reason_capacity,
                     "MRT attachments have mismatched dimensions: slot 0 is %ux%u, slot %u is %ux%u",
                     output_backend->width, output_backend->height, i, other->width, other->height);
            return false;
        }
    }
    const bool output_is_backbuffer =
        pass->output_count == 1 && pass->output_textures[0] < 0;
    if (!reshade_pass_viewport_matches(info->viewport_width, info->viewport_height,
                                       output_backend, output_is_backbuffer)) {
        snprintf(reason, reason_capacity,
                 "pass viewport dimensions do not match its selected output target at the active ReShade scale");
        return false;
    }

    pass->clear_output = (info->flags & 2u) != 0;
    pass->generate_mipmaps = (info->flags & 1u) != 0;
    if (pass->generate_mipmaps && pass->srgb_write) {
        for (uint32_t i = 0; i < pass->output_count; ++i) {
            const int32_t texture_index = pass->output_textures[i];
            if (texture_index >= 0 &&
                g_reshade.textures[texture_index].backend.levels > 1) {
                snprintf(reason, reason_capacity,
                         "sRGB output with mipmap generation is not supported for target '%s'",
                         info->render_targets[i]);
                return false;
            }
        }
    }
    if (pass->generate_mipmaps) {
        for (uint32_t i = 0; i < pass->output_count; ++i) {
            const int32_t texture_index = pass->output_textures[i];
            if (texture_index < 0) continue;
            TexBackend *target = &g_reshade.textures[texture_index].backend;
            if (target->levels <= 1) continue;
            VkFormatFeatureFlags features = vk_format_features(target->format);
            if (!(features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
                !(features & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
                snprintf(reason, reason_capacity,
                         "render target slot %u ('%s') cannot generate mipmaps on this GPU",
                         i, info->render_targets[i]);
                return false;
            }
        }
    }

    if (!build_pass_sampler_bindings(effect, technique_index, pass_index,
                                     texture_base, texture_count, pass,
                                     reason, reason_capacity))
        return false;

    char diagnostic[4096] = {0};
    uint32_t *vs_words = NULL, *fs_words = NULL;
    size_t vs_count = 0, fs_count = 0;
    if (!compile_entry_point(effect, info->vertex_entry, &pass->vertex,
                             &vs_words, &vs_count, diagnostic, sizeof diagnostic)) {
        snprintf(reason, reason_capacity, "vertex SPIR-V: %.3000s",
                 diagnostic[0] ? diagnostic : "compile/module creation failed");
        free(vs_words); free(fs_words);
        return false;
    }
    if (!compile_entry_point(effect, info->pixel_entry, &pass->fragment,
                             &fs_words, &fs_count, diagnostic, sizeof diagnostic)) {
        snprintf(reason, reason_capacity, "pixel SPIR-V: %.3000s",
                 diagnostic[0] ? diagnostic : "compile/module creation failed");
        free(vs_words); free(fs_words);
        return false;
    }

    VkBindingInfo bindings[RESHADE_MAX_BINDINGS];
    int binding_count = 0;
    bool reflected = add_reflected_bindings(bindings, &binding_count, vs_words, vs_count) &&
                     add_reflected_bindings(bindings, &binding_count, fs_words, fs_count);
    free(vs_words);
    free(fs_words);
    if (!reflected) {
        snprintf(reason, reason_capacity, "SPIR-V reflection found unsupported descriptor sets or resource types");
        return false;
    }

    /* Keep only pass-local sampled-image bindings. The compiler assigns unique,
       non-overlapping indices to module-global samplers not used by this entry point. */
    int kept_bindings = 0;
    for (int i = 0; i < binding_count; ++i) {
        bool keep = bindings[i].set == 0;
        if (bindings[i].set == 1) {
            for (size_t j = 0; j < pass->sampler_count; ++j)
                if (pass->samplers[j].binding == bindings[i].binding) { keep = true; break; }
        }
        if (keep) bindings[kept_bindings++] = bindings[i];
    }
    binding_count = kept_bindings;

    if (!reflected_image_dimensions_match(bindings, binding_count, pass, false,
                                          reason, reason_capacity))
        return false;
    size_t reflected_sampled = 0;
    for (int i = 0; i < binding_count; ++i)
        if (bindings[i].set == 1) reflected_sampled++;
    if (reflected_sampled != pass->sampler_count) {
        snprintf(reason, reason_capacity, "SPIR-V sampled-image binding count (%zu) differs from pass metadata (%zu)",
                 reflected_sampled, pass->sampler_count);
        return false;
    }

    pass->uses_uniforms = has_binding(bindings, binding_count, 0, 0);
    if (pass->uses_uniforms && !uniform_size) {
        snprintf(reason, reason_capacity, "SPIR-V uses a uniform block but this effect has no host uniform storage");
        return false;
    }
    if (pass->uses_uniforms && uniform_size > g_vk.props.limits.maxUniformBufferRange) {
        snprintf(reason, reason_capacity, "effect uniform block exceeds Vulkan maxUniformBufferRange");
        return false;
    }
    for (size_t i = 0; i < pass->sampler_count; ++i) {
        if (!has_binding(bindings, binding_count, 1, pass->samplers[i].binding)) {
            snprintf(reason, reason_capacity, "SPIR-V is missing sampled-image binding %u",
                     pass->samplers[i].binding);
            return false;
        }
        for (size_t j = 0; j < i; ++j)
            if (pass->samplers[j].binding == pass->samplers[i].binding) {
                snprintf(reason, reason_capacity, "duplicate sampled-image binding %u",
                         pass->samplers[i].binding);
                return false;
            }
    }

    for (int set = 0; set < 3; ++set) {
        if (!create_set_layout(bindings, binding_count, (uint32_t)set,
                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                               &pass->set_layouts[set])) {
            snprintf(reason, reason_capacity, "vkCreateDescriptorSetLayout failed for set %d", set);
            return false;
        }
    }
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 3,
        .pSetLayouts = pass->set_layouts
    };
    if (vkCreatePipelineLayout(g_vk.dev, &layout_info, NULL, &pass->layout) != VK_SUCCESS) {
        snprintf(reason, reason_capacity, "vkCreatePipelineLayout failed");
        return false;
    }

    VkFormat output_formats[MHGU_RESHADEFX_RENDER_TARGETS];
    for (uint32_t i = 0; i < pass->output_count; ++i) {
        const int32_t texture_index = pass->output_textures[i];
        TexBackend *target = texture_index >= 0
            ? &g_reshade.textures[texture_index].backend
            : &g_reshade.backbuffers[0].backend;
        bool view_ok = true;
        output_formats[i] = view_format(target->format, pass->srgb_write, &view_ok);
        if (!view_ok) {
            snprintf(reason, reason_capacity,
                     "sRGB output is unsupported for attachment %u format %d",
                     i, target->format);
            return false;
        }
        if (pass->srgb_write &&
            vk_usage_supported(output_formats[i], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) !=
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) {
            snprintf(reason, reason_capacity,
                     "Vulkan device does not support sRGB color-attachment usage for slot %u format %d",
                     i, output_formats[i]);
            return false;
        }
        if (info->blend_enable[i] &&
            !(vk_format_features(output_formats[i]) & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)) {
            snprintf(reason, reason_capacity,
                     "color attachment slot %u format %d does not support blending on this GPU",
                     i, output_formats[i]);
            return false;
        }
    }
    VkFormat depth_stencil_format = pass->stencil_enable
        ? g_reshade.stencil_targets[pass->stencil_target_index].format
        : VK_FORMAT_UNDEFINED;
    pass->render_pass = vk_render_pass(output_formats, pass->output_count,
                                       depth_stencil_format, 1);

    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = pass->vertex, .pName = info->vertex_entry},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = pass->fragment, .pName = info->pixel_entry}
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    pass->topology = info->topology == 5
        ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = pass->topology
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState blend_attachments[MHGU_RESHADEFX_RENDER_TARGETS] = {0};
    for (uint32_t i = 0; i < pass->output_count; ++i) {
        pass->blend_enable[i] = info->blend_enable[i];
        pass->source_color_blend_factor[i] = info->source_color_blend_factor[i];
        pass->dest_color_blend_factor[i] = info->dest_color_blend_factor[i];
        pass->color_blend_op[i] = info->color_blend_op[i];
        pass->source_alpha_blend_factor[i] = info->source_alpha_blend_factor[i];
        pass->dest_alpha_blend_factor[i] = info->dest_alpha_blend_factor[i];
        pass->alpha_blend_op[i] = info->alpha_blend_op[i];
        pass->color_write_mask[i] = info->render_target_write_mask[i];
        blend_attachments[i].blendEnable = info->blend_enable[i] ? VK_TRUE : VK_FALSE;
        blend_attachments[i].srcColorBlendFactor = reshade_blend_factor(info->source_color_blend_factor[i]);
        blend_attachments[i].dstColorBlendFactor = reshade_blend_factor(info->dest_color_blend_factor[i]);
        blend_attachments[i].colorBlendOp = reshade_blend_operation(info->color_blend_op[i]);
        blend_attachments[i].srcAlphaBlendFactor = reshade_blend_factor(info->source_alpha_blend_factor[i]);
        blend_attachments[i].dstAlphaBlendFactor = reshade_blend_factor(info->dest_alpha_blend_factor[i]);
        blend_attachments[i].alphaBlendOp = reshade_blend_operation(info->alpha_blend_op[i]);
        blend_attachments[i].colorWriteMask = info->render_target_write_mask[i] & 0x0F;
        if (info->blend_enable[i]) {
            diag_log_detail("[shader][reshade][detail] blend attachment=%u src_color=%u dst_color=%u color_op=%u src_alpha=%u dst_alpha=%u alpha_op=%u write_mask=%#x\n",
                            i, info->source_color_blend_factor[i], info->dest_color_blend_factor[i],
                            info->color_blend_op[i], info->source_alpha_blend_factor[i],
                            info->dest_alpha_blend_factor[i], info->alpha_blend_op[i],
                            info->render_target_write_mask[i]);
        }
    }
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = pass->output_count, .pAttachments = blend_attachments
    };
    VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = dynamic_states
    };
    VkStencilOpState stencil_state = {
        .failOp = pass->stencil_fail_op,
        .passOp = pass->stencil_pass_op,
        .depthFailOp = pass->stencil_depth_fail_op,
        .compareOp = pass->stencil_compare_op,
        .compareMask = pass->stencil_read_mask,
        .writeMask = pass->stencil_write_mask,
        .reference = pass->stencil_reference
    };
    VkPipelineDepthStencilStateCreateInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_FALSE,
        .depthWriteEnable = VK_FALSE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS,
        .stencilTestEnable = pass->stencil_enable ? VK_TRUE : VK_FALSE,
        .front = stencil_state,
        .back = stencil_state
    };
    VkGraphicsPipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vertex_input, .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport, .pRasterizationState = &raster,
        .pMultisampleState = &multisample, .pDepthStencilState = &depth_stencil,
        .pColorBlendState = &blend, .pDynamicState = &dynamic,
        .layout = pass->layout, .renderPass = pass->render_pass, .subpass = 0
    };
    VkResult result = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pipeline_info, NULL, &pass->pipeline);
    if (result != VK_SUCCESS) {
        snprintf(reason, reason_capacity, "vkCreateGraphicsPipelines failed: %d", result);
        return false;
    }
    pass->vertex_count = info->num_vertices;
    diag_log_detail("[shader][reshade][detail] pass ready technique=%s index=%zu pass=%s pass_index=%zu vertex=%s pixel=%s topology=%u vertices=%u output_count=%u first_output=%s clear=%u mipmaps=%u srgb_write=%u samplers=%zu uniforms=%u\n",
                    pass->technique_name, technique_index, pass->pass_name, pass_index,
                    info->vertex_entry, info->pixel_entry, info->topology, info->num_vertices,
                    pass->output_count,
                    info->render_targets[0][0] ? info->render_targets[0] : "BackBuffer",
                    (unsigned)pass->clear_output, (unsigned)pass->generate_mipmaps,
                    (unsigned)pass->srgb_write, pass->sampler_count,
                    pass->uses_uniforms ? 1u : 0u);
    return true;
}


static const char *reshade_effect_filename(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (!slash || (backslash && backslash > slash)) slash = backslash;
    return slash ? slash + 1 : path;
}

static bool reshade_is_mxao_effect(const char *path) {
    return same_text_ci(reshade_effect_filename(path), "MartysMods_MXAO.fx");
}

static bool reshade_mxao_has_manual_fov(
    const MhguReshadePresetPreprocessorDefinition *definitions,
    size_t definition_count) {
    for (size_t i = 0; definitions && i < definition_count; ++i) {
        const MhguReshadePresetPreprocessorDefinition *definition = &definitions[i];
        if (!strcmp(definition->name, "_MARTYSMODS_GLOBAL_FOV") &&
            (!definition->section[0] ||
             same_text_ci(definition->section, "MartysMods_MXAO.fx")))
            return true;
    }
    return false;
}

static bool reshade_effect_uses_automatic_mxao_fov(
    const char *effect_path,
    const MhguReshadePresetPreprocessorDefinition *definitions,
    size_t definition_count) {
    return reshade_is_mxao_effect(effect_path) &&
        !reshade_mxao_has_manual_fov(definitions, definition_count);
}

/* Exact vertical FOV emitted by camera_fovy; it already includes app FOV and Vert+. */
static float reshade_live_projection_fov(bool *used_fallback) {
    float degrees = config_last_projection_fovy_degrees();
    bool fallback = !isfinite(degrees) || degrees <= 1.0f || degrees >= 179.0f;
    if (fallback) degrees = 60.0f;
    degrees = floorf(degrees * 1000.0f + 0.5f) / 1000.0f;
    if (used_fallback) *used_fallback = fallback;
    return degrees;
}

/* Called once per backend_present before the single transient Vulkan uniform upload. */
static void reshade_update_framecount_uniforms(void) {
    if (!g_reshade.framecount_uniform_count) return;

    const uint64_t frame = g_reshade.frame_count;
    const uint32_t numeric_value = (uint32_t)(frame % UINT32_MAX);
    for (size_t i = 0; i < g_reshade.framecount_uniform_count; ++i) {
        const ReshadeFrameCountUniform *uniform = &g_reshade.framecount_uniforms[i];
        if (!g_reshade.uniform_data ||
            uniform->offset > g_reshade.uniform_size ||
            sizeof(uint32_t) > g_reshade.uniform_size - uniform->offset ||
            uniform->size != sizeof(uint32_t)) {
            diag_log_detail("[shader][reshade][detail] framecount update rejected name=%s offset=%u size=%u uniform_bytes=%zu reason=out-of-range-or-invalid-size\n",
                            uniform->name, uniform->offset, uniform->size, g_reshade.uniform_size);
            continue;
        }

        uint32_t value = numeric_value;
        switch (uniform->kind) {
        case MHGU_RESHADEFX_FRAMECOUNT_BOOL:
            value = (frame % 2u) == 0u ? 1u : 0u;
            break;
        case MHGU_RESHADEFX_FRAMECOUNT_INT:
        case MHGU_RESHADEFX_FRAMECOUNT_UINT:
            break;
        case MHGU_RESHADEFX_FRAMECOUNT_FLOAT: {
            const float float_value = (float)numeric_value;
            memcpy(g_reshade.uniform_data + uniform->offset, &float_value, sizeof(float_value));
            continue;
        }
        default:
            continue;
        }
        memcpy(g_reshade.uniform_data + uniform->offset, &value, sizeof(value));
    }

    if (frame == 0 || frame % 300u == 0u) {
        diag_log_detail("[shader][reshade][detail] framecount update frame=%llu uniforms=%zu bool_parity=even-is-true staging=cpu-shadow-before-transient-copy\n",
                        (unsigned long long)frame, g_reshade.framecount_uniform_count);
    }
    ++g_reshade.frame_count;
}

static bool compile_effect_runtime(const char *source_path, const char *root,
                                   TexBackend *input,
                                   const char *const *extra_include_paths,
                                   size_t extra_include_count,
                                   const char *const *extra_texture_paths,
                                   size_t extra_texture_count,
                                   const MhguReshadePresetParameter *preset_parameters,
                                   size_t preset_parameter_count,
                                   const MhguReshadePresetPreprocessorDefinition *preset_preprocessor_definitions,
                                   size_t preset_preprocessor_definition_count,
                                   float automatic_mxao_fov_degrees,
                                   bool automatic_mxao_fov_fallback,
                                   const char *const *selected_techniques,
                                   const uint32_t *selected_orders,
                                   size_t selected_count,
                                   char *reason, size_t reason_capacity) {
    const size_t passes_before = g_reshade.pass_count;
    const size_t framecount_uniforms_before = g_reshade.framecount_uniform_count;
    diag_log_detail("[shader][reshade][detail] FX compile begin source=%s input=%ux%u format=%d include_paths=%zu texture_paths=%zu preset_parameters=%zu selected_techniques=%zu compiler=vendored-ReShadeFX/Vulkan-SPIR-V preprocessor=__RESHADE__:60800 renderer/gpu/color environment supplied from Vulkan device\n",
                    source_path ? source_path : "", input ? input->width : 0,
                    input ? input->height : 0, input ? input->format : 0,
                    extra_include_count, extra_texture_count, preset_parameter_count, selected_count);
    char effect_directory[1600] = {0};
    const char *include_paths[MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS + 2];
    size_t include_count = 0;
    if (root && *root) include_paths[include_count++] = root;
    if (extra_include_count > MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS ||
        (extra_include_count && !extra_include_paths)) {
        snprintf(reason, reason_capacity, "preset has too many include search paths");
        return false;
    }
    if (extra_texture_count > MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS ||
        (extra_texture_count && !extra_texture_paths)) {
        snprintf(reason, reason_capacity, "preset has too many texture search paths");
        return false;
    }
    if (preset_parameter_count > MHGU_RESHADE_PRESET_MAX_PARAMETERS ||
        (preset_parameter_count && !preset_parameters)) {
        snprintf(reason, reason_capacity, "preset has too many runtime parameters");
        return false;
    }
    if (preset_preprocessor_definition_count > MHGU_RESHADE_PRESET_MAX_PREPROCESSOR_DEFINITIONS ||
        (preset_preprocessor_definition_count && !preset_preprocessor_definitions)) {
        snprintf(reason, reason_capacity, "preset has too many PreprocessorDefinitions entries");
        return false;
    }
    snprintf(effect_directory, sizeof effect_directory, "%s", source_path ? source_path : "");
    char *separator = strrchr(effect_directory, '/');
    char *back_separator = strrchr(effect_directory, '\\');
    if (!separator || (back_separator && back_separator > separator)) separator = back_separator;
    if (separator) {
        if (separator == effect_directory) separator[1] = '\0';
        else *separator = '\0';
        bool duplicate = false;
        for (size_t i = 0; i < include_count; ++i)
            if (strcmp(include_paths[i], effect_directory) == 0) { duplicate = true; break; }
        if (!duplicate) include_paths[include_count++] = effect_directory;
    }
    for (size_t i = 0; i < extra_include_count; ++i) {
        if (!extra_include_paths[i] || !*extra_include_paths[i]) continue;
        bool duplicate = false;
        for (size_t j = 0; j < include_count; ++j)
            if (strcmp(include_paths[j], extra_include_paths[i]) == 0) { duplicate = true; break; }
        if (!duplicate) {
            if (include_count >= sizeof(include_paths) / sizeof(include_paths[0])) {
                snprintf(reason, reason_capacity, "too many combined effect include search paths");
                return false;
            }
            include_paths[include_count++] = extra_include_paths[i];
        }
    }
    for (size_t i = 0; i < include_count; ++i)
        diag_log_detail("[shader][reshade][detail] FX include search path[%zu]=%s\n",
                        i, include_paths[i]);
    for (size_t i = 0; i < extra_texture_count; ++i)
        diag_log_detail("[shader][reshade][detail] FX texture search path[%zu]=%s\n",
                        i, extra_texture_paths[i]);
    MhguReshadeFxEnvironment environment = {
        .buffer_width = reshade_scale_dimension(input->width, g_reshade.target_scale_percent),
        .buffer_height = reshade_scale_dimension(input->height, g_reshade.target_scale_percent),
        .vendor_id = g_vk.props.vendorID,
        .device_id = g_vk.props.deviceID,
        .renderer_id = 0x20000u |
            (VK_VERSION_MAJOR(g_vk.props.apiVersion) << 12) |
            (VK_VERSION_MINOR(g_vk.props.apiVersion) << 8),
        .application_id = 0,
        .buffer_color_format = reshade_dxgi_format(input->format),
        .buffer_color_bit_depth = reshade_color_bit_depth(input->format),
        .buffer_color_space = reshade_color_space(g_vk.sc_color_space)
    };
    diag_log_detail("[shader][reshade][detail] FX environment renderer=%#x vendor=%#x device=%#x application=%#x buffer=%ux%u VkFormat=%d DXGI_FORMAT=%u bit_depth=%u color_space=%u\n",
                    environment.renderer_id, environment.vendor_id, environment.device_id,
                    environment.application_id, environment.buffer_width, environment.buffer_height,
                    input->format, environment.buffer_color_format,
                    environment.buffer_color_bit_depth, environment.buffer_color_space);
    MhguReshadeFxMacroDefinition *effective_macros = (MhguReshadeFxMacroDefinition *)calloc(
        preset_preprocessor_definition_count + 1, sizeof(MhguReshadeFxMacroDefinition));
    if (!effective_macros) {
        snprintf(reason, reason_capacity, "could not allocate effect preprocessor definitions");
        return false;
    }
    size_t effective_macro_count = 0;
    const char *effect_filename = reshade_effect_filename(source_path);
    bool macro_fov_defined = false;
    /* Per-effect definitions are inserted before root definitions, matching ReShade. */
    for (int scope = 0; scope < 2; ++scope) {
        for (size_t i = 0; i < preset_preprocessor_definition_count; ++i) {
            const MhguReshadePresetPreprocessorDefinition *definition =
                &preset_preprocessor_definitions[i];
            const bool applies = scope == 0
                ? definition->section[0] && same_text_ci(definition->section, effect_filename)
                : !definition->section[0];
            if (!applies) continue;
            bool duplicate = false;
            for (size_t j = 0; j < effective_macro_count; ++j)
                if (!strcmp(effective_macros[j].name, definition->name)) {
                    duplicate = true;
                    break;
                }
            if (duplicate) {
                diag_log_detail("[shader][reshade][detail] FX macro precedence source=%s name=%s scope=%s result=shadowed\n",
                                source_path, definition->name, scope == 0 ? "effect" : "root");
                continue;
            }
            effective_macros[effective_macro_count++] = (MhguReshadeFxMacroDefinition){
                definition->name, definition->value
            };
            if (!strcmp(definition->name, "_MARTYSMODS_GLOBAL_FOV"))
                macro_fov_defined = true;
            diag_log_detail("[shader][reshade][detail] FX macro resolved source=%s scope=%s name=%s value=%s origin=%s\n",
                            source_path, scope == 0 ? "effect" : "root",
                            definition->name, definition->value,
                            scope == 0 ? "Manual Override (effect)" : "Manual Override (root)");
        }
    }

    char automatic_fov_text[32] = {0};
    if (reshade_is_mxao_effect(source_path) && !macro_fov_defined) {
        if (!isfinite(automatic_mxao_fov_degrees) ||
            automatic_mxao_fov_degrees <= 1.0f || automatic_mxao_fov_degrees >= 179.0f)
            automatic_mxao_fov_degrees = 60.0f;
        snprintf(automatic_fov_text, sizeof automatic_fov_text, "%.3f",
                 automatic_mxao_fov_degrees);
        effective_macros[effective_macro_count++] = (MhguReshadeFxMacroDefinition){
            "_MARTYSMODS_GLOBAL_FOV", automatic_fov_text
        };
        diag_log_detail("[shader][reshade][detail] MXAO FOV macro source=%s degrees=%s compile=automatic\n",
                        automatic_mxao_fov_fallback ? "Fallback 60 degrees" : "Automatic projection FOV",
                        automatic_fov_text);
    } else if (reshade_is_mxao_effect(source_path) && macro_fov_defined) {
        for (size_t i = 0; i < effective_macro_count; ++i) {
            if (!strcmp(effective_macros[i].name, "_MARTYSMODS_GLOBAL_FOV")) {
                diag_log_detail("[shader][reshade][detail] MXAO FOV macro source=Manual Override value=%s\n",
                                effective_macros[i].value);
                break;
            }
        }
    }

    char diagnostic[4096] = {0};
    MhguReshadeFx *effect = mhgu_reshade_fx_compile_file(source_path, &environment,
                                                         include_paths, include_count,
                                                         effective_macros, effective_macro_count,
                                                         diagnostic, sizeof diagnostic);
    free(effective_macros);
    if (!effect) {
        snprintf(reason, reason_capacity, "FX compiler: %.3800s",
                 diagnostic[0] ? diagnostic : "unknown compiler error");
        diag_log_detail("[shader][reshade][detail] FX compile failed source=%s diagnostic=%s\n",
                        source_path ? source_path : "", reason);
        return false;
    }

    diag_log_detail("[shader][reshade][detail] FX parsed source=%s techniques=%zu textures=%zu uniforms=%zu entry_points=%zu\n",
                    source_path, mhgu_reshade_fx_technique_count(effect),
                    mhgu_reshade_fx_texture_count(effect), mhgu_reshade_fx_uniform_count(effect),
                    mhgu_reshade_fx_entry_point_count(effect));
    bool ok = false;
    size_t texture_base = 0, texture_count = 0;
    size_t uniform_offset = 0, local_uniform_size = 0;
    size_t technique_indices[2048];
    size_t technique_count = mhgu_reshade_fx_technique_count(effect);
    if (!technique_count || technique_count > 2048) {
        snprintf(reason, reason_capacity, "effect has no techniques or exceeds the 2048-technique safety limit");
        goto done;
    }
    if (selected_count > MHGU_RESHADE_PRESET_MAX_TECHNIQUES || (selected_count && !selected_techniques)) {
        snprintf(reason, reason_capacity, "preset technique selection exceeds the runtime limit");
        goto done;
    }

    size_t execute_count = selected_count ? selected_count : technique_count;
    size_t total_passes = 0;
    for (size_t selected = 0; selected < execute_count; ++selected) {
        size_t index = selected;
        if (selected_count) {
            bool found = false;
            for (size_t t = 0; t < technique_count; ++t) {
                MhguReshadeFxTechniqueInfo candidate = {0};
                if (!mhgu_reshade_fx_get_technique(effect, t, &candidate)) {
                    snprintf(reason, reason_capacity, "could not read technique %zu", t);
                    goto done;
                }
                if (same_text_ci(candidate.name, selected_techniques[selected])) {
                    index = t;
                    found = true;
                    break;
                }
            }
            if (!found) {
                snprintf(reason, reason_capacity, "preset technique '%s' is not present in %s",
                         selected_techniques[selected], source_path);
                goto done;
            }
        }
        for (size_t previous = 0; previous < selected; ++previous) {
            if (technique_indices[previous] == index) {
                snprintf(reason, reason_capacity, "preset contains duplicate technique '%s'",
                         selected_count ? selected_techniques[selected] : "<unknown>");
                goto done;
            }
        }
        technique_indices[selected] = index;
        MhguReshadeFxTechniqueInfo technique = {0};
        if (!mhgu_reshade_fx_get_technique(effect, index, &technique)) {
            snprintf(reason, reason_capacity, "could not read selected technique %zu", index);
            goto done;
        }
        if (technique.pass_count > RESHADE_MAX_PASSES - total_passes) {
            snprintf(reason, reason_capacity, "effect group exceeds the %u-pass runtime limit",
                     RESHADE_MAX_PASSES);
            goto done;
        }
        total_passes += technique.pass_count;
    }
    if (!total_passes) {
        snprintf(reason, reason_capacity, "selected techniques contain no executable passes");
        goto done;
    }

    if (mhgu_reshade_fx_copy_uniform_storage(effect, NULL, 0, &local_uniform_size) != 0 ||
        local_uniform_size > RESHADE_MAX_UNIFORM_BYTES ||
        local_uniform_size > g_vk.props.limits.maxUniformBufferRange) {
        snprintf(reason, reason_capacity, "effect uniform block is invalid or exceeds Vulkan limits");
        goto done;
    }
    if (local_uniform_size) {
        uint64_t alignment = g_vk.props.limits.minUniformBufferOffsetAlignment;
        if (alignment < 16) alignment = 16;
        if ((alignment & (alignment - 1)) != 0) {
            snprintf(reason, reason_capacity, "Vulkan reports a non-power-of-two uniform alignment");
            goto done;
        }
        size_t aligned = (size_t)(((uint64_t)g_reshade.uniform_size + alignment - 1) & ~(alignment - 1));
        if (aligned > RESHADE_MAX_UNIFORM_BYTES ||
            local_uniform_size > RESHADE_MAX_UNIFORM_BYTES - aligned) {
            snprintf(reason, reason_capacity, "combined preset uniform storage exceeds the 1 MB safety limit");
            goto done;
        }
        uint8_t *storage = (uint8_t *)realloc(g_reshade.uniform_data, aligned + local_uniform_size);
        if (!storage) {
            snprintf(reason, reason_capacity, "could not allocate combined preset uniform storage");
            goto done;
        }
        if (aligned > g_reshade.uniform_size)
            memset(storage + g_reshade.uniform_size, 0, aligned - g_reshade.uniform_size);
        if (mhgu_reshade_fx_copy_uniform_storage(effect, storage + aligned,
                                                 local_uniform_size, &local_uniform_size) != 0) {
            g_reshade.uniform_data = storage;
            snprintf(reason, reason_capacity, "could not copy initial effect uniform values");
            goto done;
        }

        for (size_t uniform_index = 0;
             uniform_index < mhgu_reshade_fx_uniform_count(effect);
             ++uniform_index) {
            MhguReshadeFxUniformInfo uniform_info = {0};
            if (!mhgu_reshade_fx_get_uniform(effect, uniform_index, &uniform_info)) {
                g_reshade.uniform_data = storage;
                snprintf(reason, reason_capacity, "could not inspect FX uniform %zu", uniform_index);
                goto done;
            }
            diag_log_detail("[shader][reshade][detail] uniform name=%s source=%s type=%d rows=%u columns=%u offset=%u size=%u annotation_count=%u\n",
                            uniform_info.name,
                            uniform_info.source[0] ? uniform_info.source : "<none>",
                            uniform_info.scalar_type, uniform_info.rows, uniform_info.columns,
                            uniform_info.offset, uniform_info.size, uniform_info.annotation_count);
            if (strcmp(uniform_info.source, "framecount") != 0) continue;
            if (uniform_info.frame_count_kind == MHGU_RESHADEFX_FRAMECOUNT_UNSUPPORTED) {
                diag_log_detail("[shader][reshade][detail] framecount uniform unsupported name=%s type=%d shape=%ux%u size=%u\n",
                                uniform_info.name, uniform_info.scalar_type,
                                uniform_info.rows, uniform_info.columns, uniform_info.size);
                continue;
            }
            if (uniform_info.offset > local_uniform_size ||
                uniform_info.size > local_uniform_size - uniform_info.offset ||
                uniform_info.offset > UINT32_MAX - aligned ||
                g_reshade.framecount_uniform_count >= RESHADE_MAX_FRAMECOUNT_UNIFORMS) {
                g_reshade.uniform_data = storage;
                snprintf(reason, reason_capacity,
                         "FRAMECOUNT uniform '%s' exceeds runtime metadata or storage limits",
                         uniform_info.name);
                goto done;
            }
            ReshadeFrameCountUniform *frame_uniform =
                &g_reshade.framecount_uniforms[g_reshade.framecount_uniform_count++];
            frame_uniform->offset = (uint32_t)(aligned + uniform_info.offset);
            frame_uniform->size = uniform_info.size;
            frame_uniform->kind = uniform_info.frame_count_kind;
            snprintf(frame_uniform->name, sizeof frame_uniform->name, "%s", uniform_info.name);
            diag_log_detail("[shader][reshade][detail] framecount uniform registered name=%s source=%s kind=%d local_offset=%u combined_offset=%u size=%u\n",
                            uniform_info.name, uniform_info.source, uniform_info.frame_count_kind,
                            uniform_info.offset, frame_uniform->offset, frame_uniform->size);
        }

        const char *effect_filename = strrchr(source_path, '/');
        const char *backslash = strrchr(source_path, '\\');
        if (!effect_filename || (backslash && backslash > effect_filename))
            effect_filename = backslash;
        effect_filename = effect_filename ? effect_filename + 1 : source_path;
        size_t applied_parameters = 0, ignored_parameters = 0;
        for (size_t i = 0; i < preset_parameter_count; ++i) {
            const MhguReshadePresetParameter *parameter = &preset_parameters[i];
            /* Classic presets store effect controls in [Effect.fx]; newer presets
               may store variable overrides globally in [VARIABLES]. */
            if (!same_text_ci(parameter->section, effect_filename) &&
                !same_text_ci(parameter->section, "VARIABLES"))
                continue;
            const int applied = mhgu_reshade_fx_apply_uniform_value(
                effect, parameter->name, parameter->value,
                storage + aligned, local_uniform_size);
            diag_log_detail("[shader][reshade][detail] parameter section=%s name=%s value=%s result=%s\n",
                            parameter->section, parameter->name, parameter->value,
                            applied == 0 ? "applied" : applied < 0 ? "invalid-default-kept" : "not-a-numeric-uniform");
            if (applied == 0) {
                ++applied_parameters;
            } else {
                ++ignored_parameters;
                if (applied < 0) {
                    diag_log_detail("[shader][reshade] preset parameter %s.%s has an invalid value '%s'; effect default retained\n",
                        parameter->section, parameter->name, parameter->value);
                }
            }
        }
        if (applied_parameters || ignored_parameters) {
            diag_log_detail("[shader][reshade] %s: applied %zu preset parameter(s), ignored %zu non-uniform/invalid value(s)\n",
                effect_filename, applied_parameters, ignored_parameters);
        }

        g_reshade.uniform_data = storage;
        uniform_offset = aligned;
        g_reshade.uniform_size = aligned + local_uniform_size;
    }

    if (!load_effect_textures(effect, input, source_path, root,
                              extra_texture_paths, extra_texture_count,
                              technique_indices, execute_count,
                              &texture_base, &texture_count, reason, reason_capacity))
        goto done;

    bool stencil_target_seen[2048][RESHADE_MAX_STENCIL_TARGETS] = {{false}};
    for (size_t selected = 0; selected < execute_count; ++selected) {
        const size_t t = technique_indices[selected];
        MhguReshadeFxTechniqueInfo technique = {0};
        if (!mhgu_reshade_fx_get_technique(effect, t, &technique)) {
            snprintf(reason, reason_capacity, "could not read selected technique %zu", t);
            goto done;
        }
        for (size_t p = 0; p < technique.pass_count; ++p) {
            if (g_reshade.pass_count >= RESHADE_MAX_PASSES) {
                snprintf(reason, reason_capacity, "preset exceeds the %u-pass runtime limit", RESHADE_MAX_PASSES);
                goto done;
            }
            MhguReshadeFxPassInfo pass_info = {0};
            if (!mhgu_reshade_fx_get_pass(effect, t, p, &pass_info)) {
                snprintf(reason, reason_capacity, "could not read pass %zu of technique '%s'", p, technique.name);
                goto done;
            }
            ReshadePass *runtime_pass = &g_reshade.passes[g_reshade.pass_count++];
            char pass_reason[4096] = {0};
            const bool pass_built = pass_info.compute_entry[0]
                ? build_compute_pass(effect, t, p, &pass_info,
                                     texture_base, texture_count,
                                     uniform_offset, local_uniform_size,
                                     runtime_pass, pass_reason, sizeof pass_reason)
                : build_graphics_pass(effect, t, p, &pass_info,
                                      texture_base, texture_count,
                                      uniform_offset, local_uniform_size,
                                      runtime_pass, pass_reason, sizeof pass_reason);
            if (!pass_built) {
                snprintf(reason, reason_capacity,
                         "technique '%s' pass %zu ('%s'): %.3500s",
                         technique.name, p, pass_info.name,
                         pass_reason[0] ? pass_reason : "unsupported pass configuration");
                goto done;
            }
            if (runtime_pass->stencil_enable) {
                const uint32_t stencil_index = (uint32_t)runtime_pass->stencil_target_index;
                if (stencil_index >= RESHADE_MAX_STENCIL_TARGETS) {
                    snprintf(reason, reason_capacity, "stencil target index is outside the runtime limit");
                    goto done;
                }
                if (!stencil_target_seen[t][stencil_index]) {
                    runtime_pass->stencil_clear_before = true;
                    stencil_target_seen[t][stencil_index] = true;
                }
            }
            runtime_pass->technique_order = selected_count
                ? (selected_orders ? selected_orders[selected] : (uint32_t)selected)
                : (uint32_t)t;
            runtime_pass->pass_order = (uint32_t)p;
        }
    }
    ok = true;

done:
    if (!ok) g_reshade.framecount_uniform_count = framecount_uniforms_before;
    if (ok) {
        size_t compute_passes_added = 0;
        for (size_t i = passes_before; i < g_reshade.pass_count; ++i)
            if (g_reshade.passes[i].is_compute) ++compute_passes_added;
        diag_log_detail("[shader][reshade][detail] FX compile complete source=%s added_passes=%zu added_compute_passes=%zu total_passes=%zu total_compute_passes=%zu textures=%zu target_bytes=%llu needs_depth=%u\n",
                        source_path, g_reshade.pass_count - passes_before, compute_passes_added,
                        g_reshade.pass_count, reshade_compute_pass_count(), g_reshade.texture_count,
                        (unsigned long long)g_reshade.estimated_target_bytes,
                        (unsigned)g_reshade.needs_depth);
    } else {
        diag_log_detail("[shader][reshade][detail] FX compile aborted source=%s reason=%s\n",
                        source_path ? source_path : "", reason && reason[0] ? reason : "unspecified");
    }
    mhgu_reshade_fx_destroy(effect);
    return ok;
}

void vk_reshade_poll(TexBackend *input) {
    if (!g_vk.dev || !input || !input->image) return;

    const char *home = getenv("MHGU_HOME");
    char root[1024], active_system[32] = {0}, kind[32] = {0};
    char effect_name[512] = {0}, preset_name[512] = {0}, format[32] = {0};
    int rn;
    if (home && *home)
        rn = snprintf(root, sizeof root, "%s/shaders", home);
    else
        rn = snprintf(root, sizeof root, "shaders");
    if (rn <= 0 || (size_t)rn >= sizeof root) return;

    (void)read_marker(root, "active_system.txt", active_system, sizeof active_system);
    (void)read_marker(root, "active_reshade_kind.txt", kind, sizeof kind);
    (void)read_marker(root, "reshade_active.txt", effect_name, sizeof effect_name);
    (void)read_marker(root, "active_preset.txt", preset_name, sizeof preset_name);
    if (!active_system[0]) {
        (void)read_marker(root, "format.txt", format, sizeof format);
        if (same_text_ci(format, "reshade")) strcpy(active_system, "reshade");
        else strcpy(active_system, "builtin");
    }
    if (!kind[0]) strcpy(kind, effect_name[0] ? "effect" : preset_name[0] ? "preset" : "");

    char relative[512] = {0}, source_path[1600] = {0};
    char preset_relative[512] = {0}, preset_path[1600] = {0};
    struct stat effect_stat = {0}, preset_stat = {0};
    bool valid_effect = same_text_ci(active_system, "reshade") &&
                        same_text_ci(kind, "effect") &&
                        safe_fx_relative(effect_name, relative, sizeof relative);
    bool valid_preset = same_text_ci(active_system, "reshade") &&
                        same_text_ci(kind, "preset") &&
                        safe_ini_relative(preset_name, preset_relative, sizeof preset_relative);
    bool source_ok = false, preset_ok = false;
    if (valid_effect) {
        int n = snprintf(source_path, sizeof source_path, "%s/%s", root, relative);
        source_ok = n > 0 && (size_t)n < sizeof source_path &&
                    stat(source_path, &effect_stat) == 0 && effect_stat.st_size > 0 &&
                    (uint64_t)effect_stat.st_size <= RESHADE_MAX_EFFECT_BYTES;
    }
    if (valid_preset) {
        int n = snprintf(preset_path, sizeof preset_path, "%s/presets/%s", root, preset_relative);
        preset_ok = n > 0 && (size_t)n < sizeof preset_path &&
                    stat(preset_path, &preset_stat) == 0 && preset_stat.st_size > 0 &&
                    (uint64_t)preset_stat.st_size <= (4u << 20);
    }

    bool hdr_output = vk_window_hdr();
    bool framegen_output = vk_framegen_enabled();
    uint64_t key = 14695981039346656037ull;
    key = reshade_hash_string(key, active_system);
    key = reshade_hash_string(key, kind);
    key = reshade_hash_string(key, effect_name);
    key = reshade_hash_string(key, preset_name);
    key = reshade_hash_string(key, relative);
    key = reshade_hash_string(key, preset_relative);
    key = reshade_hash_bytes(key, &input->width, sizeof input->width);
    key = reshade_hash_bytes(key, &input->height, sizeof input->height);
    key = reshade_hash_bytes(key, &input->format, sizeof input->format);
    key = reshade_hash_bytes(key, &hdr_output, sizeof hdr_output);
    key = reshade_hash_bytes(key, &framegen_output, sizeof framegen_output);
    key = reshade_hash_bytes(key, &source_ok, sizeof source_ok);
    key = reshade_hash_bytes(key, &preset_ok, sizeof preset_ok);
    if (source_ok) {
        key = reshade_hash_bytes(key, &effect_stat.st_size, sizeof effect_stat.st_size);
        key = reshade_hash_bytes(key, &effect_stat.st_mtime, sizeof effect_stat.st_mtime);
        key = reshade_hash_bytes(key, &effect_stat.st_ctime, sizeof effect_stat.st_ctime);
        key = reshade_hash_bytes(key, &effect_stat.st_ino, sizeof effect_stat.st_ino);
    }
    if (preset_ok) {
        key = reshade_hash_bytes(key, &preset_stat.st_size, sizeof preset_stat.st_size);
        key = reshade_hash_bytes(key, &preset_stat.st_mtime, sizeof preset_stat.st_mtime);
        key = reshade_hash_bytes(key, &preset_stat.st_ctime, sizeof preset_stat.st_ctime);
        key = reshade_hash_bytes(key, &preset_stat.st_ino, sizeof preset_stat.st_ino);
    }

    static MhguReshadePresetTechnique preset_item_storage[MHGU_RESHADE_PRESET_MAX_TECHNIQUES];
    static char preset_search_path_storage[MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS][MHGU_RESHADE_PRESET_PATH_MAX];
    static char preset_texture_path_storage[MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS][MHGU_RESHADE_PRESET_PATH_MAX];
    static MhguReshadePresetParameter preset_parameter_storage[MHGU_RESHADE_PRESET_MAX_PARAMETERS];
    static MhguReshadePresetPreprocessorDefinition preset_preprocessor_definition_storage[
        MHGU_RESHADE_PRESET_MAX_PREPROCESSOR_DEFINITIONS];
    static uint64_t preset_cache_generation = 0;
    MhguReshadePresetTechnique *preset_items = preset_item_storage;
    char (*preset_search_paths)[MHGU_RESHADE_PRESET_PATH_MAX] = preset_search_path_storage;
    char (*preset_texture_paths)[MHGU_RESHADE_PRESET_PATH_MAX] = preset_texture_path_storage;
    const char *preset_search_path_ptrs[MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS];
    const char *preset_texture_path_ptrs[MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS];
    size_t preset_count = 0, preset_search_path_count = 0, preset_texture_path_count = 0;
    size_t preset_parameter_count = 0, preset_preprocessor_definition_count = 0;
    char preset_error[2048] = {0};
    int preset_result = 0;
    if (valid_preset && preset_ok) {
        preset_result = mhgu_reshade_preset_resolve_runtime(
            preset_path, root, preset_items, MHGU_RESHADE_PRESET_MAX_TECHNIQUES,
            &preset_count, preset_search_paths, MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS,
            &preset_search_path_count,
            preset_texture_paths, MHGU_RESHADE_PRESET_MAX_SEARCH_PATHS,
            &preset_texture_path_count,
            preset_parameter_storage, MHGU_RESHADE_PRESET_MAX_PARAMETERS,
            &preset_parameter_count,
            preset_preprocessor_definition_storage,
            MHGU_RESHADE_PRESET_MAX_PREPROCESSOR_DEFINITIONS,
            &preset_preprocessor_definition_count, &preset_cache_generation,
            preset_error, sizeof preset_error);
        for (size_t i = 0; i < preset_search_path_count; ++i)
            preset_search_path_ptrs[i] = preset_search_paths[i];
        for (size_t i = 0; i < preset_texture_path_count; ++i)
            preset_texture_path_ptrs[i] = preset_texture_paths[i];

        key = reshade_hash_bytes(key, &preset_cache_generation, sizeof preset_cache_generation);
        if (preset_result <= 0)
            key = reshade_hash_string(key, preset_error);
    }

    bool automatic_mxao_fov_fallback = false;
    bool use_automatic_mxao_fov = false;
    if (valid_effect && source_ok) {
        use_automatic_mxao_fov = reshade_effect_uses_automatic_mxao_fov(source_path, NULL, 0);
    } else if (valid_preset && preset_result > 0) {
        for (size_t i = 0; i < preset_count; ++i) {
            if (reshade_effect_uses_automatic_mxao_fov(
                    preset_items[i].effect_path,
                    preset_preprocessor_definition_storage,
                    preset_preprocessor_definition_count)) {
                use_automatic_mxao_fov = true;
                break;
            }
        }
    }
    float automatic_mxao_fov_degrees = 0.0f;
    if (use_automatic_mxao_fov) {
        automatic_mxao_fov_degrees = reshade_live_projection_fov(&automatic_mxao_fov_fallback);
        char fov_key[32] = {0};
        snprintf(fov_key, sizeof fov_key, "%.3f", automatic_mxao_fov_degrees);
        key = reshade_hash_string(key, fov_key);
    }

    /* Keep the base preset/effect key separate from external-image metadata. When a
       changed LUT triggers recompilation, the new runtime must hash its own sources once,
       not append the same file metadata twice and rebuild every frame. */
    const uint64_t base_key = key;
    key = reshade_hash_external_texture_files(key);

    uint32_t requested_target_scale = 100u;
    if (g_reshade_memory_retry_pending) {
        if (vk_frame_counter() <= g_reshade_memory_retry_frame)
            return;
        vk_wait_seq(g_reshade_memory_retry_submission);
        vk_collect_dead();
        if (g_reshade_memory_retry_base_key == base_key) {
            requested_target_scale = g_reshade_memory_retry_scale;
            diag_log_detail("[shader][reshade] reclaimed previous attempt resources; retrying preset at %u%% internal scale\n",
                requested_target_scale);
        } else {
            diag_log_detail("[shader][reshade] cancelled pending memory retry because the selected preset/renderer changed\n");
        }
        g_reshade_memory_retry_pending = false;
        g_reshade_memory_retry_base_key = 0;
        g_reshade_memory_retry_frame = 0;
        g_reshade_memory_retry_submission = 0;
        g_reshade_memory_retry_scale = 0;
        g_reshade.key_valid = false;
    }

    static bool detailed_was_enabled;
    const bool detailed_now = diag_detailed_log_enabled();
    const bool detailed_started = detailed_now && !detailed_was_enabled;
    detailed_was_enabled = detailed_now;
    if (detailed_started) {
        diag_log_detail("[shader][reshade][detail] snapshot renderer=%s kind=%s effect=%s preset=%s runtime_ready=%u passes=%zu textures=%zu needs_depth=%u input=%ux%u format=%d\n",
                        active_system, kind, relative, preset_relative, (unsigned)g_reshade.ready,
                        g_reshade.pass_count, g_reshade.texture_count, (unsigned)g_reshade.needs_depth,
                        input->width, input->height, input->format);
        for (size_t i = 0; i < g_reshade.texture_count; ++i) {
            const ReshadeTexture *texture = &g_reshade.textures[i];
            diag_log_detail("[shader][reshade][detail] snapshot texture[%zu] name=%s unique=%s semantic=%s source=%s resolved=%s size=%ux%u vk_format=%d render_target=%u external=%u scene_depth=%u bytes=%llu\n",
                            i, texture->info.name, texture->info.unique_name, texture->info.semantic,
                            texture->info.source, texture->source_path, texture->backend.width,
                            texture->backend.height, texture->backend.format,
                            texture->info.render_target, (unsigned)texture->external,
                            (unsigned)texture->scene_depth,
                            (unsigned long long)texture->source_file_size);
        }
        for (size_t i = 0; i < g_reshade.pass_count; ++i) {
            const ReshadePass *pass = &g_reshade.passes[i];
            diag_log_detail("[shader][reshade][detail] snapshot pass[%zu] technique=%s technique_order=%u pass=%s pass_order=%u type=%s dispatch=%ux%ux%u output_count=%u first_output_texture=%d storage_images=%zu srgb_write=%u stencil=%u samplers=%zu uniform_bytes=%zu topology=%d vertices=%u\n",
                            i, pass->technique_name, pass->technique_order,
                            pass->pass_name, pass->pass_order,
                            pass->is_compute ? "compute" : "graphics",
                            pass->dispatch_x, pass->dispatch_y, pass->dispatch_z,
                            pass->output_count, pass->output_textures[0], pass->storage_binding_count,
                            (unsigned)pass->srgb_write, (unsigned)pass->stencil_enable,
                            pass->sampler_count, pass->uniform_size, pass->topology, pass->vertex_count);
            for (size_t j = 0; j < pass->storage_binding_count; ++j) {
                const ReshadeStorageBinding *storage = &pass->storage_bindings[j];
                const ReshadeTexture *texture = &g_reshade.textures[storage->texture_index];
                diag_log_detail("[shader][reshade][detail] snapshot pass[%zu] storage[%zu] binding=%u texture=%s mip=%u extent=%ux%u vk_format=%d\n",
                                i, j, storage->binding, texture->info.unique_name, storage->level,
                                texture->backend.width, texture->backend.height, texture->backend.format);
            }
            for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index)
                diag_log_detail("[shader][reshade][detail] snapshot pass[%zu] output[%u]=%d blend=%u src_color=%u dst_color=%u color_op=%u src_alpha=%u dst_alpha=%u alpha_op=%u write_mask=%#x\n",
                                i, output_index, pass->output_textures[output_index],
                                pass->blend_enable[output_index],
                                pass->source_color_blend_factor[output_index],
                                pass->dest_color_blend_factor[output_index],
                                pass->color_blend_op[output_index],
                                pass->source_alpha_blend_factor[output_index],
                                pass->dest_alpha_blend_factor[output_index],
                                pass->alpha_blend_op[output_index],
                                pass->color_write_mask[output_index]);
            for (size_t j = 0; j < pass->sampler_count; ++j) {
                const ReshadeSampler *sampler = &pass->samplers[j];
                diag_log_detail("[shader][reshade][detail] snapshot pass[%zu] sampler[%zu] binding=%u texture_index=%d scene_depth=%u srgb=%u filter=%#x linear_requested=%u nearest_fallback=%u anisotropy_requested=%u anisotropy_active=%u filter_fallback_active=%u\n",
                                i, j, sampler->binding, sampler->texture_index,
                                (unsigned)sampler->scene_depth, (unsigned)sampler->srgb,
                                sampler->filter, (unsigned)sampler->linear_filter_requested,
                                (unsigned)(sampler->nearest_sampler != VK_NULL_HANDLE),
                                (unsigned)sampler->anisotropy_requested,
                                (unsigned)(sampler->anisotropy_active && !sampler->filter_fallback_active),
                                (unsigned)sampler->filter_fallback_active);
            }
        }
    }

    const bool runtime_changed = !g_reshade.key_valid || g_reshade.key != key;
    if ((detailed_started || runtime_changed) && valid_preset && preset_ok) {
        diag_log_detail("[shader][reshade][detail] preset resolution path=%s result=%d enabled_techniques=%zu effect_search_paths=%zu texture_search_paths=%zu parameters=%zu generation=%llu error=%s\n",
                        preset_relative, preset_result, preset_count, preset_search_path_count,
                        preset_texture_path_count, preset_parameter_count,
                        (unsigned long long)preset_cache_generation,
                        preset_error[0] ? preset_error : "none");
        for (size_t i = 0; i < preset_search_path_count; ++i)
            diag_log_detail("[shader][reshade][detail] preset EffectSearchPaths[%zu]=%s\n",
                            i, preset_search_paths[i]);
        for (size_t i = 0; i < preset_texture_path_count; ++i)
            diag_log_detail("[shader][reshade][detail] preset TextureSearchPaths[%zu]=%s\n",
                            i, preset_texture_paths[i]);
        for (size_t i = 0; i < preset_count; ++i)
            diag_log_detail("[shader][reshade][detail] preset technique[%zu]=%s effect=%s\n",
                            i, preset_items[i].technique_name, preset_items[i].effect_path);
        for (size_t i = 0; i < preset_parameter_count; ++i) {
            const MhguReshadePresetParameter *parameter = &preset_parameter_storage[i];
            diag_log_detail("[shader][reshade][detail] preset value section=%s name=%s value=%s\n",
                            parameter->section, parameter->name, parameter->value);
        }
        for (size_t i = 0; i < preset_preprocessor_definition_count; ++i) {
            const MhguReshadePresetPreprocessorDefinition *definition =
                &preset_preprocessor_definition_storage[i];
            diag_log_detail("[shader][reshade][detail] preset preprocessor section=%s name=%s value=%s\n",
                            definition->section[0] ? definition->section : "<root>",
                            definition->name, definition->value);
        }
        if (use_automatic_mxao_fov) {
            diag_log_detail("[shader][reshade][detail] MXAO FOV compile key degrees=%.3f source=%s\n",
                            automatic_mxao_fov_degrees,
                            automatic_mxao_fov_fallback ? "Fallback 60 degrees" : "Automatic projection FOV");
        }
    }

    if (g_reshade.key_valid && g_reshade.key == key) {
        return;
    }

    diag_log_detail("[shader][reshade][detail] selection changed renderer=%s kind=%s effect=%s effect_valid=%u effect_bytes=%lld preset=%s preset_valid=%u preset_bytes=%lld input=%ux%u format=%d hdr=%u frame_generation=%u\n",
                    active_system, kind, relative, (unsigned)source_ok,
                    (long long)(source_ok ? effect_stat.st_size : 0),
                    preset_relative, (unsigned)preset_ok, (long long)(preset_ok ? preset_stat.st_size : 0),
                    input->width, input->height, input->format,
                    (unsigned)hdr_output, (unsigned)framegen_output);

    bool had_runtime = g_reshade.ready || g_reshade.pass_count || g_reshade.uniform_size ||
                       g_reshade.backbuffers[0].allocated || g_reshade.backbuffers[1].allocated ||
                       g_reshade.texture_count;
    reshade_release(had_runtime);
    g_reshade.key = base_key;
    g_reshade.key_valid = true;
    g_reshade.input_width = input->width;
    g_reshade.input_height = input->height;
    g_reshade.target_scale_percent = requested_target_scale;

    if (!same_text_ci(active_system, "reshade")) {
        diag_log_detail("[shader][reshade][detail] renderer inactive; ReShade runtime resources released\n");
        return;
    }
    if (hdr_output) {
        diag_log_detail("[shader][reshade] HDR10 presentation is not supported by this FX executor; keeping stock HDR output\n");
        diag_log_detail("[shader][reshade][detail] fallback reason=HDR10 presentation is not supported by the current FX executor\n");
        return;
    }
    if (framegen_output) {
        diag_log_detail("[shader][reshade] frame generation is enabled; keeping stock presentation\n");
        diag_log_detail("[shader][reshade][detail] fallback reason=frame generation is enabled\n");
        return;
    }

    char reason[4096] = {0};
    if (same_text_ci(kind, "preset")) {
        if (!valid_preset || !preset_ok || preset_result <= 0 || !preset_count) {
            diag_log_detail("[shader][reshade] preset '%s' could not be resolved: %s; keeping stock image\n",
                preset_name, preset_error[0] ? preset_error : "missing or invalid .ini file");
            diag_log_detail("[shader][reshade][detail] preset fallback name=%s valid_name=%u file_ok=%u resolver_result=%d enabled_techniques=%zu reason=%s\n",
                            preset_name, (unsigned)valid_preset, (unsigned)preset_ok,
                            preset_result, preset_count,
                            preset_error[0] ? preset_error : "missing or invalid preset");
            return;
        }

        bool preset_compile_ok = true;
        size_t loaded_techniques = 0;
        size_t skipped_techniques = 0;
        bool stop_after_memory_pressure = false;
        bool compiled_effects[MHGU_RESHADE_PRESET_MAX_TECHNIQUES] = {0};
        for (size_t first = 0; first < preset_count; ++first) {
            if (compiled_effects[first]) continue;
            const char *selected_names[MHGU_RESHADE_PRESET_MAX_TECHNIQUES];
            uint32_t selected_orders[MHGU_RESHADE_PRESET_MAX_TECHNIQUES];
            size_t selected_count = 0;
            for (size_t i = first; i < preset_count; ++i) {
                if (!compiled_effects[i] &&
                    strcmp(preset_items[first].effect_path, preset_items[i].effect_path) == 0) {
                    compiled_effects[i] = true;
                    selected_names[selected_count] = preset_items[i].technique_name;
                    selected_orders[selected_count] = (uint32_t)i;
                    ++selected_count;
                }
            }

            const size_t group_passes_before = g_reshade.pass_count;
            const size_t group_textures_before = g_reshade.texture_count;
            const size_t group_stencil_before = g_reshade.stencil_target_count;
            const size_t group_uniform_before = g_reshade.uniform_size;
            const uint64_t group_bytes_before = g_reshade.estimated_target_bytes;
            char group_reason[4096] = {0};
            struct stat st = {0};
            bool group_ok = false;
            if (stat(preset_items[first].effect_path, &st) != 0 || st.st_size <= 0 ||
                (uint64_t)st.st_size > RESHADE_MAX_EFFECT_BYTES) {
                snprintf(group_reason, sizeof group_reason,
                         "effect file is missing or exceeds the %u MB limit",
                         (unsigned)(RESHADE_MAX_EFFECT_BYTES >> 20));
            } else {
                group_ok = compile_effect_runtime(
                    preset_items[first].effect_path, root, input,
                    preset_search_path_ptrs, preset_search_path_count,
                    preset_texture_path_ptrs, preset_texture_path_count,
                    preset_parameter_storage, preset_parameter_count,
                    preset_preprocessor_definition_storage,
                    preset_preprocessor_definition_count,
                    automatic_mxao_fov_degrees, automatic_mxao_fov_fallback,
                    selected_names, selected_orders, selected_count,
                    group_reason, sizeof group_reason);
            }

            if (group_ok) {
                loaded_techniques += selected_count;
                continue;
            }

            /* The file-level compile is transactional. If any technique in the group
               fails, release only this group's partial Vulkan resources and isolate
               its techniques one at a time. Successful techniques from other files
               remain live and retain their original TechniqueSorting order. */
            reshade_rollback_to(group_passes_before, group_textures_before,
                                group_stencil_before, group_uniform_before,
                                group_bytes_before);
            if (reshade_memory_pressure_failure(group_reason)) {
                skipped_techniques += selected_count;
                for (size_t i = first + 1; i < preset_count; ++i)
                    if (!compiled_effects[i]) ++skipped_techniques;
                snprintf(reason, sizeof reason, "%s", group_reason);
                diag_log_detail("[shader][reshade] memory budget reached while compiling '%s'; retaining %zu loaded technique(s) and stopping further allocations this frame\n",
                    preset_items[first].effect_path, loaded_techniques);
                diag_log_detail("[shader][reshade][detail] memory stop source=%s reason=%s loaded_techniques=%zu skipped_techniques=%zu\n",
                                preset_items[first].effect_path, group_reason,
                                loaded_techniques, skipped_techniques);
                stop_after_memory_pressure = true;
                break;
            }

            diag_log_detail("[shader][reshade] effect group '%s' could not compile as a unit; isolating %zu technique(s): %s\n",
                preset_items[first].effect_path, selected_count,
                group_reason[0] ? group_reason : "unsupported effect group");
            diag_log_detail("[shader][reshade][detail] effect group rollback source=%s techniques=%zu reason=%s\n",
                            preset_items[first].effect_path, selected_count,
                            group_reason[0] ? group_reason : "unsupported effect group");

            for (size_t selected = 0; selected < selected_count; ++selected) {
                const size_t pass_before = g_reshade.pass_count;
                const size_t texture_before = g_reshade.texture_count;
                const size_t stencil_before = g_reshade.stencil_target_count;
                const size_t uniform_before = g_reshade.uniform_size;
                const uint64_t bytes_before = g_reshade.estimated_target_bytes;
                char technique_reason[4096] = {0};
                struct stat technique_stat = {0};
                bool technique_ok = false;
                if (stat(preset_items[first].effect_path, &technique_stat) != 0 ||
                    technique_stat.st_size <= 0 ||
                    (uint64_t)technique_stat.st_size > RESHADE_MAX_EFFECT_BYTES) {
                    snprintf(technique_reason, sizeof technique_reason,
                             "effect file is missing or exceeds the %u MB limit",
                             (unsigned)(RESHADE_MAX_EFFECT_BYTES >> 20));
                } else {
                    technique_ok = compile_effect_runtime(
                        preset_items[first].effect_path, root, input,
                        preset_search_path_ptrs, preset_search_path_count,
                        preset_texture_path_ptrs, preset_texture_path_count,
                        preset_parameter_storage, preset_parameter_count,
                        preset_preprocessor_definition_storage,
                        preset_preprocessor_definition_count,
                        automatic_mxao_fov_degrees, automatic_mxao_fov_fallback,
                        &selected_names[selected], &selected_orders[selected], 1,
                        technique_reason, sizeof technique_reason);
                }

                if (technique_ok) {
                    ++loaded_techniques;
                    diag_log_detail("[shader][reshade][detail] technique accepted name=%s order=%u source=%s\n",
                                    selected_names[selected], selected_orders[selected],
                                    preset_items[first].effect_path);
                } else {
                    reshade_rollback_to(pass_before, texture_before, stencil_before,
                                        uniform_before, bytes_before);
                    ++skipped_techniques;
                    snprintf(reason, sizeof reason, "%s",
                             technique_reason[0] ? technique_reason : "unsupported technique");
                    diag_log_detail("[shader][reshade] skipped technique '%s': %s\n",
                        selected_names[selected], reason);
                    diag_log_detail("[shader][reshade][detail] technique skipped name=%s order=%u source=%s reason=%s\n",
                                    selected_names[selected], selected_orders[selected],
                                    preset_items[first].effect_path, reason);
                    if (reshade_memory_pressure_failure(technique_reason)) {
                        const size_t remaining_in_group = selected_count - selected - 1;
                        skipped_techniques += remaining_in_group;
                        for (size_t i = first + 1; i < preset_count; ++i)
                            if (!compiled_effects[i]) ++skipped_techniques;
                        diag_log_detail("[shader][reshade] memory budget reached; keeping earlier techniques and stopping further allocations this frame\n");
                        diag_log_detail("[shader][reshade][detail] memory stop after technique=%s remaining_in_group=%zu loaded_techniques=%zu skipped_techniques=%zu\n",
                                        selected_names[selected], remaining_in_group,
                                        loaded_techniques, skipped_techniques);
                        stop_after_memory_pressure = true;
                        break;
                    }
                }
            }
            if (stop_after_memory_pressure) break;
        }

        reshade_refresh_depth_requirement();
        if (!g_reshade.pass_count) {
            preset_compile_ok = false;
            if (!reason[0])
                snprintf(reason, sizeof reason,
                         "no enabled technique could be compiled within the available Vulkan resource budget");
        }

        if (g_reshade.pass_count) {
            /* TechniqueSorting can interleave techniques from multiple .fx files.
               Compile each file once where possible, then restore the exact INI order. */
            for (size_t i = 1; i < g_reshade.pass_count; ++i) {
                ReshadePass pass = g_reshade.passes[i];
                size_t j = i;
                while (j > 0) {
                    const ReshadePass *previous = &g_reshade.passes[j - 1];
                    if (previous->technique_order < pass.technique_order ||
                        (previous->technique_order == pass.technique_order &&
                         previous->pass_order <= pass.pass_order))
                        break;
                    g_reshade.passes[j] = g_reshade.passes[j - 1];
                    --j;
                }
                g_reshade.passes[j] = pass;
            }
        }
        if (!preset_compile_ok) {
            diag_log_detail("[shader][reshade] preset '%s' failed: %s; using stock presentation\n",
                preset_name, reason[0] ? reason : "unsupported enabled technique");
            diag_log_detail("[shader][reshade][detail] preset compile failed name=%s reason=%s passes_before_release=%zu textures_before_release=%zu\n",
                            preset_name, reason[0] ? reason : "unsupported enabled technique",
                            g_reshade.pass_count, g_reshade.texture_count);
            const uint32_t next_scale = reshade_memory_pressure_failure(reason)
                ? reshade_next_target_scale(g_reshade.target_scale_percent) : 0u;
            if (next_scale) {
                g_reshade_memory_retry_pending = true;
                g_reshade_memory_retry_base_key = base_key;
                g_reshade_memory_retry_frame = vk_frame_counter();
                g_reshade_memory_retry_submission = vk_pending_seq();
                g_reshade_memory_retry_scale = next_scale;
                diag_log_detail("[shader][reshade] memory retry scheduled after current frame: %u%% internal scale; waiting for submission %llu to retire\n",
                    next_scale, (unsigned long long)g_reshade_memory_retry_submission);
            } else {
                g_reshade_memory_retry_pending = false;
            }
            reshade_release(false);
            g_reshade.key = base_key;
            g_reshade.key_valid = true;
            return;
        }

        g_reshade_memory_retry_pending = false;
        g_reshade.ready = true;
        g_reshade.key = reshade_hash_external_texture_files(base_key);
        diag_log_detail("[shader][reshade] Vulkan preset ready: %s (%zu/%zu technique(s) loaded, %zu skipped, %zu pass(es), %zu texture(s), %llu KB targets, internal scale %u%%)\n",
            preset_name, loaded_techniques, preset_count, skipped_techniques,
            g_reshade.pass_count, g_reshade.texture_count,
            (unsigned long long)(g_reshade.estimated_target_bytes >> 10), g_reshade.target_scale_percent);
        diag_log_detail("[shader][reshade][detail] runtime ready mode=preset name=%s enabled_techniques=%zu loaded_techniques=%zu skipped_techniques=%zu passes=%zu compute_passes=%zu textures=%zu uniform_bytes=%zu target_bytes=%llu needs_depth=%u target_scale_percent=%u input=%ux%u output=%ux%u\n",
                        preset_name, preset_count, loaded_techniques, skipped_techniques,
                        g_reshade.pass_count, reshade_compute_pass_count(),
                        g_reshade.texture_count, g_reshade.uniform_size,
                        (unsigned long long)g_reshade.estimated_target_bytes,
                        (unsigned)g_reshade.needs_depth, g_reshade.target_scale_percent,
                        g_reshade.input_width, g_reshade.input_height,
                        g_reshade.backbuffers[0].backend.width,
                        g_reshade.backbuffers[0].backend.height);
        return;
    }

    if (!valid_effect || !source_ok) {
        diag_log_detail("[shader][reshade] selected .fx file is missing, invalid, or exceeds %u MB; keeping stock image\n",
            (unsigned)(RESHADE_MAX_EFFECT_BYTES >> 20));
        diag_log_detail("[shader][reshade][detail] effect fallback name=%s valid_name=%u file_ok=%u bytes=%lld size_limit=%u\n",
                        effect_name, (unsigned)valid_effect, (unsigned)source_ok,
                        (long long)(source_ok ? effect_stat.st_size : 0),
                        (unsigned)RESHADE_MAX_EFFECT_BYTES);
        return;
    }

    g_reshade.target_scale_percent = 100u;
    bool direct_mxao_fov_fallback = false;
    const float direct_mxao_fov = reshade_is_mxao_effect(source_path)
        ? reshade_live_projection_fov(&direct_mxao_fov_fallback) : 0.0f;
    if (!compile_effect_runtime(source_path, root, input, NULL, 0, NULL, 0,
                                 NULL, 0, NULL, 0, direct_mxao_fov, direct_mxao_fov_fallback,
                                 NULL, NULL, 0, reason, sizeof reason)) {
        diag_log_detail("[shader][reshade] %s: %s; using stock presentation instead\n",
            relative, reason[0] ? reason : "unsupported effect");
        diag_log_detail("[shader][reshade][detail] effect compile failed name=%s reason=%s\n",
                        relative, reason[0] ? reason : "unsupported effect");
        reshade_release(false);
        g_reshade.key = base_key;
        g_reshade.key_valid = true;
        return;
    }

    snprintf(g_reshade.effect_path, sizeof g_reshade.effect_path, "%s", relative);
    g_reshade.ready = true;
    g_reshade.key = reshade_hash_external_texture_files(g_reshade.key);
    diag_log_detail("[shader][reshade] Vulkan multipass effect ready: %s (%zu pass(es), %zu texture(s), %llu KB targets)\n",
        relative, g_reshade.pass_count, g_reshade.texture_count,
        (unsigned long long)(g_reshade.estimated_target_bytes >> 10));
    diag_log_detail("[shader][reshade][detail] runtime ready mode=single-effect name=%s passes=%zu compute_passes=%zu textures=%zu uniform_bytes=%zu target_bytes=%llu needs_depth=%u\n",
                    relative, g_reshade.pass_count, reshade_compute_pass_count(), g_reshade.texture_count,
                    g_reshade.uniform_size, (unsigned long long)g_reshade.estimated_target_bytes,
                    (unsigned)g_reshade.needs_depth);
}

static TexBackend *sampler_source(const ReshadeSampler *sampler,
                                  TexBackend *current_color) {
    if (sampler->texture_index == -2) return vk_present_depth_texture();
    if (sampler->texture_index < 0) return current_color;
    if ((size_t)sampler->texture_index >= g_reshade.texture_count) return NULL;
    ReshadeTexture *texture = &g_reshade.textures[sampler->texture_index];
    return texture->allocated ? &texture->backend : NULL;
}

/* ReShade's per-pass dependencies are narrower than the game's general renderer barriers.
 * Keep the existing broad barrier on desktop; use the scoped path on Android GPUs.
 * Sources cover game/render-target writes, ReShade graphics/compute writes, and image clears/copies.
 */
static void reshade_scoped_barrier(VkCommandBuffer cb,
                                   VkPipelineStageFlags src_stages, VkAccessFlags src_access,
                                   VkPipelineStageFlags dst_stages, VkAccessFlags dst_access) {
#ifdef __ANDROID__
    VkMemoryBarrier memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access
    };
    vkCmdPipelineBarrier(cb, src_stages, dst_stages, 0, 1, &memory, 0, NULL, 0, NULL);
#else
    (void)src_stages;
    (void)src_access;
    (void)dst_stages;
    (void)dst_access;
    vk_full_barrier(cb);
#endif
}

#define RESHADE_WRITE_STAGES (VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | \
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | \
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | \
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | \
                              VK_PIPELINE_STAGE_TRANSFER_BIT)
#define RESHADE_WRITE_ACCESS (VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | \
                              VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | \
                              VK_ACCESS_SHADER_WRITE_BIT | \
                              VK_ACCESS_TRANSFER_WRITE_BIT)

static void reshade_writes_to_transfer(VkCommandBuffer cb) {
    reshade_scoped_barrier(cb, RESHADE_WRITE_STAGES, RESHADE_WRITE_ACCESS,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

static void reshade_writes_to_graphics(VkCommandBuffer cb) {
    reshade_scoped_barrier(cb, RESHADE_WRITE_STAGES, RESHADE_WRITE_ACCESS,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           VK_ACCESS_SHADER_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

static void reshade_writes_to_compute(VkCommandBuffer cb) {
    reshade_scoped_barrier(cb, RESHADE_WRITE_STAGES, RESHADE_WRITE_ACCESS,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

static void reshade_transfer_to_transfer(VkCommandBuffer cb) {
    reshade_scoped_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

static void reshade_after_graphics(VkCommandBuffer cb) {
    /* The next ReShade pass may sample the previous output, write it again as a
       colour target, or use a stencil attachment. Include all corresponding
       destination stages/accesses so tile-based GPUs flush the prior pass before
       either shader reads or the next attachment operation. */
    reshade_scoped_barrier(cb,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                               VK_PIPELINE_STAGE_TRANSFER_BIT |
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

static void reshade_after_compute(VkCommandBuffer cb) {
    /* A storage-image result may be sampled, copied, or used by a later
       graphics attachment pass. Do not leave attachment writes outside the
       destination scope of the compute dependency. */
    reshade_scoped_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                           VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                               VK_PIPELINE_STAGE_TRANSFER_BIT |
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                               VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                               VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                           VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
}

static bool generate_target_mipmaps(VkCommandBuffer cb, TexBackend *target) {
    if (!target || !target->image || target->levels <= 1) return true;
    VkFormatFeatureFlags features = vk_format_features(target->format);
    VkFilter filter = (features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)
        ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    reshade_writes_to_transfer(cb);
    for (uint32_t level = 1; level < target->levels; ++level) {
        int32_t src_w = (int32_t)(target->width >> (level - 1));
        int32_t src_h = (int32_t)(target->height >> (level - 1));
        int32_t dst_w = (int32_t)(target->width >> level);
        int32_t dst_h = (int32_t)(target->height >> level);
        if (src_w < 1) src_w = 1;
        if (src_h < 1) src_h = 1;
        if (dst_w < 1) dst_w = 1;
        if (dst_h < 1) dst_h = 1;
        VkImageBlit blit = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1},
            .srcOffsets = {{0, 0, 0}, {src_w, src_h, 1}},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1},
            .dstOffsets = {{0, 0, 0}, {dst_w, dst_h, 1}}
        };
        vkCmdBlitImage(cb, target->image, VK_IMAGE_LAYOUT_GENERAL,
                       target->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, filter);
        if (level + 1 < target->levels)
            reshade_transfer_to_transfer(cb);
    }
    return true;
}

static bool execute_pass_fail(char *reason, size_t reason_capacity, const char *message) {
    if (reason && reason_capacity)
        snprintf(reason, reason_capacity, "%s", message ? message : "unspecified pass failure");
    return false;
}


static bool execute_compute_pass(VkCommandBuffer cb, ReshadePass *pass,
                                 TexBackend *current_color,
                                 const VkDescriptorBufferInfo *uniform_info,
                                 char *failure_reason, size_t failure_capacity) {
    if (!pass || !pass->is_compute || !pass->pipeline)
        return execute_pass_fail(failure_reason, failure_capacity, "compute pipeline is unavailable");
    if (!pass->dispatch_x || !pass->dispatch_y || !pass->dispatch_z)
        return execute_pass_fail(failure_reason, failure_capacity, "compute dispatch dimensions are zero");
    if (pass->sampler_count > RESHADE_MAX_SAMPLERS ||
        pass->storage_binding_count > RESHADE_MAX_STORAGE_BINDINGS)
        return execute_pass_fail(failure_reason, failure_capacity, "compute descriptor count exceeds runtime limits");

    VkDescriptorSet sets[3] = {
        vk_alloc_set_reuse(pass, 0, pass->set_layouts[0]),
        vk_alloc_set_reuse(pass, 1, pass->set_layouts[1]),
        vk_alloc_set_reuse(pass, 2, pass->set_layouts[2])
    };
    VkWriteDescriptorSet writes[RESHADE_MAX_SAMPLERS + RESHADE_MAX_STORAGE_BINDINGS + 1];
    VkDescriptorImageInfo sampled_infos[RESHADE_MAX_SAMPLERS];
    VkDescriptorImageInfo storage_infos[RESHADE_MAX_STORAGE_BINDINGS];
    uint32_t write_count = 0;
    VkDescriptorBufferInfo pass_uniform_info = {0};
    if (pass->uses_uniforms) {
        if (!uniform_info || !uniform_info->buffer || !pass->uniform_size)
            return execute_pass_fail(failure_reason, failure_capacity, "compute uniform buffer is unavailable");
        pass_uniform_info = *uniform_info;
        pass_uniform_info.offset += pass->uniform_offset;
        pass_uniform_info.range = pass->uniform_size;
        writes[write_count++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[0], .dstBinding = 0,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .pBufferInfo = &pass_uniform_info
        };
    }

    static const VkComponentMapping identity = {0};
    for (size_t i = 0; i < pass->sampler_count; ++i) {
        ReshadeSampler *sampler = &pass->samplers[i];
        TexBackend *image = sampler_source(sampler, current_color);
        if (!image || !image->image)
            return execute_pass_fail(failure_reason, failure_capacity, "compute sampled-image source is unavailable");
        for (size_t j = 0; j < pass->storage_binding_count; ++j) {
            const ReshadeStorageBinding *storage = &pass->storage_bindings[j];
            if (sampler->texture_index == storage->texture_index ||
                (storage->texture_index >= 0 &&
                 (size_t)storage->texture_index < g_reshade.texture_count &&
                 image == &g_reshade.textures[storage->texture_index].backend))
                return execute_pass_fail(failure_reason, failure_capacity,
                                         "compute pass has a sampled/storage read-write alias");
        }
        bool view_ok = true;
        const VkFormat view = sampler->scene_depth ? image->format
            : view_format(image->format, sampler->srgb, &view_ok);
        const VkImageAspectFlags aspect = sampler->scene_depth
            ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        const uint32_t mip = sampler->scene_depth ? vk_present_depth_level() : 0;
        const uint32_t layer = sampler->scene_depth ? vk_present_depth_layer() : 0;
        if (!view_ok || (sampler->scene_depth && !(image->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)))
            return execute_pass_fail(failure_reason, failure_capacity, "compute sampler image view format/aspect is unsupported");
        if (mip >= image->levels || layer >= image->layers)
            return execute_pass_fail(failure_reason, failure_capacity, "compute sampler mip/layer is outside the source image");
        VkImageView image_view = vk_image_view(image, image->base_type, view,
                                               mip, 1, layer, 1, identity, aspect);
        if (!image_view)
            return execute_pass_fail(failure_reason, failure_capacity, "could not create compute sampled-image view");
        const bool linear_supported =
            (vk_format_features(view) & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        const bool nearest_fallback = sampler->linear_filter_requested && !linear_supported;
        if (nearest_fallback && !sampler->nearest_sampler)
            return execute_pass_fail(failure_reason, failure_capacity, "compute sampler requires an unavailable nearest-filter fallback");
        if (!sampler->filter_state_known || sampler->filter_fallback_active != nearest_fallback) {
            diag_log_detail("[shader][reshade][detail] compute sampler filter technique=%s pass=%s binding=%u format=%d requested=%#x selected=%s linear_feature=%u\n",
                            pass->technique_name, pass->pass_name, sampler->binding,
                            view, sampler->filter, nearest_fallback ? "nearest-fallback" : "declared",
                            (unsigned)linear_supported);
            sampler->filter_state_known = true;
            sampler->filter_fallback_active = nearest_fallback;
        }
        sampled_infos[i] = (VkDescriptorImageInfo){
            .sampler = nearest_fallback ? sampler->nearest_sampler : sampler->sampler,
            .imageView = image_view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL
        };
        writes[write_count++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[1], .dstBinding = sampler->binding,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &sampled_infos[i]
        };
    }

    for (size_t i = 0; i < pass->storage_binding_count; ++i) {
        const ReshadeStorageBinding *binding = &pass->storage_bindings[i];
        if (binding->texture_index < 0 ||
            (size_t)binding->texture_index >= g_reshade.texture_count)
            return execute_pass_fail(failure_reason, failure_capacity, "compute storage binding references an invalid texture index");
        ReshadeTexture *texture = &g_reshade.textures[binding->texture_index];
        TexBackend *image = &texture->backend;
        if (!texture->allocated || !image->image || !texture->info.storage_access ||
            image->samples != VK_SAMPLE_COUNT_1_BIT ||
            !(image->aspect & VK_IMAGE_ASPECT_COLOR_BIT))
            return execute_pass_fail(failure_reason, failure_capacity, "compute storage target is no longer a valid single-sample 1D/2D storage image");
        if (binding->level >= image->levels)
            return execute_pass_fail(failure_reason, failure_capacity, "compute storage mip level is outside the target image");
        VkImageView image_view = vk_image_view(image, image->base_type,
                                               image->format, binding->level, 1, 0, 1,
                                               identity, VK_IMAGE_ASPECT_COLOR_BIT);
        if (!image_view)
            return execute_pass_fail(failure_reason, failure_capacity, "could not create compute storage-image view");
        storage_infos[i] = (VkDescriptorImageInfo){
            .sampler = VK_NULL_HANDLE,
            .imageView = image_view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL
        };
        writes[write_count++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[2], .dstBinding = binding->binding,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .pImageInfo = &storage_infos[i]
        };
    }

    if (write_count) vkUpdateDescriptorSets(g_vk.dev, write_count, writes, 0, NULL);
    reshade_writes_to_compute(cb);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pass->layout,
                            0, 3, sets, 0, NULL);
    vk_gpuprof_reshade_mark(cb, pass->technique_name, pass->pass_name, true, true);
    vkCmdDispatch(cb, pass->dispatch_x, pass->dispatch_y, pass->dispatch_z);
    reshade_after_compute(cb);
    vk_gpuprof_reshade_mark(cb, pass->technique_name, pass->pass_name, true, false);

    if (pass->generate_mipmaps) {
        for (size_t i = 0; i < pass->storage_binding_count; ++i) {
            const ReshadeStorageBinding *binding = &pass->storage_bindings[i];
            if (binding->level != 0) {
                diag_log_detail("[shader][reshade][detail] compute mipmap generation skipped technique=%s pass=%s texture_index=%d written_mip=%u (only base-mip writes can regenerate the full chain)\n",
                                pass->technique_name, pass->pass_name,
                                binding->texture_index, binding->level);
                continue;
            }
            TexBackend *target = &g_reshade.textures[binding->texture_index].backend;
            if (target->levels > 1 && !generate_target_mipmaps(cb, target))
                return execute_pass_fail(failure_reason, failure_capacity, "compute storage-image mipmap generation failed");
        }
    }
    diag_log_detail("[shader][reshade][detail] compute dispatch complete technique=%s pass=%s groups=%ux%ux%u samplers=%zu storage_images=%zu\n",
                    pass->technique_name, pass->pass_name, pass->dispatch_x,
                    pass->dispatch_y, pass->dispatch_z,
                    pass->sampler_count, pass->storage_binding_count);
    return true;
}

static bool execute_pass(VkCommandBuffer cb, ReshadePass *pass,
                         TexBackend *current_color, int current_backbuffer,
                         const VkDescriptorBufferInfo *uniform_info,
                         TexBackend **next_color, int *next_backbuffer,
                         char *failure_reason, size_t failure_capacity) {
    if (failure_reason && failure_capacity) failure_reason[0] = '\0';
    if (pass->is_compute)
        return execute_compute_pass(cb, pass, current_color, uniform_info,
                                    failure_reason, failure_capacity);
    if (!pass->output_count || pass->output_count > MHGU_RESHADEFX_RENDER_TARGETS)
        return execute_pass_fail(failure_reason, failure_capacity, "pass has an invalid output attachment count");
    TexBackend *outputs[MHGU_RESHADEFX_RENDER_TARGETS] = {0};
    if (pass->output_count == 1 && pass->output_textures[0] < 0) {
        const int output_index = current_backbuffer == 0 ? 1 : 0;
        *next_backbuffer = output_index;
        outputs[0] = &g_reshade.backbuffers[output_index].backend;
    } else {
        *next_backbuffer = current_backbuffer;
        for (uint32_t i = 0; i < pass->output_count; ++i) {
            const int32_t texture_index = pass->output_textures[i];
            if (texture_index < 0 || (size_t)texture_index >= g_reshade.texture_count)
                return execute_pass_fail(failure_reason, failure_capacity, "MRT output references an invalid effect texture");
            outputs[i] = &g_reshade.textures[texture_index].backend;
        }
    }
    TexBackend *output = outputs[0];
    if (!output || !output->image)
        return execute_pass_fail(failure_reason, failure_capacity, "first output attachment has no Vulkan image");
    for (uint32_t i = 1; i < pass->output_count; ++i) {
        if (!outputs[i] || !outputs[i]->image)
            return execute_pass_fail(failure_reason, failure_capacity, "an MRT output attachment has no Vulkan image");
        if (outputs[i]->width != output->width || outputs[i]->height != output->height)
            return execute_pass_fail(failure_reason, failure_capacity, "MRT output dimensions changed after pass compilation");
    }
    if (!pass->pipeline) return execute_pass_fail(failure_reason, failure_capacity, "graphics pipeline is missing");
    TexBackend *stencil_target = NULL;
    if (pass->stencil_enable) {
        if (pass->stencil_target_index < 0 ||
            (size_t)pass->stencil_target_index >= g_reshade.stencil_target_count)
            return execute_pass_fail(failure_reason, failure_capacity, "pass references a missing stencil attachment");
        stencil_target = &g_reshade.stencil_targets[pass->stencil_target_index].backend;
        if (!stencil_target->image)
            return execute_pass_fail(failure_reason, failure_capacity, "stencil attachment has no Vulkan image");
        if (stencil_target->width != output->width || stencil_target->height != output->height)
            return execute_pass_fail(failure_reason, failure_capacity, "stencil attachment dimensions do not match pass outputs");
    }

    VkDescriptorSet sets[3] = {
        vk_alloc_set_reuse(pass, 0, pass->set_layouts[0]),
        vk_alloc_set_reuse(pass, 1, pass->set_layouts[1]),
        vk_alloc_set_reuse(pass, 2, pass->set_layouts[2])
    };
    VkWriteDescriptorSet writes[RESHADE_MAX_SAMPLERS + 1];
    VkDescriptorImageInfo image_infos[RESHADE_MAX_SAMPLERS];
    uint32_t write_count = 0;
    VkDescriptorBufferInfo pass_uniform_info = {0};
    if (pass->uses_uniforms) {
        if (!uniform_info || !uniform_info->buffer || !pass->uniform_size)
            return execute_pass_fail(failure_reason, failure_capacity, "pass uniform buffer is unavailable");
        pass_uniform_info = *uniform_info;
        pass_uniform_info.offset += pass->uniform_offset;
        pass_uniform_info.range = pass->uniform_size;
        writes[write_count++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[0], .dstBinding = 0,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .pBufferInfo = &pass_uniform_info
        };
    }

    static const VkComponentMapping identity = {0};
    for (size_t i = 0; i < pass->sampler_count; ++i) {
        ReshadeSampler *sampler = &pass->samplers[i];
        TexBackend *source = sampler_source(sampler, current_color);
        if (!source)
            return execute_pass_fail(failure_reason, failure_capacity, "sampler source texture is unavailable");
        if (!source->image)
            return execute_pass_fail(failure_reason, failure_capacity, "sampler source has no Vulkan image");
        for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index) {
            if (source == outputs[output_index])
                return execute_pass_fail(failure_reason, failure_capacity,
                                         "pass has a read/write feedback loop on one of its output images");
        }
        bool view_ok = true;
        VkFormat fmt = sampler->scene_depth ? source->format
                                            : view_format(source->format, sampler->srgb, &view_ok);
        VkImageAspectFlags aspect = sampler->scene_depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                         : VK_IMAGE_ASPECT_COLOR_BIT;
        uint32_t base_level = sampler->scene_depth ? vk_present_depth_level() : 0;
        uint32_t base_layer = sampler->scene_depth ? vk_present_depth_layer() : 0;
        if (!view_ok)
            return execute_pass_fail(failure_reason, failure_capacity, "sampler requests an unavailable sRGB image view");
        if (sampler->scene_depth && !(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT))
            return execute_pass_fail(failure_reason, failure_capacity, "scene depth source lacks a depth aspect");
        if (base_level >= source->levels || base_layer >= source->layers)
            return execute_pass_fail(failure_reason, failure_capacity, "scene depth mip/layer is outside the source image");
        VkImageView view = vk_image_view(source, source->base_type, fmt,
                                         base_level, 1, base_layer, 1,
                                         identity, aspect);
        if (!view)
            return execute_pass_fail(failure_reason, failure_capacity, "could not create sampled image view");
        /* Query the actual sampled view format (UNORM versus sRGB), not merely
           the image's base format: implementations may expose different feature
           support for compatible mutable views. */
        const VkFormatFeatureFlags source_features = vk_format_features(fmt);
        const bool linear_supported =
            (source_features & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
        const bool use_nearest_fallback = sampler->linear_filter_requested && !linear_supported;
        if (use_nearest_fallback && !sampler->nearest_sampler)
            return execute_pass_fail(failure_reason, failure_capacity,
                                     "source format lacks linear-filter support and no nearest fallback exists");
        if (!sampler->filter_state_known || sampler->filter_fallback_active != use_nearest_fallback) {
            diag_log_detail("[shader][reshade][detail] sampler filter selection technique_order=%u pass_order=%u binding=%u source_format=%d requested_filter=%#x selected=%s linear_feature=%u anisotropy_effective=%u\n",
                            pass->technique_order, pass->pass_order, sampler->binding,
                            fmt, sampler->filter,
                            use_nearest_fallback ? "nearest-fallback" : "declared",
                            (unsigned)linear_supported,
                            (unsigned)(sampler->anisotropy_active && !use_nearest_fallback));
            sampler->filter_fallback_active = use_nearest_fallback;
            sampler->filter_state_known = true;
        }
        image_infos[i] = (VkDescriptorImageInfo){
            .sampler = use_nearest_fallback ? sampler->nearest_sampler : sampler->sampler,
            .imageView = view,
            .imageLayout = VK_IMAGE_LAYOUT_GENERAL
        };
        writes[write_count++] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[1], .dstBinding = sampler->binding,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &image_infos[i]
        };
    }
    if (write_count) vkUpdateDescriptorSets(g_vk.dev, write_count, writes, 0, NULL);

    if (pass->clear_output) {
        reshade_writes_to_transfer(cb);
        VkClearColorValue zero = {{0.0f, 0.0f, 0.0f, 0.0f}};
        VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index)
            vkCmdClearColorImage(cb, outputs[output_index]->image, VK_IMAGE_LAYOUT_GENERAL,
                                 &zero, 1, &range);
        reshade_writes_to_graphics(cb);
    } else if (pass->output_count == 1 && pass->output_textures[0] < 0) {
        reshade_writes_to_transfer(cb);
        /* The default ReShade backbuffer is persistent. Preserve pixels a pass discards
           by copying the current COLOR input into the ping-pong output before drawing. */
        VkImageUsageFlags source_usage = vk_usage_supported(current_color->format, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        if (!(source_usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
            return execute_pass_fail(failure_reason, failure_capacity, "current color image cannot be copied to the ReShade backbuffer");
        if (current_color->format == output->format) {
            VkImageCopy copy = {
                .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .extent = {output->width, output->height, 1}
            };
            vkCmdCopyImage(cb, current_color->image, VK_IMAGE_LAYOUT_GENERAL,
                           output->image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        } else {
            VkFormatFeatureFlags src_features = vk_format_features(current_color->format);
            VkFormatFeatureFlags dst_features = vk_format_features(output->format);
            if (!(src_features & VK_FORMAT_FEATURE_BLIT_SRC_BIT) ||
                !(dst_features & VK_FORMAT_FEATURE_BLIT_DST_BIT))
                return execute_pass_fail(failure_reason, failure_capacity, "current color/output formats do not support the required blit");
            VkImageBlit blit = {
                .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .srcOffsets = {{0, 0, 0}, {(int32_t)current_color->width, (int32_t)current_color->height, 1}},
                .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .dstOffsets = {{0, 0, 0}, {(int32_t)output->width, (int32_t)output->height, 1}}
            };
            vkCmdBlitImage(cb, current_color->image, VK_IMAGE_LAYOUT_GENERAL,
                           output->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
        }
        reshade_writes_to_graphics(cb);
    } else {
        reshade_writes_to_graphics(cb);
    }

    VkImageView output_views[MHGU_RESHADEFX_RENDER_TARGETS] = {0};
    for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index) {
        bool view_ok = true;
        VkFormat output_format = view_format(outputs[output_index]->format,
                                             pass->srgb_write, &view_ok);
        if (!view_ok)
            return execute_pass_fail(failure_reason, failure_capacity,
                                     "output attachment cannot create the requested sRGB view");
        output_views[output_index] = vk_image_view(outputs[output_index], VK_IMAGE_VIEW_TYPE_2D,
                                                   output_format, 0, 1, 0, 1,
                                                   identity, VK_IMAGE_ASPECT_COLOR_BIT);
        if (!output_views[output_index])
            return execute_pass_fail(failure_reason, failure_capacity,
                                     "could not create an MRT output image view");
    }
    uint32_t framebuffer_attachment_count = pass->output_count;
    if (stencil_target) {
        if (pass->stencil_clear_before) {
            VkClearDepthStencilValue clear_stencil = {1.0f, 0};
            VkImageSubresourceRange range = {
                VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1
            };
            reshade_writes_to_transfer(cb);
            vkCmdClearDepthStencilImage(cb, stencil_target->image, VK_IMAGE_LAYOUT_GENERAL,
                                        &clear_stencil, 1, &range);
            reshade_writes_to_graphics(cb);
            reshade_stencil_clear_record(pass, stencil_target);  // detailed-log aggregation; never suppress the Vulkan clear
        }
        VkImageView stencil_view = vk_image_view(stencil_target, VK_IMAGE_VIEW_TYPE_2D,
                                                 stencil_target->format, 0, 1, 0, 1,
                                                 identity, VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
        if (!stencil_view)
            return execute_pass_fail(failure_reason, failure_capacity,
                                     "could not create the depth-stencil framebuffer view");
        output_views[framebuffer_attachment_count++] = stencil_view;
    }
    VkFramebuffer framebuffer = vk_framebuffer(pass->render_pass, output_views,
                                                framebuffer_attachment_count, output->width, output->height);
    if (!framebuffer)
        return execute_pass_fail(failure_reason, failure_capacity, "could not create output framebuffer");
    VkRenderPassBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass->render_pass,
        .framebuffer = framebuffer,
        .renderArea = {{0, 0}, {output->width, output->height}}
    };
    vk_gpuprof_reshade_mark(cb, pass->technique_name, pass->pass_name, false, true);
    vkCmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->layout,
                            0, 3, sets, 0, NULL);
    VkViewport viewport = {0.0f, 0.0f, (float)output->width, (float)output->height, 0.0f, 1.0f};
    VkRect2D scissor = {{0, 0}, {output->width, output->height}};
    vkCmdSetViewport(cb, 0, 1, &viewport);
    vkCmdSetScissor(cb, 0, 1, &scissor);
    vkCmdDraw(cb, pass->vertex_count, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    vk_gpuprof_reshade_mark(cb, pass->technique_name, pass->pass_name, false, false);
    reshade_after_graphics(cb);

    if (pass->generate_mipmaps) {
        for (uint32_t output_index = 0; output_index < pass->output_count; ++output_index) {
            if (outputs[output_index]->levels > 1 &&
                !generate_target_mipmaps(cb, outputs[output_index]))
                return execute_pass_fail(failure_reason, failure_capacity,
                                         "MRT render-target mipmap generation failed");
        }
    }

    *next_color = (pass->output_count == 1 && pass->output_textures[0] < 0)
        ? output : current_color;
    return true;
}

static bool g_reshade_output_active;
static bool g_reshade_last_execute_ok;
static bool g_reshade_last_execute_started;
static bool g_reshade_pre_hud_executed;

bool vk_reshade_has_techniques(void) {
    return g_reshade.ready && g_reshade.pass_count != 0;
}

bool vk_reshade_last_execute_ok(void) {
    return g_reshade_last_execute_ok;
}

bool vk_reshade_last_execute_started(void) {
    return g_reshade_last_execute_started;
}

void vk_reshade_pre_hud_mark_executed(void) {
    g_reshade_pre_hud_executed = true;
}

bool vk_reshade_pre_hud_consume(void) {
    bool executed = g_reshade_pre_hud_executed;
    g_reshade_pre_hud_executed = false;
    return executed;
}

bool vk_reshade_needs_depth(void) {
    return g_reshade.needs_depth;
}

bool vk_reshade_output_active(void) {
    return g_reshade_output_active;
}

TexBackend *vk_reshade_execute(VkCommandBuffer cb, TexBackend *input) {
    g_reshade_output_active = false;
    g_reshade_last_execute_ok = false;
    g_reshade_last_execute_started = false;
    if (!g_reshade.ready || !g_reshade.pass_count || !cb || !input || !input->image ||
        input->aspect != VK_IMAGE_ASPECT_COLOR_BIT || vk_framegen_enabled())
        return input;

    g_reshade_last_execute_started = true;
    /* One update per backend_present, before the transient Vulkan uniform copy. */
    reshade_update_framecount_uniforms();
    TexBackend *scene_depth = g_reshade.needs_depth ? vk_present_depth_texture() : NULL;
    const bool scene_depth_available = scene_depth && scene_depth->image &&
        (scene_depth->aspect & VK_IMAGE_ASPECT_DEPTH_BIT);
    if (g_reshade.needs_depth) {
        static bool depth_state_reported;
        static bool last_depth_available;
        static uint64_t last_depth_runtime_key;
        static char last_depth_status[64];
        const char *status = vk_present_depth_status();
        if (!depth_state_reported || last_depth_runtime_key != g_reshade.key ||
            last_depth_available != scene_depth_available ||
            strcmp(last_depth_status, status ? status : "unknown") != 0) {
            if (scene_depth_available) {
                diag_log_detail("[shader][reshade] scene DEPTH is available (%ux%u); depth-dependent techniques enabled\n",
                    scene_depth->width, scene_depth->height);
                diag_log_detail("[shader][reshade][detail] depth input ready status=%s color_extent=%ux%u depth_extent=%ux%u vk_format=%d samples=%u aspect=%#x levels=%u layers=%u view_mip=%u view_layer=%u msaa_dirty=%u\n",
                                status ? status : "unknown", input->width, input->height,
                                scene_depth->width, scene_depth->height,
                                scene_depth->format, (unsigned)scene_depth->samples,
                                (unsigned)scene_depth->aspect, scene_depth->levels, scene_depth->layers,
                                vk_present_depth_level(), vk_present_depth_layer(),
                                (unsigned)scene_depth->ms_dirty);
            } else {
                diag_log_detail("[shader][reshade] scene DEPTH unavailable (%s); skipping only depth-dependent techniques and continuing COLOR-only effects\n",
                    status ? status : "unknown");
                diag_log_detail("[shader][reshade][detail] depth input unavailable status=%s; color_only_execution=enabled\n",
                                status ? status : "unknown");
            }
            depth_state_reported = true;
            last_depth_available = scene_depth_available;
            last_depth_runtime_key = g_reshade.key;
            snprintf(last_depth_status, sizeof last_depth_status, "%s",
                     status ? status : "unknown");
        }
    }

    VkDescriptorBufferInfo uniform_info = {0};
    const VkDescriptorBufferInfo *uniform_binding = NULL;
    if (g_reshade.uniform_size) {
        uint64_t alignment = g_vk.props.limits.minUniformBufferOffsetAlignment;
        if (alignment < 16) alignment = 16;
        VkSpan uniform_span = vk_transient_copy(g_reshade.uniform_data, g_reshade.uniform_size, alignment);
        uniform_info = (VkDescriptorBufferInfo){
            .buffer = uniform_span.buf, .offset = uniform_span.off, .range = g_reshade.uniform_size
        };
        uniform_binding = &uniform_info;
    }

    TexBackend *current_color = input;
    int current_backbuffer = -1;
    size_t executed_passes = 0;
    size_t skipped_depth_passes = 0;
    size_t skipped_depth_techniques = 0;
    size_t total_depth_techniques = 0;
    size_t executed_depth_techniques = 0;
    size_t failed_depth_techniques = 0;
    g_reshade_last_execute_ok = true;
    for (size_t first = 0; first < g_reshade.pass_count;) {
        const uint32_t technique_order = g_reshade.passes[first].technique_order;
        size_t end = first + 1;
        while (end < g_reshade.pass_count &&
               g_reshade.passes[end].technique_order == technique_order)
            ++end;

        const bool technique_uses_depth = reshade_technique_uses_scene_depth(technique_order);
        if (technique_uses_depth) ++total_depth_techniques;
        if (!scene_depth_available && technique_uses_depth) {
            const ReshadePass *technique = &g_reshade.passes[first];
            ++skipped_depth_techniques;
            skipped_depth_passes += end - first;
            if (reshade_log_event_once(technique_order, 0, 1u)) {
                diag_log_detail("[shader][reshade] skipping depth-dependent technique '%s' until scene DEPTH is available\n",
                    technique->technique_name);
                diag_log_detail("[shader][reshade][detail] technique skipped for missing depth name=%s order=%u passes=%zu status=%s\n",
                                technique->technique_name, technique_order, end - first,
                                vk_present_depth_status());
            }
            first = end;
            continue;
        }

        TexBackend *technique_input = current_color;
        int technique_backbuffer = current_backbuffer;
        bool technique_ok = true;
        for (size_t i = first; i < end; ++i) {
            TexBackend *next_color = current_color;
            int next_backbuffer = current_backbuffer;
            char pass_error[512] = {0};
            if (!execute_pass(cb, &g_reshade.passes[i], current_color, current_backbuffer,
                              uniform_binding, &next_color, &next_backbuffer,
                              pass_error, sizeof pass_error)) {
                g_reshade_last_execute_ok = false;
                const ReshadePass *failed = &g_reshade.passes[i];
                if (reshade_log_event_once(failed->technique_order,
                                           failed->pass_order, 2u)) {
                    diag_log_detail("[shader][reshade] %s pass '%s' in technique '%s' (order=%u/%u) failed: %s; reverting only this technique\n",
                        failed->is_compute ? "compute" : "graphics", failed->pass_name,
                        failed->technique_name, failed->technique_order, failed->pass_order,
                        pass_error[0] ? pass_error : "unknown execution error");
                    diag_log_detail("[shader][reshade][detail] technique execution rollback name=%s failed_pass=%s pass_order=%u reason=%s passes_in_technique=%zu\n",
                                    failed->technique_name, failed->pass_name, failed->pass_order,
                                    pass_error[0] ? pass_error : "unknown execution error",
                                    end - first);
                }
                current_color = technique_input;
                current_backbuffer = technique_backbuffer;
                technique_ok = false;
                break;
            }
            current_color = next_color;
            current_backbuffer = next_backbuffer;
            ++executed_passes;
        }
        if (technique_uses_depth) {
            if (technique_ok) ++executed_depth_techniques;
            else ++failed_depth_techniques;
        }
        first = end;
    }
    g_reshade_output_active = current_color != input;
    if (!executed_passes) g_reshade_last_execute_ok = false;
    current_color->presented = true;
    if (g_reshade.needs_depth) {
        static uint64_t last_depth_summary_key = UINT64_MAX;
        static size_t last_depth_total, last_depth_executed, last_depth_skipped, last_depth_failed;
        static bool last_depth_available;
        if (last_depth_summary_key != g_reshade.key ||
            last_depth_total != total_depth_techniques ||
            last_depth_executed != executed_depth_techniques ||
            last_depth_skipped != skipped_depth_techniques ||
            last_depth_failed != failed_depth_techniques ||
            last_depth_available != scene_depth_available) {
            diag_log_detail("[shader][reshade][detail] depth technique summary total=%zu executed=%zu skipped=%zu failed=%zu depth_available=%u status=%s\n",
                            total_depth_techniques, executed_depth_techniques,
                            skipped_depth_techniques, failed_depth_techniques,
                            (unsigned)scene_depth_available, vk_present_depth_status());
            last_depth_summary_key = g_reshade.key;
            last_depth_total = total_depth_techniques;
            last_depth_executed = executed_depth_techniques;
            last_depth_skipped = skipped_depth_techniques;
            last_depth_failed = failed_depth_techniques;
            last_depth_available = scene_depth_available;
        }
    }
    if (executed_passes && g_reshade_execution_logged_key != g_reshade.key) {
        diag_log_detail("[shader][reshade] first frame processed: %zu/%zu pass(es) executed, %zu depth-dependent technique(s) skipped (%zu pass(es)), %ux%u -> %ux%u, depth=%s, output_active=%u\n",
            executed_passes, g_reshade.pass_count, skipped_depth_techniques,
            skipped_depth_passes, input->width, input->height,
            current_color->width, current_color->height,
            g_reshade.needs_depth ? (scene_depth_available ? "captured" : "pending") : "not-required",
            (unsigned)g_reshade_output_active);
        diag_log_detail("[shader][reshade][detail] frame execution success runtime_key=%llu executed_passes=%zu total_passes=%zu skipped_depth_techniques=%zu skipped_depth_passes=%zu input=%ux%u output=%ux%u needs_depth=%u depth_available=%u output_active=%u\n",
                        (unsigned long long)g_reshade.key, executed_passes, g_reshade.pass_count,
                        skipped_depth_techniques, skipped_depth_passes,
                        input->width, input->height, current_color->width, current_color->height,
                        (unsigned)g_reshade.needs_depth, (unsigned)scene_depth_available,
                        (unsigned)g_reshade_output_active);
        g_reshade_execution_logged_key = g_reshade.key;
    }
    return current_color;
}
