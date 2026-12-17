// Vulkan textures: NVN formats, images, change-detected uploads from guest memory, views and samplers. Ported from
// LAS Recomp's runtime/nvn/vulkan/textures.c (without its output scaling and texture patches); guest addresses go
// through G2H.
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "../../diag.h"
#include "../astc.h"
#include <unistd.h>
#ifdef _WIN32
#include <SDL3/SDL_cpuinfo.h>  // (no sysconf)
#endif
#include "../bcn.h"
#include "bcn_gpu.h"

static _Atomic int rt_log_runtime;
static _Atomic int rt_log_environment = -1;

static bool rt_log_enabled(void) {
    int env = atomic_load_explicit(&rt_log_environment, memory_order_acquire);
    if (env < 0) {
        const char *value = getenv("MHGU_RENDER_TARGET_LOG");
        int desired = value && atoi(value) != 0;
        int expected = -1;
        atomic_compare_exchange_strong_explicit(&rt_log_environment, &expected, desired,
                                                memory_order_acq_rel, memory_order_acquire);
        env = atomic_load_explicit(&rt_log_environment, memory_order_acquire);
    }
    return env != 0 || atomic_load_explicit(&rt_log_runtime, memory_order_acquire) != 0;
}

void vk_render_target_debug_log(int enabled) {
    atomic_store_explicit(&rt_log_runtime, enabled != 0, memory_order_release);
    LOG("[rt] lifecycle tracing %s\n", enabled ? "enabled" : "disabled");
}

// ================================================================== formats
typedef struct { VkFormat vf; uint8_t expand_rgb, alpha_one; } VkFmt;

// A format's optimal-tiling features. (test) MHGU_VK_FMT_MASK=<VkFormat>:<hex features>[,...] takes those features away,
// as a driver without them would (e.g. 130:0x8001, D32_SFLOAT_S8_UINT without sampling and transfers in)
static VkFormatFeatureFlags fmt_features(VkFormat f) {
    static int nmask = -1;
    static struct { VkFormat f; VkFormatFeatureFlags off; } mask[8];
    if (nmask < 0) {
        nmask = 0;
        const char *e = getenv("MHGU_VK_FMT_MASK");
        while (e && *e && nmask < 8) {
            char *end;
            long v = strtol(e, &end, 10);
            if (*end != ':') break;
            mask[nmask].f = (VkFormat)v, mask[nmask].off = (VkFormatFeatureFlags)strtoul(end + 1, &end, 16);
            LOG("[vk] (test) format %ld without features %#x\n", v, mask[nmask].off);
            nmask++;
            e = *end == ',' ? end + 1 : NULL;
        }
    }
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
    for (int i = 0; i < nmask; i++)
        if (mask[i].f == f) p.optimalTilingFeatures &= ~mask[i].off;
    return p.optimalTilingFeatures;
}

// DEPTH24_STENCIL8 as itself where the GPU has it for everything the game does with depth (NVIDIA, Intel): an
// attachment, sampled (shadows, soft particles), copied and cleared, blits (scaled copies). Otherwise
// D32_SFLOAT_S8_UINT (AMD has no D24S8 attachments) where that one is an attachment that is sampled, copied and
// cleared. Neither: the one with more of those. The Adreno 630's driver of Android 10 (1.1.87) has no blits of D24S8
// and was given D32S8, which it can't sample or copy into: create_image then made the game's depth buffer RGBA8, and
// the driver lost the device at the first 3D scene, character creation (#22, #40, #61). MHGU_VK_D24=0: D32S8 if it can.
static VkFormat depth24_stencil8(void) {
    static VkFormat f;
    if (!f) {
        const VkFormatFeatureFlags att = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, smp = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT,
                                   xfer = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,
                                   blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        const char *e = getenv("MHGU_VK_D24");
        VkFormatFeatureFlags d24 = fmt_features(VK_FORMAT_D24_UNORM_S8_UINT), d32 = fmt_features(VK_FORMAT_D32_SFLOAT_S8_UINT);
        const VkFormatFeatureFlags core = att | smp | xfer;
        // (neither has everything: an attachment first, then sampled, then copies, then blits; equal: D32S8, as before)
#define DS_SCORE(h) (!((h) & att) ? 0 : 1 + (((h) & smp) ? 8 : 0) + (((h) & xfer) == xfer ? 4 : 0) + (((h) & blit) == blit ? 2 : 0))
        bool use24 = (d24 & (core | blit)) == (core | blit) && !(e && !atoi(e) && (d32 & core) == core) ? true
                   : (d32 & core) == core                                                                   ? false
                                                                                                            : DS_SCORE(d24) > DS_SCORE(d32);
#undef DS_SCORE
        f = use24 ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
        LOG("[vk] depth24 stencil8: %s (features: D24S8 %#x, D32S8 %#x)\n", use24 ? "D24_UNORM_S8_UINT" : "D32_SFLOAT_S8_UINT",
            d24, d32);
    }
    return f;
}
VkFormat vk_depth24_stencil8(void) { return depth24_stencil8(); }

static VkFmt fmt_of(uint32_t f) {
    switch (f) {
    case 0x01: return (VkFmt){VK_FORMAT_R8_UNORM};
    case 0x02: return (VkFmt){VK_FORMAT_R8_SNORM};
    case 0x03: return (VkFmt){VK_FORMAT_R8_UINT};
    case 0x04: return (VkFmt){VK_FORMAT_R8_SINT};
    case 0x05: return (VkFmt){VK_FORMAT_R16_SFLOAT};
    case 0x06: return (VkFmt){VK_FORMAT_R16_UNORM};
    case 0x07: return (VkFmt){VK_FORMAT_R16_SNORM};
    case 0x08: return (VkFmt){VK_FORMAT_R16_UINT};
    case 0x09: return (VkFmt){VK_FORMAT_R16_SINT};
    case 0x0A: return (VkFmt){VK_FORMAT_R32_SFLOAT};
    case 0x0B: return (VkFmt){VK_FORMAT_R32_UINT};
    case 0x0C: return (VkFmt){VK_FORMAT_R32_SINT};
    case 0x0D: return (VkFmt){VK_FORMAT_R8G8_UNORM};
    case 0x0E: return (VkFmt){VK_FORMAT_R8G8_SNORM};
    case 0x0F: return (VkFmt){VK_FORMAT_R8G8_UINT};
    case 0x10: return (VkFmt){VK_FORMAT_R8G8_SINT};
    case 0x11: return (VkFmt){VK_FORMAT_R16G16_SFLOAT};
    case 0x12: return (VkFmt){VK_FORMAT_R16G16_UNORM};
    case 0x13: return (VkFmt){VK_FORMAT_R16G16_SNORM};
    case 0x14: return (VkFmt){VK_FORMAT_R16G16_UINT};
    case 0x15: return (VkFmt){VK_FORMAT_R16G16_SINT};
    case 0x16: return (VkFmt){VK_FORMAT_R32G32_SFLOAT};
    case 0x17: return (VkFmt){VK_FORMAT_R32G32_UINT};
    case 0x18: return (VkFmt){VK_FORMAT_R32G32_SINT};
    case 0x19: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 1, 1};  // RGB8: expanded on upload
    case 0x25: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    case 0x26: return (VkFmt){VK_FORMAT_R8G8B8A8_SNORM};
    case 0x27: return (VkFmt){VK_FORMAT_R8G8B8A8_UINT};
    case 0x28: return (VkFmt){VK_FORMAT_R8G8B8A8_SINT};
    case 0x29: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT};
    case 0x2A: return (VkFmt){VK_FORMAT_R16G16B16A16_UNORM};
    case 0x2B: return (VkFmt){VK_FORMAT_R16G16B16A16_SNORM};
    case 0x2C: return (VkFmt){VK_FORMAT_R16G16B16A16_UINT};
    case 0x2D: return (VkFmt){VK_FORMAT_R16G16B16A16_SINT};
    case 0x2E: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT};
    case 0x2F: return (VkFmt){VK_FORMAT_R32G32B32A32_UINT};
    case 0x30: return (VkFmt){VK_FORMAT_R32G32B32A32_SINT};
    case 0x31: return (VkFmt){VK_FORMAT_S8_UINT};
    case 0x32: return (VkFmt){VK_FORMAT_D16_UNORM};
    case 0x33: return (VkFmt){VK_FORMAT_D32_SFLOAT};  // DEPTH24
    case 0x34: return (VkFmt){VK_FORMAT_D32_SFLOAT};
    case 0x35: return (VkFmt){depth24_stencil8()};
    case 0x36: return (VkFmt){VK_FORMAT_D32_SFLOAT_S8_UINT};
    case 0x37: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB, 0, 1};
    case 0x38: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB};
    case 0x39: return (VkFmt){VK_FORMAT_R4G4B4A4_UNORM_PACK16};
    case 0x3A: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};
    case 0x3B: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x3C: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};
    case 0x3D: return (VkFmt){VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    case 0x3E: return (VkFmt){VK_FORMAT_A2B10G10R10_UINT_PACK32};
    case 0x3F: return (VkFmt){VK_FORMAT_B10G11R11_UFLOAT_PACK32};
    case 0x40: return (VkFmt){VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
    case 0x41: case 0x42: return (VkFmt){VK_FORMAT_BC1_RGBA_UNORM_BLOCK};
    case 0x43: return (VkFmt){VK_FORMAT_BC2_UNORM_BLOCK};
    case 0x44: return (VkFmt){VK_FORMAT_BC3_UNORM_BLOCK};
    case 0x45: case 0x46: return (VkFmt){VK_FORMAT_BC1_RGBA_SRGB_BLOCK};
    case 0x47: return (VkFmt){VK_FORMAT_BC2_SRGB_BLOCK};
    case 0x48: return (VkFmt){VK_FORMAT_BC3_SRGB_BLOCK};
    case 0x49: return (VkFmt){VK_FORMAT_BC4_UNORM_BLOCK};
    case 0x4A: return (VkFmt){VK_FORMAT_BC4_SNORM_BLOCK};
    case 0x4B: return (VkFmt){VK_FORMAT_BC5_UNORM_BLOCK};
    case 0x4C: return (VkFmt){VK_FORMAT_BC5_SNORM_BLOCK};
    case 0x4D: return (VkFmt){VK_FORMAT_BC7_UNORM_BLOCK};
    case 0x4E: return (VkFmt){VK_FORMAT_BC7_SRGB_BLOCK};
    case 0x4F: return (VkFmt){VK_FORMAT_BC6H_SFLOAT_BLOCK};
    case 0x50: return (VkFmt){VK_FORMAT_BC6H_UFLOAT_BLOCK};
    case 0x6D: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 0, 1};
    case 0x71: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1};
    case 0x76: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT, 0, 1};
    case 0x79: return (VkFmt){VK_FORMAT_ASTC_4x4_UNORM_BLOCK};
    case 0x7A: return (VkFmt){VK_FORMAT_ASTC_5x4_UNORM_BLOCK};
    case 0x7B: return (VkFmt){VK_FORMAT_ASTC_5x5_UNORM_BLOCK};
    case 0x7C: return (VkFmt){VK_FORMAT_ASTC_6x5_UNORM_BLOCK};
    case 0x7D: return (VkFmt){VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
    case 0x7E: return (VkFmt){VK_FORMAT_ASTC_8x5_UNORM_BLOCK};
    case 0x7F: return (VkFmt){VK_FORMAT_ASTC_8x6_UNORM_BLOCK};
    case 0x80: return (VkFmt){VK_FORMAT_ASTC_8x8_UNORM_BLOCK};
    case 0x81: return (VkFmt){VK_FORMAT_ASTC_10x5_UNORM_BLOCK};
    case 0x82: return (VkFmt){VK_FORMAT_ASTC_10x6_UNORM_BLOCK};
    case 0x83: return (VkFmt){VK_FORMAT_ASTC_10x8_UNORM_BLOCK};
    case 0x84: return (VkFmt){VK_FORMAT_ASTC_10x10_UNORM_BLOCK};
    case 0x85: return (VkFmt){VK_FORMAT_ASTC_12x10_UNORM_BLOCK};
    case 0x86: return (VkFmt){VK_FORMAT_ASTC_12x12_UNORM_BLOCK};
    case 0x87: return (VkFmt){VK_FORMAT_ASTC_4x4_SRGB_BLOCK};
    case 0x88: return (VkFmt){VK_FORMAT_ASTC_5x4_SRGB_BLOCK};
    case 0x89: return (VkFmt){VK_FORMAT_ASTC_5x5_SRGB_BLOCK};
    case 0x8A: return (VkFmt){VK_FORMAT_ASTC_6x5_SRGB_BLOCK};
    case 0x8B: return (VkFmt){VK_FORMAT_ASTC_6x6_SRGB_BLOCK};
    case 0x8C: return (VkFmt){VK_FORMAT_ASTC_8x5_SRGB_BLOCK};
    case 0x8D: return (VkFmt){VK_FORMAT_ASTC_8x6_SRGB_BLOCK};
    case 0x8E: return (VkFmt){VK_FORMAT_ASTC_8x8_SRGB_BLOCK};
    case 0x8F: return (VkFmt){VK_FORMAT_ASTC_10x5_SRGB_BLOCK};
    case 0x90: return (VkFmt){VK_FORMAT_ASTC_10x6_SRGB_BLOCK};
    case 0x91: return (VkFmt){VK_FORMAT_ASTC_10x8_SRGB_BLOCK};
    case 0x92: return (VkFmt){VK_FORMAT_ASTC_10x10_SRGB_BLOCK};
    case 0x93: return (VkFmt){VK_FORMAT_ASTC_12x10_SRGB_BLOCK};
    case 0x94: return (VkFmt){VK_FORMAT_ASTC_12x12_SRGB_BLOCK};
    case 0x95: case 0x96: case 0x97: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x98: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM, 0, 1};
    case 0x99: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM};
    case 0x9A: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB, 0, 1};
    case 0x9B: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB};
    default: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    }
}

bool renderer_format_is_depth(uint32_t f) { return f >= 0x31 && f <= 0x36; }
bool renderer_format_has_stencil(uint32_t f) { return f == 0x31 || f == 0x35 || f == 0x36; }
VkFormat vk_format(uint32_t f) { return fmt_of(f).vf; }
bool vk_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }

static VkImageAspectFlags aspect_of(uint32_t f) {
    if (f == 0x31) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (f == 0x35 || f == 0x36) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (renderer_format_is_depth(f)) return VK_IMAGE_ASPECT_DEPTH_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool format_supports(VkFormat f, VkFormatFeatureFlags want) {
    static int no_bc = -1;  // (tests: MHGU_VK_NO_BC=1, BC textures use the same compute or CPU fallback path as on a GPU without native BC: #171)
    if (no_bc < 0) no_bc = getenv("MHGU_VK_NO_BC") != NULL;
    if (no_bc && f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) return false;
    return (fmt_features(f) & want) == want;
}
VkFormatFeatureFlags vk_format_features(VkFormat f) { return fmt_features(f); }

// usage without what the format can't do with optimal tiling (an image asking for more is invalid: a driver may make it
// anyway and fault when it is used)
VkImageUsageFlags vk_usage_supported(VkFormat f, VkImageUsageFlags usage) {
    static const struct { VkImageUsageFlags u; VkFormatFeatureFlags f; } need[] = {
        {VK_IMAGE_USAGE_SAMPLED_BIT, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT},
        {VK_IMAGE_USAGE_STORAGE_BIT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT},
        {VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_FORMAT_FEATURE_TRANSFER_SRC_BIT},
        {VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_FORMAT_FEATURE_TRANSFER_DST_BIT},
        {VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT},
        {VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT}};
    VkFormatFeatureFlags have = fmt_features(f);
    for (size_t i = 0; i < sizeof need / sizeof need[0]; i++)
        if ((usage & need[i].u) && !(have & need[i].f)) usage &= ~need[i].u;
    return usage;
}

// A depth (or stencil) format for NVN format nf, mapped to vf: vf when the GPU has it as an attachment that is sampled,
// else another of the same kind that is (one with stencil for one with stencil), else one that is an attachment at all.
// Never a colour format: a colour image as a depth attachment is invalid, and an Adreno lost the device on it (#40)
static VkFormat depth_format(uint32_t nf, VkFormat vf) {
    const VkFormatFeatureFlags att = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT, smp = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((fmt_features(vf) & (att | smp)) == (att | smp)) return vf;
    bool stencil = renderer_format_has_stencil(nf);
    VkFormat cand[6];
    int n = 0;
    cand[n++] = vf;
    if (stencil) cand[n++] = depth24_stencil8(), cand[n++] = VK_FORMAT_D32_SFLOAT_S8_UINT, cand[n++] = VK_FORMAT_D24_UNORM_S8_UINT;
    else cand[n++] = VK_FORMAT_D32_SFLOAT, cand[n++] = VK_FORMAT_X8_D24_UNORM_PACK32, cand[n++] = VK_FORMAT_D16_UNORM,
         cand[n++] = depth24_stencil8();
    VkFormat pick = VK_FORMAT_UNDEFINED;
    for (int pass = 0; pass < 2 && pick == VK_FORMAT_UNDEFINED; pass++)
        for (int i = 0; i < n && pick == VK_FORMAT_UNDEFINED; i++)
            if ((fmt_features(cand[i]) & (pass ? att : att | smp)) == (pass ? att : att | smp)) pick = cand[i];
    if (pick == VK_FORMAT_UNDEFINED) pick = vf;
    static int nlog;
    if (nlog++ < 8)
        LOG("[vk] depth format %d (nvn %#x) not usable as a sampled attachment (features %#x): %d instead (%#x)\n", vf, nf,
            fmt_features(vf), pick, fmt_features(pick));
    return pick;
}

// ---- wide render targets
// The game renders into RGBA8 targets only. A night sky leaves the scene pass a few codes above black (here R 5-18,
// G 12-28, B 15-32 over the whole sky) and the post passes after it (exposure, colour grading) brighten it several
// times, so the codes end up 2-5 apart on screen: bands. Render targets the game made RGBA8 are rendered as RGBA16
// UNORM instead (the same [0, 1] range, clamping and blending, 8 more bits), so only the final picture is rounded to
// 8 bits. Every RGBA8 2D texture the game renders into is re-made wide before its first pass (vk_rt_widen), except
// FSR's input (the post-processed picture: the brightening is done by then); exec.c's copies between such a target and
// guest memory convert. [Graphics] SmoothGradients (off by default: it costs GPU time), live: targets are re-made at
// their next pass.
bool vk_wide_rt_on(void) {
    static int supported = -1;
    if (supported < 0) {
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        supported = format_supports(VK_FORMAT_R16G16B16A16_UNORM, want);
        if (!supported) LOG("[vk] RGBA16 UNORM render targets not supported: SmoothGradients has no effect\n");
    }
    return supported && config_live_smooth_gradients();
}

// ================================================================== images
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_ALL,
                              .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .image = img, .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_STAGES_ALL, 0, 0, NULL, 0, NULL, 1, &b);
}

// Objects destroyed by the guest (or replaced) are kept until the submissions that may use them have completed.
typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    VkFramebuffer fb;
    VkBuffer buf;
    uint64_t seq;
    bool bcn, render_target;
    uint32_t width, height, samples;
    VkFormat format;
} Dead;
static _Atomic int64_t bcn_bytes;  // (the [mem] line: the expanded BC texture images, whether decoded on GPU or CPU, vk_bcn_bytes)
int64_t vk_bcn_bytes(void) { return atomic_load_explicit(&bcn_bytes, memory_order_relaxed); }
static Dead *dead;
static int ndead, cap_dead;
static void views_forget(TexBackend *b);
static void up_forget(TexBackend *b);

void vk_collect_dead(void) {
    uint64_t done = vk_completed_seq();
    uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
    int k = 0;
    for (int i = 0; i < ndead; i++) {
        if (dead[i].seq > done) { dead[k++] = dead[i]; continue; }
        if (dead[i].fb) vkDestroyFramebuffer(g_vk.dev, dead[i].fb, NULL);
        else if (dead[i].buf) vmaDestroyBuffer(g_vk.vma, dead[i].buf, dead[i].mem);
        else if (dead[i].view) vkDestroyImageView(g_vk.dev, dead[i].view, NULL);
        else {
            if (dead[i].render_target && rt_log_enabled())
                LOG("[rt] destroy image=%p size=%ux%u samples=%u format=%d (GPU sequence %llu completed)\n",
                    (void *)(uintptr_t)dead[i].img, dead[i].width, dead[i].height, dead[i].samples,
                    (int)dead[i].format, (unsigned long long)dead[i].seq);
            if (dead[i].mem) {
                VmaAllocationInfo info;
                vmaGetAllocationInfo(g_vk.vma, dead[i].mem, &info);
                vk_image_bytes_add(-(int64_t)info.size);
                if (dead[i].bcn) atomic_fetch_sub_explicit(&bcn_bytes, (int64_t)info.size, memory_order_relaxed);
            }
            vmaDestroyImage(g_vk.vma, dead[i].img, dead[i].mem);
        }
    }
    if (HITCH_ON && k < ndead) hitch_add(HC_DEAD, plat_now_ns() - t0, (uint64_t)(ndead - k));
    ndead = k;
}

static void defer(Dead d) {
    if (ndead == cap_dead) { cap_dead = cap_dead ? cap_dead * 2 : 256; dead = realloc(dead, cap_dead * sizeof *dead); }
    d.seq = vk_pending_seq();
    dead[ndead++] = d;
}

void vk_defer_image(VkImage img, VmaAllocation mem) { defer((Dead){.img = img, .mem = mem}); }
void vk_defer_view(VkImageView v) { vk_framebuffers_forget_view(v); defer((Dead){.view = v}); }
void vk_defer_framebuffer(VkFramebuffer f) { defer((Dead){.fb = f}); }
void vk_defer_buffer(VkBuffer b, VmaAllocation mem) { defer((Dead){.buf = b, .mem = mem}); }

// The device's memory in MB. (test) MHGU_RAM_MB=<n>: as if it had that much (a 2.8 GB phone's choices on a bigger one)
uint64_t vk_ram_mb(void) {
    static uint64_t mb;
    if (!mb) {
#ifdef _WIN32
        mb = (uint64_t)SDL_GetSystemRAM();
#else
        mb = ((uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE)) >> 20;
#endif
        const char *e = getenv("MHGU_RAM_MB");
        if (e && atoi(e) > 0) {
            mb = (uint64_t)atoi(e);
            LOG("[vk] (test) memory taken as %llu MB\n", (unsigned long long)mb);
        }
    }
    return mb;
}

// A phone with little memory and no BC support: every decoded texture takes four to eight times what it does compressed.
// There, 3D textures (those with mipmaps: menus and text have none, and stay sharp) lose their largest level, a quarter
// of the memory for a picture no sharper on such a screen. (Levels line up: the view's first level is the next one.)
static bool low_memory_textures(void) {
    static int on = -1;
    if (on < 0) {
        uint64_t ram = vk_ram_mb() << 20;
        on = ram < 5ull << 30;
        if (on && g_config.full_textures) {
            LOG("[vk] %llu MB of memory, Full-size textures on: 3D textures keep their largest levels (at the player's own risk)\n",
                (unsigned long long)(ram >> 20));
            on = 0;
        }
        if (on) LOG("[vk] %llu MB of memory: 3D textures without their largest level\n", (unsigned long long)(ram >> 20));
    }
    return on;
}

// 3 GB or less (phones that ran out of GPU memory, vkQueueSubmit failing after minutes): big 3D textures lose two levels
static bool very_low_memory_textures(void) {
    static int on = -1;
    if (on < 0) {
#ifdef _WIN32
        on = 0;
#else
        on = vk_ram_mb() < 3584 && !g_config.full_textures;
        if (on) LOG("[vk] 3.5 GB or less: big 3D textures without their two largest levels\n");
#endif
    }
    return on;
}
bool vk_low_memory_device(void) { return vk_ram_mb() < 5 * 1024; }  // (Full-size textures menu visibility)

// ---- (MHGU_PERF_FMTLIST, a test until measured) Every colour image is made with VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT and no
// list of the formats its views may have, which some drivers take as a reason not to compress it (a Mali's AFBC, an
// Adreno's UBWC). Set at all (=0 too), the log says at start what the driver makes of it (fmt_probe: an image's memory
// size with the flag, with a list, without the flag) and names each pair of image / view formats the game's views ask for
// (vk_view). =1: an image no game view can read as another format - expanded from BCn or ASTC, widened or a
// fallback format: vk_view keeps their own format - gets its own format and its sRGB / UNORM twin (raw_view) as its list,
// or no flag where it has no twin.
static int fmtlist_on(void) {
    static int on = -2;
    if (on == -2) {
        const char *e = getenv("MHGU_PERF_FMTLIST");
        on = e ? atoi(e) : (diag_detailed_log_enabled() ? 0 : -1);  // DetailedLog: probe only; leave image creation unchanged
        if (on >= 0) LOG("[perf] MHGU_PERF_FMTLIST=%d%s\n", on,
                         e ? "" : " (probe only, enabled by DetailedLog)");
    }
    return on;
}
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}
// What the driver does with the flag: the memory an RGBA8 render target and texture need (a compressed image needs more:
// its headers), with the flag and no list, with a list of the format and its twin, of the format alone, and without it
static void fmt_probe(void) {
    static const struct { uint32_t w, h, levels; const char *what; } im[] = {
        {1024, 1024, 1, "render target 1024x1024"}, {1640, 720, 1, "render target 1640x720"},
        {1024, 1024, 11, "texture 1024x1024, 11 levels"}};
    static const char *const kind[4] = {"mutable", "mutable + list (UNORM, SRGB)", "mutable + list (UNORM)", "not mutable"};
    for (int i = 0; i < 3; i++) {
        char line[400];
        int n = snprintf(line, sizeof line, "[perf] formats: RGBA8 %s:", im[i].what);
        for (int k = 0; k < 4; k++) {
            VkFormat list[2] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB};
            VkImageFormatListCreateInfo fl = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                              .viewFormatCount = k == 1 ? 2 : 1, .pViewFormats = list};
            VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = k == 1 || k == 2 ? &fl : NULL,
                                    .flags = k < 3 ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0, .imageType = VK_IMAGE_TYPE_2D,
                                    .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {im[i].w, im[i].h, 1},
                                    .mipLevels = im[i].levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                    .tiling = VK_IMAGE_TILING_OPTIMAL,
                                    .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                             VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                    .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
            VkImage img;
            VkMemoryRequirements r = {0};
            if (vkCreateImage(g_vk.dev, &ci, NULL, &img) == VK_SUCCESS) {
                vkGetImageMemoryRequirements(g_vk.dev, img, &r);
                vkDestroyImage(g_vk.dev, img, NULL);
            }
            n += snprintf(line + n, sizeof line - (size_t)n, " %s %llu (align %llu)%s", kind[k], (unsigned long long)r.size,
                          (unsigned long long)r.alignment, k < 3 ? "," : "");
        }
        LOG("%s\n", line);
    }
    uint32_t ne = 0;
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, NULL);
    VkExtensionProperties *ep = calloc(ne ? ne : 1, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(g_vk.phys, NULL, &ne, ep);
    bool cc = false;
    for (uint32_t i = 0; i < ne; i++) cc |= !strcmp(ep[i].extensionName, "VK_EXT_image_compression_control");
    free(ep);
    LOG("[perf] formats: VK_EXT_image_compression_control %s\n", cc ? "available" : "not available");
}

// A texture that gets no image of its own: a size no image of this GPU can have (a texture made from garbage, "256 x
// 2396769997 x 1519567012", a cube array, on a Mali-G57 entering an area: its driver said out of host memory and the game
// stopped with an error, #198), or both tries in create_image failed. A 1x1 image stands in: never uploaded to (its guest
// memory isn't read), copied to or rendered into, and sampled as the empty dummy of the shader's kind (vk_view). The game
// goes on.
static void stand_in(NvnTexture *t, TexBackend *b, const char *why) {
    static int nlog;
    if (nlog++ < 20)
        LOG("[vk] texture nvn fmt %#x %ux%ux%u target %u, %u levels: %s, an empty 1x1 image stands in\n", t->format, t->width,
            t->height, t->depth, t->target, t->levels, why);
    b->bcn = BCN_NONE, b->astc_bw = b->astc_bh = 0, b->mip_skip = 0, b->wide = false;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VK_CHECK(vk_create_image(&ci, &b->image, &b->mem));
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->width = b->height = b->depth = b->layers = b->levels = b->samples = 1;
    b->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    b->base_type = VK_IMAGE_VIEW_TYPE_2D;
    b->stand_in = b->gpu_owned = b->uploaded = true;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, b->aspect);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    vk_full_barrier(cb);
}

static void create_image(NvnTexture *t, TexBackend *b) {
    VkFmt mf = fmt_of(t->format);
    {
        static bool probed;
        if (!probed && fmtlist_on() >= 0) probed = true, fmt_probe();
    }
    uint32_t tw = t->width ? t->width : 1, th = t->height ? t->height : 1;
    VkImageType type = VK_IMAGE_TYPE_2D;
    uint32_t layers = 1, depth = 1;
    switch (t->target) {
    case 0: type = VK_IMAGE_TYPE_1D; th = 1; break;
    case 2: type = VK_IMAGE_TYPE_3D; depth = t->depth ? t->depth : 1; break;
    case 3: type = VK_IMAGE_TYPE_1D; layers = t->height ? t->height : 1; th = 1; break;
    case 4: case 6: layers = t->depth ? t->depth : 1; break;
    case 8: layers = 6; break;
    case 9: layers = t->depth ? t->depth : 6; break;
    default: break;
    }
    uint32_t levels = t->levels ? t->levels : 1;
    {   // never more levels than the size allows (odd guest values)
        uint32_t m = 1, sz = tw > th ? tw : th;
        if (depth > sz) sz = depth;
        while (sz > 1) { sz >>= 1; m++; }
        if (levels > m) levels = m;
    }
    uint32_t samples = t->samples > 1 ? t->samples : 1;
    if (samples > 1) levels = 1;
    {   // (a size beyond this GPU's images: the driver is never asked for it, stand_in)
        static int64_t test_most = -1;  // (test) MHGU_TEST_IMAGE_MAX=<n>: as if no image could be wider or taller than n
        if (test_most < 0) {
            const char *e = getenv("MHGU_TEST_IMAGE_MAX");
            test_most = e && atoi(e) > 0 ? atoi(e) : 0;
        }
        const VkPhysicalDeviceLimits *l = &g_vk.props.limits;
        uint32_t most = type == VK_IMAGE_TYPE_1D ? l->maxImageDimension1D
                      : type == VK_IMAGE_TYPE_3D ? l->maxImageDimension3D : l->maxImageDimension2D;
        if (test_most && (uint32_t)test_most < most) most = (uint32_t)test_most;
        if (tw > most || th > most || depth > most || layers > l->maxImageArrayLayers) {
            stand_in(t, b, "larger than this GPU's images");
            return;
        }
    }
    VkFormat vf = mf.vf;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    b->astc_bw = b->astc_bh = 0;
    b->bcn = BCN_NONE;
    b->mip_skip = 0;
    bool depthfmt = renderer_format_is_depth(t->format);
    if (depthfmt) vf = depth_format(t->format, vf);  // (a depth format stays one: below, only what it can do is asked)
    else if (!format_supports(vf, need) ||
             (!g_vk.astc && vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)) {
        bool astc = vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        const FormatInfo *fi = t->layout.fmt;
        int bcn = vf == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || vf == VK_FORMAT_BC1_RGBA_SRGB_BLOCK ? BCN_BC1
                : vf == VK_FORMAT_BC2_UNORM_BLOCK || vf == VK_FORMAT_BC2_SRGB_BLOCK           ? BCN_BC2
                : vf == VK_FORMAT_BC3_UNORM_BLOCK || vf == VK_FORMAT_BC3_SRGB_BLOCK           ? BCN_BC3
                : vf == VK_FORMAT_BC4_UNORM_BLOCK                                             ? BCN_BC4U
                : vf == VK_FORMAT_BC4_SNORM_BLOCK                                             ? BCN_BC4S
                : vf == VK_FORMAT_BC5_UNORM_BLOCK                                             ? BCN_BC5U
                : vf == VK_FORMAT_BC5_SNORM_BLOCK                                             ? BCN_BC5S
                : vf == VK_FORMAT_BC7_UNORM_BLOCK || vf == VK_FORMAT_BC7_SRGB_BLOCK           ? BCN_BC7
                : vf == VK_FORMAT_BC6H_SFLOAT_BLOCK                                           ? BCN_BC6HS
                : vf == VK_FORMAT_BC6H_UFLOAT_BLOCK                                           ? BCN_BC6HU
                                                                                              : BCN_NONE;
        if (bcn && fi && fi->bw == 4 && fi->bh == 4) {  // BC without native sampling: decoded by compute or CPU into a plain format at upload
            bool srgb = vf == VK_FORMAT_BC1_RGBA_SRGB_BLOCK || vf == VK_FORMAT_BC2_SRGB_BLOCK ||
                        vf == VK_FORMAT_BC3_SRGB_BLOCK || vf == VK_FORMAT_BC7_SRGB_BLOCK;
            b->bcn = (uint8_t)bcn;
            vf = bcn == BCN_BC6HS || bcn == BCN_BC6HU ? VK_FORMAT_R16G16B16A16_SFLOAT
               : bcn == BCN_BC4S || bcn == BCN_BC5S   ? VK_FORMAT_R8G8B8A8_SNORM
               : srgb                                 ? VK_FORMAT_R8G8B8A8_SRGB
                                                      : VK_FORMAT_R8G8B8A8_UNORM;
            b->bcn_tb = (uint8_t)bcn_texel_bytes(bcn);
            // one and two channels in their own size (sampled the same: the missing ones read 0, alpha 1)
            VkFormat narrow = bcn == BCN_BC4U ? VK_FORMAT_R8_UNORM : bcn == BCN_BC4S ? VK_FORMAT_R8_SNORM
                            : bcn == BCN_BC5U ? VK_FORMAT_R8G8_UNORM : bcn == BCN_BC5S ? VK_FORMAT_R8G8_SNORM : VK_FORMAT_UNDEFINED;
            if (narrow != VK_FORMAT_UNDEFINED && format_supports(narrow, need)) {
                vf = narrow;
                b->bcn_tb = bcn == BCN_BC4U || bcn == BCN_BC4S ? 1 : 2;
            }
            if (levels >= 4 && layers == 1 && depth == 1 && samples == 1 && type == VK_IMAGE_TYPE_2D && t->target != 8 &&
                t->target != 9 && (tw >= 256 || th >= 256) && tw >= 4 && th >= 4 && (low_memory_textures() || g_config.low_end))
                b->mip_skip = (g_config.low_end || very_low_memory_textures()) && levels >= 5 && (tw >= 512 || th >= 512) ? 2
                            : g_config.low_end >= LOW_END_TOASTER && levels >= 5 ? 2  // (Toaster, Brick: the 256s too)
                                                                                 : 1;
            static int nlog;
            if (nlog++ < 4) LOG("[vk] native BC format %d not supported: compute decode is attempted when eligible; otherwise CPU fallback\n", mf.vf);
            if (nlog <= 20)
                diag_log_detail("[tex] BC CPU fallback: NVN format %#x, %ux%u, %u levels, mip skip %u\n",
                                t->format, tw, th, levels, b->mip_skip);
        } else if (astc && fi && fi->bpb == 16) {  // decoded on the CPU into an RGBA8 image of the same colour space
            b->astc_bw = fi->bw;
            b->astc_bh = fi->bh;
            b->astc_srgb = t->format >= 0x87;
            vf = b->astc_srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
            diag_log_detail("[tex] ASTC CPU fallback: NVN format %#x, %ux%u, block %ux%u, %s\n",
                            t->format, tw, th, b->astc_bw, b->astc_bh, b->astc_srgb ? "sRGB" : "UNORM");
        } else {
            static int nlog;
            if (nlog++ < 20) LOG("[vk] format %d (nvn %#x) not supported: RGBA8 instead\n", vf, t->format);
            vf = VK_FORMAT_R8G8B8A8_UNORM;
        }
    }
    if (b->wide) vf = VK_FORMAT_R16G16B16A16_UNORM;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (depthfmt) {
        usage = vk_usage_supported(vf, usage | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        static int nlog;
        if (usage != (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) && nlog++ < 4)
            LOG("[vk] depth format %d: usage %#x only (what the GPU has for it)\n", vf, usage);
    } else if (format_supports(vf, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImageCreateFlags flags = 0;
    if (!depthfmt) flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;  // format views (NVN texture views, raw sRGB views)
    if (type == VK_IMAGE_TYPE_2D && layers >= 6 && tw == th && samples == 1) flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    // (MHGU_PERF_FMTLIST=1, above) an image of a format the game's views never ask for: its own and its twin only
    VkFormat vlist[2] = {vf, srgb_twin(vf)};
    VkImageFormatListCreateInfo fl = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, .viewFormatCount = 2,
                                      .pViewFormats = vlist};
    bool listed = !depthfmt && fmtlist_on() == 1 && vf != mf.vf;
    if (listed && vlist[1] == VK_FORMAT_UNDEFINED) flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, listed = false;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = listed ? &fl : NULL, .flags = flags,
                            .imageType = type, .format = vf,
                            .extent = {tw >> b->mip_skip, th >> b->mip_skip, depth}, .mipLevels = levels - b->mip_skip,
                            .arrayLayers = layers,
                            .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vk_create_image(&ci, &b->image, &b->mem);
    if (r != VK_SUCCESS) {
        LOG("[vk] image creation failed (%d): nvn fmt %#x %ux%ux%u target %u\n", r, t->format, t->width, t->height, t->depth, t->target);
        ci.format = vf = VK_FORMAT_R8G8B8A8_UNORM;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        ci.flags &= ~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, ci.pNext = NULL;  // (as before: any view)
        if ((r = vk_create_image(&ci, &b->image, &b->mem)) != VK_SUCCESS) {  // (it stopped the game here, #198)
            LOG("[vk] image creation failed (%d) as RGBA8 too\n", r);
            stand_in(t, b, "no image could be made");
            return;
        }
        depthfmt = false;
    }
    b->format = vf;
    b->render_target = (ci.usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
    if (b->render_target && rt_log_enabled())
        LOG("[rt] create image=%p size=%ux%u samples=%u format=%d source=guest-texture\n",
            (void *)(uintptr_t)b->image, tw, th, samples, (int)vf);
    if (b->bcn != BCN_NONE) {
        VmaAllocationInfo info;
        vmaGetAllocationInfo(g_vk.vma, b->mem, &info);
        atomic_fetch_add_explicit(&bcn_bytes, (int64_t)info.size, memory_order_relaxed);
    }
    b->width = tw; b->height = th; b->depth = depth; b->layers = layers; b->levels = levels; b->samples = samples;
    b->aspect = depthfmt ? aspect_of(t->format) : VK_IMAGE_ASPECT_COLOR_BIT;
    b->base_type = type == VK_IMAGE_TYPE_1D ? (layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D)
                 : type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D
                 : t->target == 8 ? VK_IMAGE_VIEW_TYPE_CUBE : t->target == 9 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
                 : layers > 1 || t->target == 4 || t->target == 6 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, b->aspect);
    // new images start zeroed (fresh memory on the Switch reads as whatever; zero is stable and matches the GPU
    // clears the game expects for never-written stencil)
    VkImageSubresourceRange rg = {b->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    if (depthfmt) {
        VkClearDepthStencilValue zero = {0.0f, 0};
        if (ci.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)  // (a format the GPU can't copy into can't be cleared this way either)
            vkCmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    } else if (!(vf >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)) {
        VkClearColorValue zero = {{0, 0, 0, 0}};
        vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    }
    vk_full_barrier(cb);
}

static uint32_t level_w(const TexBackend *b, uint32_t lv) { uint32_t v = b->width >> lv; return v ? v : 1; }
static uint32_t level_h(const TexBackend *b, uint32_t lv) { uint32_t v = b->height >> lv; return v ? v : 1; }

static void destroy_image(TexBackend *b) {
    if (b->ms) { destroy_image(b->ms); free(b->ms); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    views_forget(b);
    if (b->image || b->mem)
        defer((Dead){.img = b->image, .mem = b->mem, .bcn = b->bcn != BCN_NONE,
                     .render_target = b->render_target, .width = b->width, .height = b->height,
                     .samples = b->samples, .format = b->format});
    b->image = VK_NULL_HANDLE;
    b->mem = VK_NULL_HANDLE;
}

// A multisampled image of b's format and size (one level, one layer), in `layout`. NULL: could not be created.
static TexBackend *ms_image(TexBackend *b, VkFormat format, VkImageAspectFlags aspect, uint32_t samples,
                            VkImageUsageFlags usage, VkImageLayout layout) {
    bool depth = aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                            .imageType = VK_IMAGE_TYPE_2D, .format = format, .extent = {b->width, b->height, 1},
                            .mipLevels = 1, .arrayLayers = 1, .samples = (VkSampleCountFlagBits)samples,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    TexBackend *m = calloc(1, sizeof *m);
    VkResult r = vk_create_image(&ci, &m->image, &m->mem);
    if (r != VK_SUCCESS) {
        static int nlog;
        if (nlog++ < 5) LOG("[vk] MSAA image %ux%u x%u failed (%d)\n", b->width, b->height, samples, r);
        free(m);
        return NULL;
    }
    m->format = format;
    m->width = b->width; m->height = b->height; m->depth = m->layers = m->levels = 1; m->samples = samples;
    m->aspect = aspect;
    m->render_target = (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
    if (m->render_target && rt_log_enabled())
        LOG("[rt] create image=%p size=%ux%u samples=%u format=%d source=msaa-companion\n",
            (void *)(uintptr_t)m->image, m->width, m->height, m->samples, (int)m->format);
    m->base_type = VK_IMAGE_VIEW_TYPE_2D;
    m->gpu_owned = true;
    VkImageMemoryBarrier ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_ALL,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = layout,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = m->image, .subresourceRange = {m->aspect, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(vk_upload_cmd(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_STAGES_ALL, 0, 0, NULL, 0, NULL, 1, &ib);
    return m;
}

// MSAA (exec.c begin_pass): the multisampled image b's 3D scene passes render into. Only ever a render target (and a
// transfer source for its resolve: exec.c vk_ms_resolve), kept in the attachment layout: on GCN1 a multisampled image
// that shaders may read loses its compression (the scene passes took several times longer). NULL: not created.
TexBackend *vk_tex_ms(TexBackend *b, uint32_t samples) {
    bool depth = b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    TexBackend *m = b->ms;
    if (m && m->samples == samples && m->width == b->width && m->height == b->height && m->format == b->format) return m;
    if (m) { destroy_image(m); free(m); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    b->ms = ms_image(b, b->format, b->aspect, samples, VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                     (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT),
                     depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    return b->ms;
}

// A shader-readable copy of the multisampled depth image m (exec.c vk_ms_resolve copies it there to resolve it).
TexBackend *vk_tex_ms_readable(TexBackend *m) {
    if (!m->ms) m->ms = ms_image(m, m->format, m->aspect, m->samples, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                 VK_IMAGE_LAYOUT_GENERAL);
    return m->ms;
}

static TexBackend *tex_backend(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (b) return b;
    vk_collect_dead();
    b = calloc(1, sizeof *b);
    uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
    create_image(t, b);
    if (HITCH_ON) hitch_add(HC_TEX_CREATE, plat_now_ns() - t0, 0);
    t->backend = b;
    return b;
}

void backend_texture_table_lock(void) { vk_lock(); }
void backend_texture_table_unlock(void) { vk_unlock(); }

void backend_texture_destroyed(NvnTexture *t) {
    // Caller holds the table lock through the backend resource release and free(t).
    uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
    TexBackend *b = t->backend;
    if (b) {
        up_forget(b);  // (its first upload's hash, if still to come, goes nowhere)
        destroy_image(b);
        free(b->pending_rgba);
        free(b);
    }
    t->backend = NULL;
    if (HITCH_ON) hitch_add(HC_TEX_DESTROY, plat_now_ns() - t0, 0);
}

// ================================================================== page write tracking
// Generations per guest heap page: each write tracking query (the OS resets its bits) stamps the pages it saw written
// with a new generation; a texture compares against the generation of its last check.
#define PT_PAGE 4096ull
static uint32_t *pt_gen;
static uint32_t pt_cur = 1;
static int pt_state = -1;  // 1 tracking, 0 none

static bool pt_init(void) {
    if (pt_state >= 0) return pt_state;
    uint64_t pg = PT_PAGE, one;
    int n = plat_written_pages((uint64_t)(uintptr_t)G2H(HEAP_BASE), PT_PAGE, &one, 1, &pg);
    pt_state = n >= 0 && pg == PT_PAGE;
    if (!pt_state) { diag_log_detail("[vk] no page write tracking (%d): textures are checked by hashing\n", n); return false; }
    pt_gen = calloc(HEAP_MAX / PT_PAGE, sizeof *pt_gen);
    pt_gen[0] = ++pt_cur;
    return true;
}

// Generation of the heap page holding guest address addr (as of the last vk_pages_changed over it); 0: unknown.
uint32_t vk_page_gen(uint64_t addr) {
    if (!pt_gen || addr < HEAP_BASE || addr - HEAP_BASE >= HEAP_MAX) return 0;
    return pt_gen[(addr - HEAP_BASE) / PT_PAGE];
}

int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now) {
    if (!size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX || !pt_init()) return -1;
    uint64_t lo = (addr - HEAP_BASE) & ~(PT_PAGE - 1), hi = (addr - HEAP_BASE + size + PT_PAGE - 1) & ~(PT_PAGE - 1);
    static uint64_t pages[4096];
    uint64_t pg = PT_PAGE, host0 = (uint64_t)(uintptr_t)G2H(HEAP_BASE);
    int n = plat_written_pages(host0 + lo, hi - lo, pages, 4096, &pg);
    if (n < 0) return -1;
    uint32_t g = ++pt_cur;
    if (n >= 4096) for (uint64_t p = lo / PT_PAGE; p < hi / PT_PAGE; p++) pt_gen[p] = g;
    else for (int k = 0; k < n; k++) pt_gen[(pages[k] - host0) / PT_PAGE] = g;
    *now = g;
    for (uint64_t p = lo / PT_PAGE; p < hi / PT_PAGE; p++)
        if (pt_gen[p] > since) return 1;
    return 0;
}

// (a log line) the pages of [addr, addr + size) written after generation `since`, as vk_pages_changed last saw them
static uint32_t pages_written(uint64_t addr, uint64_t size, uint32_t since) {
    if (!pt_gen || !size || addr < HEAP_BASE || addr - HEAP_BASE + size > HEAP_MAX) return 0;
    uint64_t lo = (addr - HEAP_BASE) / PT_PAGE, hi = (addr - HEAP_BASE + size + PT_PAGE - 1) / PT_PAGE;
    uint32_t n = 0;
    for (uint64_t p = lo; p < hi; p++) n += pt_gen[p] > since;
    return n;
}

// ================================================================== uploads (change detected)
// Four independent lanes (dynamic textures are hashed every frame). Values are only compared within a run.
static uint64_t hash_full(const uint8_t *p, uint64_t n) {
    uint64_t h0 = 0x9E3779B97F4A7C15ull ^ n, h1 = 0xC2B2AE3D27D4EB4Full, h2 = 0x165667B19E3779F9ull, h3 = 0x27D4EB2F165667C5ull;
    uint64_t i = 0;
    // Two 32-byte groups per iteration reduce loop/control overhead on the hot
    // full-texture hash path. Each lane is updated in the same byte order as before.
    for (; n - i >= 64; i += 64) {
        uint64_t v[8];
        memcpy(v, p + i, 64);
        h0 = (h0 ^ v[0]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[1]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[2]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[3]) * 0x100000001B3ull; h3 ^= h3 >> 29;
        h0 = (h0 ^ v[4]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[5]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[6]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[7]) * 0x100000001B3ull; h3 ^= h3 >> 29;
    }
    for (; n - i >= 32; i += 32) {
        uint64_t v[4];
        memcpy(v, p + i, 32);
        h0 = (h0 ^ v[0]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[1]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[2]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[3]) * 0x100000001B3ull; h3 ^= h3 >> 29;
    }
    uint64_t h = h0 ^ (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xC2B2AE3D27D4EB4Full) ^ (h3 * 0x165667B19E3779F9ull);
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 31);
}

static uint64_t fnv_sample(const uint8_t *p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
    uint64_t step = n > 4096 ? n / 4096 : 1;
    for (uint64_t i = 0; i < n; i += step) { h ^= p[i]; h *= 1099511628211ull; }
    return h ^ n;
}

static pthread_mutex_t pending_lock = PTHREAD_MUTEX_INITIALIZER;

static void upload_pending(TexBackend *b) {
    pthread_mutex_lock(&pending_lock);
    void *px = b->pending_rgba;
    uint32_t w = b->pending_w, h = b->pending_h, stride = b->pending_stride;
    b->pending_rgba = NULL;
    pthread_mutex_unlock(&pending_lock);
    if (!px) return;
    b->ms_valid = false;
    if (w > b->width) w = b->width;
    if (h > b->height) h = b->height;
    VkSpan s = vk_transient_copy(px, (uint64_t)stride * h, 16);
    free(px);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = stride / 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    vkCmdCopyBufferToImage(vk_upload_cmd(), s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
    vk_lost_upload(true, (uint64_t)stride * h, w, h, b->format);
}

// ---- an upload's work: bands of guest memory, each hashed and then copied into staging memory
// A texture's layers and levels are cut into bands of about BAND bytes of guest memory: whole rows of GOB blocks of a
// block-linear level (8 << block height rows each), rows of a linear one; a 3D level, or a level decoded on the CPU (BCn,
// ASTC), is one band. BC levels decoded by compute record their dispatch and image copy directly. Whoever runs a band
// hashes it, then copies it. The texture's hash is its bands' hashes in order,
// so the check (hash only, on the render thread) and a first upload (on the workers) hash it the same way. A band is
// hashed right before it is copied: a write the game makes meanwhile can only make the next check see a change (one
// upload too many), never leave a hash of data that was not copied.
#define BAND (1u << 20)
enum { CV_NONE, CV_RGB8, CV_BCN, CV_ASTC };  // what a band's rows become: themselves, RGBA8 from RGB8, decoded texels
typedef struct UpRec {  // a first upload's band hashes (filled by its jobs), made its texture's at the submission
    TexBackend *b;
    struct UpRec *next;
    uint32_t n;
    uint64_t h[];
} UpRec;
typedef struct {
    UpRec *rec;          // the band's hash goes to rec->h[band] (NULL: copied only)
    const uint8_t *src;  // guest memory: rows of blocks, block-linear (stride 0) or linear (stride bytes apart)
    uint8_t *dst;        // staging memory (NULL: hashed only)
    uint64_t len;        // the guest bytes hashed
    uint64_t output_bytes; // decoded texels represented by this band (for DetailedLog)
    uint32_t band, wb, hb, d, bpb, bh, bd, stride, w, h;  // (w, h: a decoded level's texels)
    uint8_t conv, bcn, tb, abw, abh, srgb;
} UpJob;

static uint64_t band_mix(uint64_t acc, uint64_t h) {
    acc = (acc ^ h) * 0x9E3779B97F4A7C15ull;
    return acc ^ (acc >> 31);
}

static uint64_t rec_hash(const UpRec *r) {
    uint64_t acc = 0x27D4EB2F165667C5ull;
    for (uint32_t i = 0; i < r->n; i++) acc = band_mix(acc, r->h[i]);
    return band_mix(acc, r->n);
}

// The bands' hash made the texture's (a copy of the same contents as before ends MHGU_PERF_TEXSTREAM's streak)
static void rec_finish(const UpRec *r) {
    uint64_t h = rec_hash(r);
    if (h == r->b->data_hash) r->b->chg_run = 0;
    r->b->data_hash = h;
}

// Bounded content cache for results of software BCn / ASTC decoding. It stores decoded pixels, not Vulkan
// images: image lifetime, views, and deferred destruction remain owned by each NVN texture.
typedef struct DecodedCacheEntry {
    struct DecodedCacheEntry *next, *prev, *hash_next;
    uint64_t key, bytes, decode_ns;
    uint8_t *pixels;
} DecodedCacheEntry;
static pthread_once_t decoded_cache_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t decoded_cache_lock = PTHREAD_MUTEX_INITIALIZER;
static DecodedCacheEntry *decoded_cache, *decoded_cache_tail;  // most-recent first, least-recent last
#define DECODE_CACHE_BUCKETS 256
static DecodedCacheEntry *decoded_cache_buckets[DECODE_CACHE_BUCKETS];
static uint64_t decoded_cache_bytes, decoded_cache_budget = 64ull << 20;
static uint32_t decoded_cache_entries;
static _Atomic uint64_t decoded_cache_hits, decoded_cache_misses, decoded_cache_evictions;
static _Atomic uint64_t decoded_cache_bytes_reused, decoded_cache_ns_saved, decoded_cache_skipped_large;
static _Atomic bool decoded_cache_pressure;
#define DECODE_CACHE_MAX_ENTRY (16ull << 20)
#define DECODE_CACHE_MAX_ENTRIES 256

static uint32_t decoded_cache_bucket(uint64_t key) {
    return (uint32_t)(key ^ (key >> 32)) & (DECODE_CACHE_BUCKETS - 1);
}

// Promote an existing entry or insert a new one at the LRU head. Caller holds decoded_cache_lock.
static void decoded_cache_lru_front(DecodedCacheEntry *e) {
    if (decoded_cache == e) return;
    if (e->prev) e->prev->next = e->next;
    if (e->next) e->next->prev = e->prev;
    else if (decoded_cache_tail == e) decoded_cache_tail = e->prev;
    e->prev = NULL;
    e->next = decoded_cache;
    if (decoded_cache) decoded_cache->prev = e;
    else decoded_cache_tail = e;
    decoded_cache = e;
}

// Remove the least-recent entry from both indexes. Caller holds decoded_cache_lock.
static DecodedCacheEntry *decoded_cache_evict_tail(void) {
    DecodedCacheEntry *e = decoded_cache_tail;
    if (!e) return NULL;
    uint32_t bucket = decoded_cache_bucket(e->key);
    DecodedCacheEntry **link = &decoded_cache_buckets[bucket];
    while (*link && *link != e) link = &(*link)->hash_next;
    if (*link) *link = e->hash_next;
    if (e->prev) e->prev->next = NULL;
    else decoded_cache = NULL;
    decoded_cache_tail = e->prev;
    e->next = e->prev = e->hash_next = NULL;
    return e;
}

static void decoded_cache_init(void) {
    const char *e = getenv("MHGU_TEX_DECODE_CACHE_MB");
    if (e && *e) {
        char *end = NULL;
        long mb = strtol(e, &end, 10);
        if (end != e && !*end) {
            if (mb < 0) mb = 0;
            if (mb > 256) mb = 256;
            decoded_cache_budget = (uint64_t)mb << 20;
        }
    }
    if (diag_detailed_log_enabled())
        diag_log_detail("[tex-cache] decoded CPU cache: %llu MiB budget, %llu MiB maximum entry (MHGU_TEX_DECODE_CACHE_MB)\n",
                        (unsigned long long)(decoded_cache_budget >> 20),
                        (unsigned long long)(DECODE_CACHE_MAX_ENTRY >> 20));
}

// Android's system-memory monitor calls this on pressure transitions. Cached pixels are only an optimisation:
// decoded Vulkan images remain owned by their textures, while this copy is discarded to return host RAM promptly.
void vk_tex_decode_cache_pressure(bool pressure) {
    bool previous = atomic_exchange_explicit(&decoded_cache_pressure, pressure, memory_order_acq_rel);
    if (previous == pressure) return;
    if (!pressure) {
        diag_log_detail("[tex-cache] Android memory pressure cleared; decoded CPU cache may repopulate\n");
        return;
    }

    pthread_mutex_lock(&decoded_cache_lock);
    DecodedCacheEntry *drop = decoded_cache;
    uint64_t bytes = decoded_cache_bytes;
    uint32_t entries = decoded_cache_entries;
    decoded_cache = decoded_cache_tail = NULL;
    memset(decoded_cache_buckets, 0, sizeof decoded_cache_buckets);
    decoded_cache_bytes = 0;
    decoded_cache_entries = 0;
    pthread_mutex_unlock(&decoded_cache_lock);

    while (drop) {
        DecodedCacheEntry *next = drop->next;
        free(drop);  // pixel storage is in the same allocation as its entry
        drop = next;
    }
    diag_log_detail("[tex-cache] Android memory pressure: cleared %u decoded entries (%.2f MiB); cache paused until memory recovers\n",
                    entries, bytes / 1048576.0);
}

static uint64_t decoded_cache_key(const UpJob *j, uint64_t source_hash) {
    uint64_t h = source_hash ^ 0x9E3779B97F4A7C15ull;
#define CACHE_MIX(v) do { h ^= (uint64_t)(v) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); h *= 0x100000001B3ull; } while (0)
    CACHE_MIX(j->len); CACHE_MIX(j->output_bytes);
    CACHE_MIX(j->w); CACHE_MIX(j->h); CACHE_MIX(j->wb); CACHE_MIX(j->hb); CACHE_MIX(j->d);
    CACHE_MIX(j->bpb); CACHE_MIX(j->bh); CACHE_MIX(j->bd); CACHE_MIX(j->stride);
    CACHE_MIX(j->conv); CACHE_MIX(j->bcn); CACHE_MIX(j->tb);
    CACHE_MIX(j->abw); CACHE_MIX(j->abh); CACHE_MIX(j->srgb);
#undef CACHE_MIX
    return h ^ (h >> 29);
}

// Copies while holding the lock so an LRU eviction cannot free the pixels mid-copy.
// Bucketed lookup shortens the lock-held search; promotion and eviction are O(1).
static bool decoded_cache_get(const UpJob *j, uint64_t key) {
    pthread_mutex_lock(&decoded_cache_lock);
    uint32_t bucket = decoded_cache_bucket(key);
    for (DecodedCacheEntry *e = decoded_cache_buckets[bucket]; e; e = e->hash_next) {
        if (e->key == key && e->bytes == j->output_bytes) {
            decoded_cache_lru_front(e);
            memcpy(j->dst, e->pixels, (size_t)e->bytes);
            atomic_fetch_add_explicit(&decoded_cache_hits, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&decoded_cache_bytes_reused, e->bytes, memory_order_relaxed);
            atomic_fetch_add_explicit(&decoded_cache_ns_saved, e->decode_ns, memory_order_relaxed);
            pthread_mutex_unlock(&decoded_cache_lock);
            return true;
        }
    }
    pthread_mutex_unlock(&decoded_cache_lock);
    atomic_fetch_add_explicit(&decoded_cache_misses, 1, memory_order_relaxed);
    return false;
}

static void decoded_cache_put(const UpJob *j, uint64_t key, uint64_t decode_ns) {
    if (atomic_load_explicit(&decoded_cache_pressure, memory_order_acquire)) return;
    uint64_t bytes = j->output_bytes;
    if (!bytes || bytes > DECODE_CACHE_MAX_ENTRY || bytes > decoded_cache_budget ||
        bytes > (uint64_t)(SIZE_MAX - sizeof(DecodedCacheEntry))) {
        atomic_fetch_add_explicit(&decoded_cache_skipped_large, 1, memory_order_relaxed);
        return;
    }
    // One contiguous allocation avoids a second allocator call and a separate pixel block per entry.
    DecodedCacheEntry *fresh = malloc(sizeof *fresh + (size_t)bytes);
    if (!fresh) return;
    memset(fresh, 0, sizeof *fresh);
    fresh->key = key, fresh->bytes = bytes, fresh->decode_ns = decode_ns;
    fresh->pixels = (uint8_t *)(fresh + 1);
    memcpy(fresh->pixels, j->dst, (size_t)bytes);

    pthread_mutex_lock(&decoded_cache_lock);
    if (atomic_load_explicit(&decoded_cache_pressure, memory_order_relaxed)) {
        pthread_mutex_unlock(&decoded_cache_lock);
        free(fresh);
        return;
    }
    uint32_t bucket = decoded_cache_bucket(key);
    for (DecodedCacheEntry *e = decoded_cache_buckets[bucket]; e; e = e->hash_next) {
        if (e->key == key && e->bytes == bytes) {
            pthread_mutex_unlock(&decoded_cache_lock);
            free(fresh);
            return;  // another worker populated the same content while this one decoded it
        }
    }
    while (decoded_cache && (decoded_cache_bytes + bytes > decoded_cache_budget ||
                             decoded_cache_entries >= DECODE_CACHE_MAX_ENTRIES)) {
        DecodedCacheEntry *old = decoded_cache_evict_tail();
        if (!old) break;
        decoded_cache_bytes -= old->bytes;
        decoded_cache_entries--;
        free(old);
        atomic_fetch_add_explicit(&decoded_cache_evictions, 1, memory_order_relaxed);
    }
    fresh->hash_next = decoded_cache_buckets[bucket];
    decoded_cache_buckets[bucket] = fresh;
    decoded_cache_lru_front(fresh);
    decoded_cache_bytes += bytes;
    decoded_cache_entries++;
    pthread_mutex_unlock(&decoded_cache_lock);
}

static void decoded_cache_report(void) {
    if (!diag_detailed_log_enabled()) return;
    static _Atomic uint64_t next_ns;
    uint64_t now = plat_now_ns(), due = atomic_load_explicit(&next_ns, memory_order_relaxed);
    if (now < due || !atomic_compare_exchange_strong_explicit(&next_ns, &due, now + 10000000000ull,
                                                               memory_order_relaxed, memory_order_relaxed)) return;
    uint64_t resident;
    pthread_mutex_lock(&decoded_cache_lock);
    resident = decoded_cache_bytes;
    pthread_mutex_unlock(&decoded_cache_lock);
    diag_log_detail("[tex-cache] 10 s: hits=%llu misses=%llu reused=%.2f MiB estimated-CPU-saved=%.2f ms evictions=%llu skipped-large=%llu resident=%.2f/%.2f MiB\n",
                    (unsigned long long)atomic_exchange_explicit(&decoded_cache_hits, 0, memory_order_relaxed),
                    (unsigned long long)atomic_exchange_explicit(&decoded_cache_misses, 0, memory_order_relaxed),
                    (double)atomic_exchange_explicit(&decoded_cache_bytes_reused, 0, memory_order_relaxed) / 1048576.0,
                    (double)atomic_exchange_explicit(&decoded_cache_ns_saved, 0, memory_order_relaxed) / 1e6,
                    (unsigned long long)atomic_exchange_explicit(&decoded_cache_evictions, 0, memory_order_relaxed),
                    (unsigned long long)atomic_exchange_explicit(&decoded_cache_skipped_large, 0, memory_order_relaxed),
                    resident / 1048576.0, decoded_cache_budget / 1048576.0);
}

static void run_job(const UpJob *j) {
    bool software_decode = j->conv == CV_BCN || j->conv == CV_ASTC;
    if (!j->dst) {
        if (j->rec) j->rec->h[j->band] = hash_full(j->src, j->len);
        return;
    }
    bool detail = diag_detailed_log_enabled() && software_decode;
    if (software_decode) pthread_once(&decoded_cache_once, decoded_cache_init);
    bool cacheable = software_decode && !atomic_load_explicit(&decoded_cache_pressure, memory_order_acquire) &&
                     j->output_bytes && j->output_bytes <= DECODE_CACHE_MAX_ENTRY && j->output_bytes <= decoded_cache_budget;
    if (software_decode && decoded_cache_budget && j->output_bytes &&
        (j->output_bytes > DECODE_CACHE_MAX_ENTRY || j->output_bytes > decoded_cache_budget))
        atomic_fetch_add_explicit(&decoded_cache_skipped_large, 1, memory_order_relaxed);
    uint64_t source_hash = 0;
    if (j->rec || cacheable) {
        source_hash = hash_full(j->src, j->len);
        if (j->rec) j->rec->h[j->band] = source_hash;
    }
    uint64_t detail_t0 = (detail || cacheable) ? plat_now_ns() : 0;
    uint64_t cache_key = cacheable ? decoded_cache_key(j, source_hash) : 0;
    if (cacheable && decoded_cache_get(j, cache_key)) {
        decoded_cache_report();
        return;
    }
    uint64_t row = (uint64_t)j->wb * j->bpb, n = (uint64_t)j->wb * j->hb * j->d;
    // Tightly packed linear input is already in the decoder's expected layout: read it in place instead of
    // allocating a temporary buffer and copying every compressed block. Padded linear and block-linear
    // inputs still get a contiguous scratch buffer before conversion / decode.
    bool direct_source = j->conv != CV_NONE && j->stride && j->stride == row;
    bool own_lin = j->conv != CV_NONE && !direct_source;
    uint8_t *lin = j->conv == CV_NONE ? j->dst
                 : direct_source ? (uint8_t *)j->src
                                 : malloc(row * j->hb * j->d + 1);
    if (!lin) {
        diag_log_detail("[tex] CPU decode skipped: temporary allocation failed (%ux%u, %llu source bytes)\n",
                        j->w, j->h, (unsigned long long)j->len);
        return;  // (out of memory: the level keeps what it had)
    }
    if (j->stride && lin != j->src)
        for (uint32_t y = 0; y < j->hb; y++) memcpy(lin + y * row, j->src + (uint64_t)y * j->stride, row);
    else if (!j->stride)
        tegra_deswizzle(j->src, lin, j->wb, j->hb, j->d, j->bpb, j->bh, j->bd);
    if (j->conv == CV_RGB8) {
        uint8_t *o = j->dst;
        for (uint64_t i = 0; i < n; i++) { o[i * 4] = lin[i * 3]; o[i * 4 + 1] = lin[i * 3 + 1]; o[i * 4 + 2] = lin[i * 3 + 2]; o[i * 4 + 3] = 255; }
    } else if (j->conv == CV_BCN) {
        bcn_decode(j->bcn, lin, j->w, j->h, j->dst, j->tb);
    } else if (j->conv == CV_ASTC) {
        astc_decode_ldr(lin, j->w, j->h, j->abw, j->abh, j->srgb, j->dst);
    }
    if (own_lin) free(lin);
    uint64_t elapsed = (detail || cacheable) ? plat_now_ns() - detail_t0 : 0;
    if (cacheable) decoded_cache_put(j, cache_key, elapsed);
    if (software_decode && decoded_cache_budget) decoded_cache_report();
    if (detail) {
        if (j->conv == CV_BCN) {
            uint64_t source_bytes = (uint64_t)j->wb * j->hb * j->bpb;
            diag_bc_decode_record(false, source_bytes, j->output_bytes, elapsed);
        }
        if (elapsed >= 2000000ull)
            diag_log_detail("[tex] CPU %s decode %ux%u: %.2f ms, %llu source bytes, %llu output bytes\n",
                            j->conv == CV_BCN ? "BCn" : "ASTC", j->w, j->h, elapsed / 1e6,
                            (unsigned long long)j->len, (unsigned long long)j->output_bytes);
    }
}

// ---- the upload workers
// A texture's first upload used to be done whole on the render thread, inside the command list, before its draw was
// recorded: the hash, then every level deswizzled into staging memory. A new monster or area brings 20 to 30 MB of them
// in one frame (measured 7 to 19 ms of it; 45 ms with a new staging chunk). Now the render thread records the copies
// and queues the bands here, and the workers fill the staging memory while it goes on with the command list. The
// submission waits for them before it goes to the GPU (vk_upload_jobs_finish, where the render thread runs whatever no
// worker has taken yet). The copies still run on the GPU ahead of their submission's draws, with the same data, so
// nothing is drawn early or half uploaded. The same data: a write the CPU makes later in the same list (ClearBuffer,
// CopyBufferToBuffer, UpdateUniformBuffer) over memory a queued band has yet to read waits for the bands first
// (vk_upload_jobs_guard), so the draw before it sees the old contents. A texture under UP_ASYNC is done on the spot, as
// before: queuing it costs more than it saves. So is one decoded on the CPU (a BCn fallback, ASTC): bcn.c and astc.c
// each spread large decodes over a small worker pool. Queueing several large CPU decodes together would multiply
// transient output/staging memory and CPU pressure on a phone.
// MHGU_TEX_ASYNC=0: everything on the spot (for comparisons).
#define UP_WORKERS 3         // (besides the render thread, as bcn.c's)
#define UP_ASYNC (256u << 10)
#define UP_BAND_MIN (64u << 10)  // (a big texture's small levels too: done here, in less time than queuing them takes)
#define UP_RANGES 128
typedef struct { uintptr_t lo, hi; } UpRange;  // (host addresses of guest memory)
static struct {
    pthread_mutex_t mu;
    pthread_cond_t go, idle;
    UpJob *q;
    int n, cap, next, busy, started;  // q[next .. n): not taken yet; busy: being run
    UpRec *recs;                      // (vk_lock) first uploads (and MHGU_PERF_TEXSTREAM's) waiting for their hashes
    UpRange rg[UP_RANGES], all;       // (vk_lock) what the queued bands read: a texture's each, and the span of them all
    int nr;
} U = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER};

static void *up_worker(void *unused) {
    (void)unused;
    {
        static _Atomic int n;
        char name[16];
        snprintf(name, sizeof name, "upload-%d", atomic_fetch_add(&n, 1));
        plat_thread_name(name);
    }
    pthread_mutex_lock(&U.mu);
    for (;;) {
        while (U.next >= U.n) pthread_cond_wait(&U.go, &U.mu);
        UpJob j = U.q[U.next++];
        U.busy++;
        pthread_mutex_unlock(&U.mu);
        uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
        run_job(&j);
        if (HITCH_ON) hitch_add(HC_TEX_JOB, plat_now_ns() - t0, j.len);  // ((debug) MHGU_HITCHLOG: counted here, on O)
        pthread_mutex_lock(&U.mu);
        if (!--U.busy && U.next >= U.n) pthread_cond_broadcast(&U.idle);
    }
    return NULL;
}

static bool up_workers(void) {
    if (U.started) return U.started > 0;
    const char *e = getenv("MHGU_TEX_ASYNC");
#ifdef _WIN32
    long cores = SDL_GetNumLogicalCPUCores();
#else
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
#endif
    int n = e && !atoi(e) ? 0 : cores > UP_WORKERS + 1 ? UP_WORKERS : cores > 1 ? (int)cores - 1 : 0;
    U.started = -1;
    for (int i = 0; i < n; i++) {
        pthread_t th;
        if (pthread_create(&th, NULL, up_worker, NULL)) break;
        pthread_detach(th);
        U.started = i + 1;
    }
    LOG("[vk] texture uploads: %d worker thread%s\n", U.started > 0 ? U.started : 0, U.started == 1 ? "" : "s");
    return U.started > 0;
}

static void up_push(const UpJob *j) {
    pthread_mutex_lock(&U.mu);
    if (U.n == U.cap) {
        int cap = U.cap ? U.cap * 2 : 256;
        UpJob *q = realloc(U.q, (size_t)cap * sizeof *q);
        if (!q) {
            pthread_mutex_unlock(&U.mu);
            diag_log_detail("[tex] upload job queue allocation failed; this band is processed inline\n");
            run_job(j);
            return;
        }
        U.q = q, U.cap = cap;
    }
    U.q[U.n++] = *j;
    pthread_cond_signal(&U.go);
    pthread_mutex_unlock(&U.mu);
}

// (vk_lock) [lo, hi): what a texture's queued bands read, kept until they are done. One touching the last is merged
// into it (a pool's textures side by side); with no room left the last one grows to cover it (more waits, none missed).
static void up_range(uintptr_t lo, uintptr_t hi) {
    if (!U.nr || lo < U.all.lo) U.all.lo = lo;
    if (!U.nr || hi > U.all.hi) U.all.hi = hi;
    UpRange *r = U.nr ? &U.rg[U.nr - 1] : NULL;
    if (r && (U.nr == UP_RANGES || (lo <= r->hi && hi >= r->lo))) {
        if (lo < r->lo) r->lo = lo;
        if (hi > r->hi) r->hi = hi;
        return;
    }
    U.rg[U.nr++] = (UpRange){lo, hi};
}

// (exec.c vk_submit_extra before vkQueueSubmit, and vk_upload_jobs_guard; vk_lock held) Every queued band done: its
// staging memory written for this submission's copies. The bands nobody has taken yet are run here; then the first
// uploads get their hashes.
void vk_upload_jobs_finish(void) {
    U.nr = 0;
    if (!U.n && !U.recs) return;
    pthread_mutex_lock(&U.mu);
    while (U.next < U.n) {
        UpJob j = U.q[U.next++];
        U.busy++;
        pthread_mutex_unlock(&U.mu);
        uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
        run_job(&j);
        if (HITCH_ON) hitch_add(HC_TEX_JOB, plat_now_ns() - t0, j.len);
        pthread_mutex_lock(&U.mu);
        U.busy--;
    }
    if (U.busy) {
        uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
        while (U.busy) pthread_cond_wait(&U.idle, &U.mu);
        if (HITCH_ON) hitch_add(HC_TEX_WAIT, plat_now_ns() - t0, 0);  // ((debug) MHGU_HITCHLOG: the workers' last bands)
    }
    U.n = U.next = 0;
    pthread_mutex_unlock(&U.mu);
    for (UpRec *r = U.recs, *nx; r; r = nx) {
        nx = r->next;
        if (r->b) rec_finish(r);
        free(r);
    }
    U.recs = NULL;
}

// (exec.c exec_list; vk_lock held) The CPU is about to write guest memory [addr, addr + size) in the middle of a command
// list: ClearBuffer, CopyBufferToBuffer, UpdateUniformBuffer, a counter's report, done at once, in order with the list.
// A draw earlier in the list must see what was there before, as on the GPU: if a queued band has yet to read any of it,
// every band is done first. A write that meets none (the usual case) costs a comparison or a few.
void vk_upload_jobs_guard(uint64_t addr, uint64_t size, const char *what) {
    if (!U.nr || !size) return;
    uintptr_t lo = (uintptr_t)G2H((uint32_t)addr), hi = lo + size;
    if (hi <= U.all.lo || lo >= U.all.hi) return;
    int i = 0;
    while (i < U.nr && (hi <= U.rg[i].lo || lo >= U.rg[i].hi)) i++;
    if (i == U.nr) return;
    static int nlog;
    if (nlog++ < 8)
        diag_log_detail("[tex] %s writes %llx (%llu bytes) in a command list, over a texture queued for upload earlier in it: the "
            "queued bands done first\n", what, (unsigned long long)addr, (unsigned long long)size);
    uint64_t t0 = HITCH_ON ? plat_now_ns() : 0;
    vk_upload_jobs_finish();
    if (HITCH_ON) hitch_add_label(HC_TEX_GUARD, plat_now_ns() - t0, 0, what, -1);  // ((debug) MHGU_HITCHLOG)
}

// (vk_lock) b is going away before its first upload's bands are done: they go on (they only write staging memory and
// their record), their hash goes nowhere
static void up_forget(TexBackend *b) {
    for (UpRec *r = U.recs; r; r = r->next)
        if (r->b == b) r->b = NULL;
}

// The guest bytes t's upload reads. A linear texture's are its rows at its stride: tegra_total_size is the block-linear
// size, rows rounded up to whole GOB blocks, which for a linear texture of another height reaches past its storage
// (nvnTextureBuilderGetStorageSize: stride x height) into whatever the game keeps after it.
static uint64_t upload_extent(const NvnTexture *t) {
    const FormatInfo *fi = t->layout.fmt;
    if (!(t->flags & 0x10) || !t->stride || t->layout.levels > 1 || t->layout.layers > 1 || t->layout.depth > 1)
        return tegra_total_size(&t->layout);
    uint64_t hb = (t->layout.height + fi->bh - 1) / fi->bh, row = (uint64_t)(t->layout.width + fi->bw - 1) / fi->bw * fi->bpb;
    return (hb ? hb - 1 : 0) * t->stride + row;
}

static const char *bcn_kind_name(int kind) {
    switch (kind) {
    case BCN_BC1: return "BC1";
    case BCN_BC2: return "BC2";
    case BCN_BC3: return "BC3";
    case BCN_BC4U: return "BC4";
    case BCN_BC4S: return "BC4_SNORM";
    case BCN_BC5U: return "BC5";
    case BCN_BC5S: return "BC5_SNORM";
    case BCN_BC7: return "BC7";
    case BCN_BC6HS: return "BC6H_SFLOAT";
    case BCN_BC6HU: return "BC6H_UFLOAT";
    default: return "BCn";
    }
}

// t's upload, band by band, always in the same order. P_COUNT: how many bands. P_HASH: its hash, here. P_UPLOAD:
// staging memory, the copies recorded, and the bands run here or queued (async), hashed as well when rec.
enum { P_COUNT, P_HASH, P_UPLOAD };
static uint64_t plan(NvnTexture *t, TexBackend *b, const uint8_t *mem, int mode, UpRec *rec, bool async) {
    const FormatInfo *fi = t->layout.fmt;
    VkFmt mf = fmt_of(t->format);
    bool fmt_ok = b->format == mf.vf || b->astc_bw || b->bcn;  // (else: an unsupported format, nothing sensible to copy)
    bool linear = (t->flags & 0x10) != 0;
    uint32_t stride = linear ? (uint32_t)t->stride : 0;
    uint32_t layers = t->layout.layers ? t->layout.layers : 1;
    if (layers > b->layers && b->depth == 1) layers = b->layers;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    uint32_t levels = t->layout.levels < b->levels ? t->layout.levels : b->levels;
    VkCommandBuffer cb = mode == P_UPLOAD && fmt_ok ? vk_upload_cmd() : VK_NULL_HANDLE;
    uint64_t acc = 0x27D4EB2F165667C5ull;
    uint32_t nb = 0;
    uintptr_t qlo = 0, qhi = 0;  // (what the queued bands read, for vk_upload_jobs_guard)
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t lv = b->mip_skip; lv < levels; lv++) {
            LevelLayout l = tegra_level(&t->layout, lv);
            const uint8_t *src = mem + layer * layer_size + l.offset;
            UpJob j = {.wb = l.wb, .hb = l.hb, .d = l.d, .bpb = fi->bpb, .bh = l.block_height_log2, .bd = l.block_depth_log2,
                       .stride = stride, .w = l.w, .h = l.h};
            uint32_t gr = 8u << l.block_height_log2, gd = 1u << l.block_depth_log2;
            uint64_t brow = (uint64_t)((l.wb * fi->bpb + 63) / 64) * (512ull << (l.block_height_log2 + l.block_depth_log2));
            uint64_t level_bytes = brow * ((l.hb + gr - 1) / gr) * ((l.d + gd - 1) / gd);
            uint32_t step = l.hb;  // rows a band takes
            VkSpan s = {0};
            uint64_t out_row = 0;
            VkBufferImageCopy rg = {0};
            bool gpu_bcn = false;
            const char *gpu_fallback_reason = b->bcn ? (!cb ? "no upload command buffer" : NULL) : NULL;
            if (b->bcn || b->astc_bw) {  // blocks -> rows of blocks -> texels (bcn.c / bcn_gpu.c / astc.c)
                j.conv = b->bcn ? CV_BCN : CV_ASTC;
                j.bpb = b->bcn ? bcn_block_bytes(b->bcn) : 16, j.d = 1;
                j.bcn = b->bcn, j.tb = b->bcn_tb, j.abw = b->astc_bw, j.abh = b->astc_bh, j.srgb = b->astc_srgb;
                if (cb) {
                    if (b->bcn && l.d == 1 && g_config.bcn_gpu_decode) {
                        uint32_t row_length = 0;
                        VkSpan decoded = {0};
                        gpu_bcn = vk_bcn_gpu_decode(cb, b->bcn, src, l.w, l.h, l.wb, l.hb, b->bcn_tb,
                                                    linear, stride, l.block_height_log2, l.block_depth_log2,
                                                    &decoded, &row_length, &gpu_fallback_reason);
                        if (gpu_bcn) {
                            s = decoded;
                            out_row = (uint64_t)row_length * b->bcn_tb;
                            rg = (VkBufferImageCopy){
                                .bufferOffset = s.off, .bufferRowLength = row_length, .bufferImageHeight = l.h,
                                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv - b->mip_skip, layer, 1},
                                .imageExtent = {l.w < level_w(b, lv) ? l.w : level_w(b, lv),
                                                l.h < level_h(b, lv) ? l.h : level_h(b, lv), 1}
                            };
                        }
                    } else if (b->bcn) {
                        gpu_fallback_reason = g_config.bcn_gpu_decode ? "3D texture mip level has depth > 1" :
                                              "GPU BC decoder disabled; CPU fallback selected";
                    }
                    if (!gpu_bcn) {
                        s = vk_transient((uint64_t)l.w * l.h * (b->bcn ? b->bcn_tb : 4), 64);
                        rg = (VkBufferImageCopy){.bufferOffset = s.off, .bufferRowLength = l.w, .bufferImageHeight = l.h,
                                                 .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, b->bcn ? lv - b->mip_skip : lv, layer, 1},
                                                 .imageExtent = {l.w < level_w(b, lv) ? l.w : level_w(b, lv),
                                                                 l.h < level_h(b, lv) ? l.h : level_h(b, lv), 1}};
                    }
                    if (b->bcn && diag_detailed_log_enabled()) {
                        static _Atomic uint32_t fallback_lines;
                        uint32_t n = atomic_fetch_add_explicit(&fallback_lines, 1, memory_order_relaxed);
                        if (n < 256)
                            diag_log_detail("[tex] BC CPU fallback selected: %s %ux%u, layer %u, mip %u, %llu compressed bytes; reason: %s\n",
                                            bcn_kind_name(b->bcn), l.w, l.h, layer, lv,
                                            (unsigned long long)((uint64_t)l.wb * l.hb * bcn_block_bytes(b->bcn)),
                                            gpu_fallback_reason ? gpu_fallback_reason : "compute path not used");
                        else if (n == 256)
                            diag_log_detail("[tex] further per-level BC CPU fallback lines suppressed\n");
                    }
                }
            } else {
                bool expand = mf.expand_rgb && fi->bpb == 3;  // RGB8 -> RGBA8
                j.conv = expand ? CV_RGB8 : CV_NONE;
                out_row = (uint64_t)l.wb * (expand ? 4 : fi->bpb);
                if (linear) step = stride ? (BAND / stride ? BAND / stride : 1) : l.hb;
                else if (l.d == 1) step = (uint32_t)(BAND / brow ? BAND / brow : 1) * gr;
                if (cb && b->aspect != (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) {  // (packed D/S: no CPU layout)
                    s = vk_transient(out_row * l.hb * l.d, 64);
                    uint32_t w = l.w < level_w(b, lv) ? l.w : level_w(b, lv), hh = l.h < level_h(b, lv) ? l.h : level_h(b, lv);
                    rg = (VkBufferImageCopy){
                        .bufferOffset = s.off, .bufferRowLength = l.wb * fi->bw, .bufferImageHeight = l.hb * fi->bh,
                        .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect, lv,
                                             b->depth > 1 ? 0 : layer, 1},
                        .imageExtent = {w, b->base_type == VK_IMAGE_VIEW_TYPE_1D || b->base_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? 1 : hh,
                                        b->depth > 1 ? l.d : 1}};
                }
            }
            for (uint32_t y0 = 0; y0 < l.hb; y0 += step, nb++) {
                if (mode == P_COUNT) continue;
                uint32_t rows = l.hb - y0 < step ? l.hb - y0 : step;
                j.hb = rows;
                if (b->bcn || b->astc_bw) {
                    uint64_t texel_y = (uint64_t)y0 * fi->bh;
                    uint64_t texel_rows = (uint64_t)rows * fi->bh;
                    if (texel_y >= l.h) texel_rows = 0;
                    else if (texel_rows > l.h - texel_y) texel_rows = l.h - texel_y;
                    j.output_bytes = (uint64_t)l.w * texel_rows * (b->bcn ? b->bcn_tb : 4);
                }
                if (linear) j.src = src + (uint64_t)y0 * stride, j.len = (uint64_t)(rows - 1) * stride + (uint64_t)l.wb * j.bpb;
                else j.src = src + (uint64_t)(y0 / gr) * brow, j.len = step == l.hb ? level_bytes : (rows + gr - 1) / gr * brow;
                if (mode == P_HASH) { acc = band_mix(acc, hash_full(j.src, j.len)); continue; }
                j.rec = rec, j.band = nb;
                if (gpu_bcn) {
                    if (j.rec) j.rec->h[j.band] = hash_full(j.src, j.len);
                } else {
                    j.dst = s.ptr ? (uint8_t *)s.ptr + y0 * out_row : NULL;
                    if (!j.rec && !j.dst) continue;
                    if (async && j.len >= UP_BAND_MIN) {
                        up_push(&j);
                        uintptr_t a = (uintptr_t)j.src;
                        if (!qhi || a < qlo) qlo = a;
                        if (a + j.len > qhi) qhi = a + j.len;
                    } else run_job(&j);
                }
            }
            if (s.ptr) {
                vkCmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
                vk_lost_upload(true, (uint64_t)rg.imageExtent.width * rg.imageExtent.height * (b->bcn ? b->bcn_tb : 4),
                               rg.imageExtent.width, rg.imageExtent.height, b->format);
            }
        }
    }
    if (qhi) up_range(qlo, qhi);
    return mode == P_COUNT ? nb : mode == P_HASH ? band_mix(acc, nb) : 0;
}

static uint64_t full_hash_budget, full_hash_budget_frame;
static uint64_t hl_hashed, hl_copied;  // ((debug) MHGU_HITCHLOG) what upload_texture just did: bytes hashed, uploaded

// The safety net: a texture's whole hash now and then, a write reported or not (one the tracking missed would leave it
// stale for good). By default every 120 frames, 4 MB of them a frame at most: every 4 s at 30 FPS, but every second at
// 120, four times the hashing on the translating thread.
//   MHGU_PERF_TEXNET=1     by time instead: tex_net_ns after its last whole hash (Android 30 s; a desktop 4 s),
//                          staggered by up to 2 s, and TEX_NET_RATE bytes a second (up to 4 MB in one frame, as
//                          before). MHGU_TEX_NET_CHECK below is what tells whether the tracking misses writes
//   MHGU_PERF_TEXSAMPLE=1  the sampling hash (fnv_sample: 4096 reads spread over the texture) only where it is
//                          compared: at a texture's first upload, and the check of one never changed that takes it.
//                          A dynamic texture's is never compared again, and a whole hash that found no change found
//                          the same samples, so nothing else needs it
//   MHGU_PERF_TEXSTREAM=1  a texture whose contents changed at each of its last TEX_STREAM_RUN checks (data the game
//                          writes on the CPU: in a hunt four 1 MB RGBA32F 1024x64 ones, one a frame, the PC's
//                          MHGU_TEX_NET_CHECK named) is copied at once when a write is reported, each band hashed as it
//                          is copied, as a first upload is: one read of it, not a hash and then a copy. The same
//                          contents copied (the same hash) end the streak; a texture written but unchanged is then
//                          copied once more than before, never left stale
//   MHGU_TEX_NET_CHECK=1   (a test) every texture hashed whole 2 s after its last whole hash, whatever its size, and one
//                          that changed with no write reported since its last check logged: a write the tracking
//                          missed, or one it reported that the sampling hash didn't see (the samples the same), with
//                          counts
#define TEX_NET_RATE (32ull << 20)
#define TEX_NET_CAP (4ull << 20)
#define TEX_CHECK_NS 2000000000ull
#define TEX_STREAM_RUN 4
static int tex_net = -1, tex_sample_once, tex_check, tex_stream;  // (read once, at the first upload)
static uint64_t tex_net_ns, tex_t;  // (tex_t: the frame's time, with either of tex_net and tex_check)
// (MHGU_VK_STATS, exec.c) bytes hashed whole by checks, those of them no write reported (the safety net's), those where
// nothing tracks writes, those found changed (uploaded again), those copied at once (MHGU_PERF_TEXSTREAM), the samplings
uint64_t stat_tex_hashed, stat_tex_net, stat_tex_untracked, stat_tex_changed, stat_tex_streamed, stat_tex_samples;

static void tex_net_init(void) {
    const char *e = getenv("MHGU_PERF_TEXNET");
    tex_net = e ? atoi(e) == 1 : 1;  // (the three: unset, on)
    e = getenv("MHGU_PERF_TEXSAMPLE");
    tex_sample_once = e ? atoi(e) == 1 : 1;
    e = getenv("MHGU_TEX_NET_CHECK");
    tex_check = e && atoi(e) == 1;
    e = getenv("MHGU_PERF_TEXSTREAM");
    tex_stream = e ? atoi(e) == 1 : 1;
#ifdef __ANDROID__
    tex_net_ns = 30000000000ull;
#else
    tex_net_ns = 4000000000ull;
#endif
    if (tex_net) diag_log_detail("[tex] safety net: a texture hashed whole %llu s after the last time, %llu MB a second (MHGU_PERF_TEXNET)\n",
                     (unsigned long long)(tex_net_ns / 1000000000ull), (unsigned long long)(TEX_NET_RATE >> 20));
    if (tex_sample_once) diag_log_detail("[tex] the sampling hash only where it is compared (MHGU_PERF_TEXSAMPLE)\n");
    if (tex_stream) diag_log_detail("[tex] a texture changed at each of its last %d checks copied at once, hashed as it is copied "
                        "(MHGU_PERF_TEXSTREAM)\n", TEX_STREAM_RUN);
    if (tex_check)
        diag_log_detail("[tex] check: every texture hashed whole every %llu s, and changes no write explains logged (MHGU_TEX_NET_CHECK)\n",
            (unsigned long long)(TEX_CHECK_NS / 1000000000ull));
}

// (MHGU_TEX_NET_CHECK) a whole hash of t with no write reported since its last check, changed or not. Changed: asked
// once more (a write just after the check is the next check's), then whether a check since its last whole hash had a
// write reported (the sampling hash then said the same: its miss) or not (the tracking's)
static void tex_check_note(NvnTexture *t, TexBackend *b, uint64_t total, bool changed, uint32_t hash_gen) {
    static uint64_t compared, nchanged, missed, sampled, raced, said_t;
    compared++;
    if (changed) {
        nchanged++;
        uint32_t now;
        const char *who = NULL;
        if (vk_pages_changed(t->addr, total, b->wgen, &now) != 0) raced++;  // (b->wgen stays: the next check has them)
        else if (pages_written(t->addr, total, hash_gen))
            sampled++, who = "the sampling hash (a write reported, the samples the same)";
        else missed++, who = "the write tracking";
        if (who && missed + sampled <= 20)
            diag_log_detail("[tex] check: fmt %#x %ux%u, %llu KB at %llx (%s), changed with no write reported since its last check: "
                "missed by %s\n", t->format, t->width, t->height, (unsigned long long)(total >> 10), (unsigned long long)t->addr,
                b->dynamic ? "dynamic" : "static", who);
    }
    if (compared % 5000 == 0 || tex_t - said_t >= 60000000000ull) {
        said_t = tex_t;
        diag_log_detail("[tex] check: %llu whole hashes with no write reported, %llu changed: %llu missed by the write tracking, %llu by the "
            "sampling hash, %llu written just then\n", (unsigned long long)compared, (unsigned long long)nchanged,
            (unsigned long long)missed, (unsigned long long)sampled, (unsigned long long)raced);
    }
}

// (MHGU_TEX_NET_CHECK) a whole hash of t after a write was reported (or where nothing tracks writes) that found it
// unchanged (its pages written, by the game or by whatever shares them, with its bytes the same): every minute the
// bytes so hashed, and the textures that took most
static void tex_check_same(NvnTexture *t, TexBackend *b, uint64_t total, uint32_t since, bool untracked) {
    static struct { TexBackend *b; uint64_t addr, bytes, n, pages, written; uint32_t fmt, w, h; bool dyn, untracked; } top[64];
    static uint64_t all_bytes, all_n, said_t;
    int i = 0, lo = 0;
    while (i < 64 && top[i].b && top[i].b != b) {
        if (top[i].bytes < top[lo].bytes) lo = i;
        i++;
    }
    if (i == 64) i = lo, top[i].b = NULL;  // (full: the smallest goes)
    if (!top[i].b) memset(&top[i], 0, sizeof top[i]), top[i].b = b;
    top[i].addr = t->addr, top[i].fmt = t->format, top[i].w = t->width, top[i].h = t->height;
    top[i].dyn = b->dynamic, top[i].untracked = untracked;
    top[i].bytes += total, top[i].n++;
    top[i].pages += (t->addr + total + PT_PAGE - 1) / PT_PAGE - t->addr / PT_PAGE;
    top[i].written += pages_written(t->addr, total, since);
    all_bytes += total, all_n++;
    if (tex_t - said_t < 60000000000ull) return;
    said_t = tex_t;
    diag_log_detail("[tex] check: %llu whole hashes after a write reported (or untracked) found the texture the same (%.1f MB) in the last "
        "minute; most:\n", (unsigned long long)all_n, all_bytes / 1048576.0);
    for (int k = 0; k < 6; k++) {
        int m = -1;
        for (int j = 0; j < 64; j++)
            if (top[j].b && top[j].n && (m < 0 || top[j].bytes > top[m].bytes)) m = j;
        if (m < 0) break;
        diag_log_detail("[tex]   fmt %#x %ux%u at %llx (%s%s): %llu x %llu KB, %.1f of its %.1f pages written each time\n",
            top[m].fmt, top[m].w, top[m].h, (unsigned long long)top[m].addr, top[m].dyn ? "dynamic" : "static",
            top[m].untracked ? ", no tracking there" : "", (unsigned long long)top[m].n,
            (unsigned long long)(top[m].bytes / top[m].n >> 10), (double)top[m].written / top[m].n,
            (double)top[m].pages / top[m].n);
        top[m].n = 0;
    }
    memset(top, 0, sizeof top);
    all_bytes = all_n = 0;
}

// (MHGU_TEX_NET_CHECK, MHGU_PERF_TEXSTREAM) a texture found changed at 8 checks in a row: a line once (the first 8)
static void say_streak(NvnTexture *t, TexBackend *b, uint64_t total) {
    static int nsaid;
    if (nsaid++ >= 8) return;
    diag_log_detail("[tex] changed at each of its last 8 checks: fmt %#x %ux%u, %u levels, %llu KB at %llx (%s), uploaded again %u "
        "frames in a row\n", t->format, t->width, t->height, t->levels, (unsigned long long)(total >> 10),
        (unsigned long long)t->addr, t->flags & 0x10 ? "linear" : "block-linear", b->up_run);
}

// A texture whose contents change at every check, frame after frame, is uploaded whole each time: a line once (for the
// first few such), saying what it is and who writes it.
static void say_every_frame(NvnTexture *t, TexBackend *b, uint64_t total, uint32_t since) {
    static int nsaid;
    if (b->up_said || nsaid >= 8) return;
    b->up_said = true, nsaid++;
    uint64_t tegra = tegra_total_size(&t->layout);
    diag_log_detail("[tex] changed and uploaded on each of %u frames in a row: fmt %#x %ux%ux%u, %u levels, %u layers, target %u, flags "
        "%#x (%s, stride %llu), %llu bytes checked (block-linear size %llu), %u of its %llu pages written since the last "
        "check, nvnTextureWriteTexels %u times so far, storage %llx, label '%s'\n",
        b->up_run, t->format, t->width, t->height, t->depth, t->levels, t->layout.layers, t->target, t->flags,
        t->flags & 0x10 ? "linear" : "block-linear", (unsigned long long)t->stride, (unsigned long long)total,
        (unsigned long long)tegra, pages_written(t->addr, total, since),
        (unsigned long long)((t->addr + total + PT_PAGE - 1) / PT_PAGE - t->addr / PT_PAGE),
        t->texel_writes, (unsigned long long)t->addr, t->label);
}

static void upload_texture(NvnTexture *t, TexBackend *b) {
    if (!t->addr || t->target == 10) return;
    uint64_t frame = vk_frame_counter();
    if (b->uploaded && b->checked_frame == frame + 1) return;
    if (b->uploaded && !b->dynamic && ((frame + ((uintptr_t)b >> 6)) & 7)) return;  // static ones: every 8th frame
    const FormatInfo *fi = t->layout.fmt;
    if (!fi || !fi->bpb) return;
    uint64_t total = upload_extent(t);
    b->checked_frame = frame + 1;
    if (t->flags & 0x10) b->dynamic = true;
    if (tex_net < 0) tex_net_init();
    if (full_hash_budget_frame != frame + 1) {
        full_hash_budget_frame = frame + 1;
        if (!tex_net && !tex_check) full_hash_budget = 4 << 20;
        else {  // (MHGU_PERF_TEXNET: TEX_NET_RATE bytes a second, up to TEX_NET_CAP)
            uint64_t tn = plat_now_ns(), dt = tex_t && tn - tex_t < 1000000000ull ? tn - tex_t : 1000000000ull;
            full_hash_budget += (uint64_t)((double)dt * (double)TEX_NET_RATE / 1e9);
            if (full_hash_budget > TEX_NET_CAP) full_hash_budget = TEX_NET_CAP;
            tex_t = tn;
        }
    }
    const uint8_t *mem = (const uint8_t *)G2H((uint32_t)t->addr);
    static int ww_verify = -1;
    static uint64_t ww_t0, ww_checked, ww_missed;
    if (ww_verify < 0) {
        const char *verify = getenv("MHGU_WW_VERIFY");
        ww_verify = verify && !strcmp(verify, "1");
        if (ww_verify)
            diag_log_detail("[ww] verification enabled: full hash of each static texture on its 2 s check cadence (test mode; can be expensive)\n");
    }
    if (ww_verify) {
        uint64_t now_ns = plat_now_ns();
        if (!ww_t0) ww_t0 = now_ns;
        if (now_ns - ww_t0 >= 2000000000ull) {
            diag_log_detail("[ww] 2s: %llu no-write textures verified, %llu missed writes (cumulative), %llu write faults (%s)\n",
                (unsigned long long)ww_checked, (unsigned long long)ww_missed,
                (unsigned long long)plat_write_watch_faults(), plat_write_watch_mode());
            ww_t0 = now_ns, ww_checked = 0;
        }
    }
    uint64_t net_due = tex_net_ns + (((uintptr_t)b >> 6) & 255) * 8000000ull;  // (MHGU_PERF_TEXNET: staggered)
    bool periodic = tex_check ? tex_t - b->full_t >= TEX_CHECK_NS
                  : tex_net   ? tex_t - b->full_t >= net_due && full_hash_budget >= total
                              : frame - b->full_frame >= 120 && full_hash_budget >= total;  // (safety net: a full hash now and then)
    // WW_VERIFY is an exhaustive diagnostic: unlike production safety-net
    // hashing, it deliberately bypasses the byte budget to validate every
    // uploaded static texture when its per-texture check interval expires.
    bool verify_due = ww_verify && b->uploaded &&
                      (!b->full_t || tex_t - b->full_t >= TEX_CHECK_NS);
    bool full = b->dynamic || !b->uploaded || verify_due;
    if (!full && periodic) { full = true; full_hash_budget -= full_hash_budget >= total ? total : full_hash_budget; }
    // page write tracking: texture memory the CPU hasn't written since the last check is not hashed at all
    uint32_t now = 0, since = b->wgen;
    int ch = vk_pages_changed(t->addr, total, b->wgen, &now);
    if (ch >= 0) {
        b->wgen = now;
        // No reported dirty page means a static texture can be skipped until its
        // explicit diagnostic verification or normal periodic safety-net hash is due.
        if (!ch && b->uploaded && !periodic && !verify_due) return;
        // In verification mode, validate every reported write with a whole hash;
        // sample hashing alone could hide a change outside its sample points.
        if (ww_verify && ch > 0 && b->uploaded) full = true;
    }
    if (!full) {
        uint64_t sh = fnv_sample(mem, total);
        stat_tex_samples++;
        if (sh == b->sample_hash) return;
        if (tex_sample_once) b->sample_hash = sh;
    }
    uint32_t hash_gen = b->hash_gen;
    b->full_frame = frame;
    b->full_t = tex_t, b->hash_gen = b->wgen;
    if (!tex_sample_once || (!b->uploaded && !b->dynamic)) b->sample_hash = fnv_sample(mem, total), stat_tex_samples++;
    bool fmt_ok = b->format == fmt_of(t->format).vf || b->astc_bw || b->bcn;
    bool async = fmt_ok && !b->bcn && !b->astc_bw && total >= UP_ASYNC && up_workers();
    if (b->uploaded && tex_stream && fmt_ok && ch && b->chg_run >= TEX_STREAM_RUN) {  // (MHGU_PERF_TEXSTREAM) see above
        uint32_t n = (uint32_t)plan(t, b, mem, P_COUNT, NULL, false);
        UpRec *rec = malloc(sizeof *rec + (n ? n : 1) * sizeof *rec->h);
        if (rec) {
            rec->b = b, rec->n = n, rec->next = NULL;
            hl_copied = total;
            stat_tex_streamed += total;
            plan(t, b, mem, P_UPLOAD, rec, async);
            if (async) rec->next = U.recs, U.recs = rec;
            else { rec_finish(rec); free(rec); }
            b->up_run = b->up_last + 1 == frame ? b->up_run + 1 : 1;
            b->up_last = frame;
            if (b->up_run >= 120) say_every_frame(t, b, total, since);
            return;
        }
    }
    if (b->uploaded) {  // a check: hashed here, and if it changed, copied (on the workers when big)
        uint64_t h = plan(t, b, mem, P_HASH, NULL, false);
        hl_hashed = total;
        stat_tex_hashed += total;
        if (!ch) stat_tex_net += total;
        if (ch < 0) stat_tex_untracked += total;
        if (ch == 0 && ww_verify) ww_checked++;
        if (ch == 0 && h != b->data_hash) {
            // A safety-net hash also reports a write-watch miss, even when
            // the explicit verification mode is disabled.
            if (ww_missed++ < 20)
                diag_log_detail("[ww] missed write: texture at %08llx (%llu bytes) changed without a reported page write (%s)\n",
                    (unsigned long long)t->addr, (unsigned long long)total,
                    ww_verify ? "verification hash" : "safety-net hash");
        }
        if (h != b->data_hash) stat_tex_changed += total;
        if (tex_check && !ch) tex_check_note(t, b, total, h != b->data_hash, hash_gen);
        if (tex_check && ch && h == b->data_hash) tex_check_same(t, b, total, since, ch < 0);
        if (h == b->data_hash) { b->up_run = 0, b->chg_run = 0; return; }
        b->dynamic = true;
        b->data_hash = h;
        if (++b->chg_run == 8 && (tex_check || tex_stream)) say_streak(t, b, total);
        if (!fmt_ok) return;
        hl_copied = total;
        plan(t, b, mem, P_UPLOAD, NULL, async);
        b->up_run = b->up_last + 1 == frame ? b->up_run + 1 : 1;
        b->up_last = frame;
        if (b->up_run >= 120) say_every_frame(t, b, total, since);
        return;
    }
    // the first upload: each band hashed as it is copied, the hash the texture's once they are all done
    b->uploaded = true;
    if (fmt_ok) hl_copied = total;
    else hl_hashed = total;
    if (total != tegra_total_size(&t->layout)) {
        static int nlog;
        if (nlog++ < 8)
            diag_log_detail("[tex] linear texture fmt %#x %ux%u, stride %llu: checked over its %llu bytes of rows (before: %llu, its "
                "block-linear size)\n", t->format, t->width, t->height, (unsigned long long)t->stride, (unsigned long long)total,
                (unsigned long long)tegra_total_size(&t->layout));
    }
    uint32_t n = (uint32_t)plan(t, b, mem, P_COUNT, NULL, false);
    UpRec *rec = malloc(sizeof *rec + (n ? n : 1) * sizeof *rec->h);
    if (!rec) { b->data_hash = plan(t, b, mem, P_HASH, NULL, false); if (fmt_ok) plan(t, b, mem, P_UPLOAD, NULL, false); return; }
    rec->b = b, rec->n = n, rec->next = NULL;
    plan(t, b, mem, P_UPLOAD, rec, async);
    if (async) {
        rec->next = U.recs, U.recs = rec;
    } else {
        rec_finish(rec);
        free(rec);
    }
}

// ((debug) MHGU_HITCHLOG) the hitch line's word for the texture just uploaded: format, size, levels, linear
static const char *hl_label(const NvnTexture *t) {
    static char s[40];
    snprintf(s, sizeof s, "fmt %#x %ux%u%s%s", t->format, t->width, t->height, t->levels > 1 ? " mips" : "",
             t->flags & 0x10 ? " linear" : "");
    return s;
}

TexBackend *vk_tex(NvnTexture *t, bool for_render) {
    TexBackend *b = tex_backend(t);
    if (b->pending_rgba) upload_pending(b);
    if (for_render) b->gpu_owned = true;
    else if (!b->gpu_owned) {
        extern uint64_t stat_upload_ns;
        extern bool vk_perf_textime;  // (exec.c, MHGU_PERF_TEXTIME: upload_texture's first returns, untimed)
        if (vk_perf_textime) {
            uint64_t frame = vk_frame_counter();
            if (!t->addr || t->target == 10 || (b->uploaded && b->checked_frame == frame + 1) ||
                (b->uploaded && !b->dynamic && ((frame + ((uintptr_t)b >> 6)) & 7)))
                return b;
        }
        uint64_t t0 = plat_now_ns();
        upload_texture(t, b);
        stat_upload_ns += plat_now_ns() - t0;
        if (HITCH_ON && (hl_hashed || hl_copied)) {  // ((debug) MHGU_HITCHLOG: an upload, or a whole hash; the KB of one)
            if (hl_copied) hitch_add_label(HC_TEX_UPLOAD, plat_now_ns() - t0, hl_copied, hl_label(t), (int)(hl_copied >> 10));
            else hitch_add(HC_TEX_HASH, plat_now_ns() - t0, hl_hashed);
            hl_hashed = hl_copied = 0;
        }
    }
    return b;
}

// (exec.c begin_pass, outside a render pass, before t is rendered to) An RGBA8 2D target re-made wide or back to
// RGBA8 (SmoothGradients turned off, or it turns out to be FSR's input), its contents blitted over.
void vk_rt_widen(NvnTexture *t, bool on) {
    if (t->format != 0x25 || t->target != 1) return;
    TexBackend *b = tex_backend(t);
    if (b->stand_in || b->wide == on || b->format != (b->wide ? VK_FORMAT_R16G16B16A16_UNORM : VK_FORMAT_R8G8B8A8_UNORM)) return;
    if (b->pending_rgba) upload_pending(b);
    vk_ms_resolve(b);
    if (b->ms) { destroy_image(b->ms); free(b->ms); b->ms = NULL; }
    b->ms_valid = b->ms_dirty = false;
    views_forget(b);
    TexBackend old = *b;
    b->wide = on;
    create_image(t, b);
    b->wide = b->format == VK_FORMAT_R16G16B16A16_UNORM;  // (creation failed: RGBA8 after all)
    VkCommandBuffer cb = vk_cmd();
    vk_full_barrier(cb);
    VkImageBlit r[16];
    uint32_t n = b->levels < 16 ? b->levels : 16;
    for (uint32_t lv = 0; lv < n; lv++) {
        int32_t w = (int32_t)level_w(b, lv), h = (int32_t)level_h(b, lv);
        r[lv] = (VkImageBlit){.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers}, .srcOffsets = {{0, 0, 0}, {w, h, 1}},
                              .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, 0, b->layers}, .dstOffsets = {{0, 0, 0}, {w, h, 1}}};
    }
    vkCmdBlitImage(cb, old.image, VK_IMAGE_LAYOUT_GENERAL, b->image, VK_IMAGE_LAYOUT_GENERAL, n, r, VK_FILTER_NEAREST);
    vk_full_barrier(cb);
    defer((Dead){.img = old.image, .mem = old.mem, .bcn = old.bcn != BCN_NONE,
                 .render_target = old.render_target, .width = old.width, .height = old.height,
                 .samples = old.samples, .format = old.format});
    static int nlog;
    if (nlog++ < 40) LOG("[vk] render target %ux%u (%u levels) %s\n", b->width, b->height, b->levels, b->wide ? "wide" : "RGBA8");
}

void renderer_mark_gpu_owned(NvnTexture *t) { tex_backend(t)->gpu_owned = true; }
void renderer_mark_dynamic(NvnTexture *t) { tex_backend(t)->dynamic = true; }
void backend_pool_written(uint64_t addr, uint64_t size) { (void)addr; (void)size; }

// Host-produced texel data (decoded video, any thread): applied on the render thread at the texture's next use.
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    TexBackend *b = t->backend;
    if (!b) return;
    void *copy = malloc((size_t)stride * h);
    memcpy(copy, rgba, (size_t)stride * h);
    pthread_mutex_lock(&pending_lock);
    free(b->pending_rgba);
    b->pending_rgba = copy;
    b->pending_w = w; b->pending_h = h; b->pending_stride = stride;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
}

// ================================================================== views
#define VIEW_TAB 16384
typedef struct { TexBackend *b; uint64_t k1, k2; VkImageView view; } ViewEnt;
static ViewEnt view_tab[VIEW_TAB];

// Views may still be referenced by submitted or pending work: destroyed once that has completed.
void vk_views_forget(TexBackend *b) { views_forget(b); }
static void views_forget(TexBackend *b) {
    for (int i = 0; i < VIEW_TAB; i++)
        if (view_tab[i].b == b) { vk_defer_view(view_tab[i].view); view_tab[i].b = NULL; view_tab[i].view = VK_NULL_HANDLE; }
}

VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect) {
    uint64_t k1 = (uint64_t)type | (uint64_t)fmt << 8 | (uint64_t)lv0 << 40 | (uint64_t)nlv << 48 | (uint64_t)aspect << 56;
    uint64_t k2 = (uint64_t)ly0 | (uint64_t)nly << 16 | (uint64_t)sw.r << 32 | (uint64_t)sw.g << 40 | (uint64_t)sw.b << 48 | (uint64_t)sw.a << 56;
    uint64_t h = ((uint64_t)(uintptr_t)b * 0x9E3779B97F4A7C15ull) ^ (k1 * 0xC2B2AE3D27D4EB4Full) ^ (k2 * 0x165667B19E3779F9ull);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VIEW_TAB - 1);
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VIEW_TAB - 1)) {
        ViewEnt *e = &view_tab[slot];
        if (e->b == b && e->k1 == k1 && e->k2 == k2) return e->view;
        if (!e->b) break;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = b->image, .viewType = type,
                                .format = fmt, .components = sw, .subresourceRange = {aspect, lv0, nlv, ly0, nly}};
    VkImageView v;
    VkResult result = vkCreateImageView(g_vk.dev, &vi, NULL, &v);
    if (result != VK_SUCCESS) {
        static int nfail;
        if (nfail++ < 20)
            LOG("[vk] view failed: VkResult %d type %d fmt %d (image fmt %d) levels %u+%u layers %u+%u\n",
                result, type, fmt, b->format, lv0, nlv, ly0, nly);
        return VK_NULL_HANDLE;
    }
    ViewEnt *e = &view_tab[slot];
    if (e->b) vk_defer_view(e->view);  // evict (16 probes taken)
    *e = (ViewEnt){b, k1, k2, v};
    return v;
}

static VkImageViewType view_type_for(int textype) {
    switch (textype) {
    case TEXTYPE_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case TEXTYPE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case TEXTYPE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TEXTYPE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TEXTYPE_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TEXTYPE_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static const VkComponentMapping IDENTITY = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};

// render: attachment view (one level, one layer). Otherwise a sampled view of type want_textype (TEXTYPE_*),
// with the NVN component swizzle, converting between compatible types.
typedef struct {
    int stage, slot;
    uint64_t handle;
    uint32_t pool_index, guest_thread;
    const void *pool, *entry, *pool_texture;
} TexViewDiagContext;

extern bool nvn_texslot_diag_enabled(void);
extern uint64_t nvn_texslot_uptime_ns(void);

static inline __attribute__((always_inline)) VkImageView vk_view_context(
    NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype,
    const TexViewDiagContext *diag) {
    TexBackend *b = vk_tex(t, render);
    if (b->stand_in) return render ? VK_NULL_HANDLE : vk_dummy_view(want_textype);  // (no image of its own: stand_in)
    if (!has_view) v = NULL;
    VkFormat fmt = b->format;
    if (v && (v->setmask & 4) && !(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) {
        VkFormat vf = fmt_of(v->format).vf;
        if (vk_format(t->format) == b->format) fmt = vf;  // (fallback images keep their own format)
        else if (b->wide && vf != VK_FORMAT_R8G8B8A8_UNORM) {
            static int nlog;
            if (nlog++ < 10) LOG("[vk] wide render target %ux%u read as nvn fmt %#x: as RGBA16 instead\n", b->width, b->height, v->format);
        }
        if (fmt != b->format && fmtlist_on() >= 0) {  // (MHGU_PERF_FMTLIST set: each pair once)
            static uint32_t seen[64];
            static int nseen;
            uint32_t key = (uint32_t)b->format << 16 | (uint32_t)fmt;
            int i = 0;
            while (i < nseen && seen[i] != key) i++;
            if (i == nseen && nseen < 64)
                seen[nseen++] = key, LOG("[perf] formats: a %ux%u image of format %d read as format %d (nvn %#x as %#x)%s\n",
                                         b->width, b->height, b->format, fmt, t->format, v->format, render ? ", rendered into" : "");
        }
    }
    uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0;
    uint32_t nlv = v && (v->setmask & 1) && v->num_levels ? v->num_levels : b->levels - (lv0 < b->levels ? lv0 : 0);
    uint32_t ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
    uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : b->layers - (ly0 < b->layers ? ly0 : 0);
    if (lv0 >= b->levels) lv0 = b->levels - 1;
    if (lv0 + nlv > b->levels) nlv = b->levels - lv0;
    if (ly0 >= b->layers) ly0 = b->layers - 1;
    if (ly0 + nly > b->layers) nly = b->layers - ly0;
    if (b->mip_skip) {  // (the image starts at the game's level mip_skip)
        uint32_t end = lv0 + nlv > (uint32_t)b->mip_skip + 1 ? lv0 + nlv : (uint32_t)b->mip_skip + 1;
        lv0 = lv0 > b->mip_skip ? lv0 - b->mip_skip : 0;
        nlv = end - b->mip_skip - lv0;
    }
    if (render) {
        if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) return VK_NULL_HANDLE;  // (3D render targets: not supported)
        return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, ly0, 1, IDENTITY, b->aspect);
    }
    VkImageAspectFlags aspect = b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect;
    VkComponentMapping sw = IDENTITY;
    if (!(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && b->samples == 1) {
        const uint8_t *s = v && (v->setmask & 8) ? v->swizzle : t->swizzle;
        uint8_t c[4];
        for (int i = 0; i < 4; i++) c[i] = s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
        if (c[0] || c[1] || c[2] || c[3]) {  // never set: identity
            if (fmt_of(t->format).alpha_one)
                for (int i = 0; i < 4; i++) if (c[i] == 5) c[i] = 1;
            // NVN swizzle 0 zero, 1 one, 2..5 r,g,b,a == VkComponentSwizzle - 1
            sw = (VkComponentMapping){(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1), (VkComponentSwizzle)(c[2] + 1),
                                      (VkComponentSwizzle)(c[3] + 1)};
        } else if (fmt_of(t->format).alpha_one) {
            sw.a = VK_COMPONENT_SWIZZLE_ONE;
        }
    }
    VkImageViewType want = view_type_for(want_textype);
    VkImageViewType have = b->base_type;
    if (b->samples > 1) return vk_dummy_view(want_textype);  // multisampled images can't be sampled as 2D
    if (want == have) {
        if (have == VK_IMAGE_VIEW_TYPE_CUBE) nly = 6;
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, nly, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_2D && (have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_2D_ARRAY && (have == VK_IMAGE_VIEW_TYPE_2D || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, have == VK_IMAGE_VIEW_TYPE_CUBE ? nly : 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_CUBE && have == VK_IMAGE_VIEW_TYPE_2D_ARRAY && b->layers >= 6 && b->width == b->height)
        return vk_image_view(b, want, fmt, lv0, nlv, ly0 + 6 <= b->layers ? ly0 : 0, 6, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_1D_ARRAY && have == VK_IMAGE_VIEW_TYPE_1D)
        return vk_image_view(b, want, fmt, lv0, nlv, 0, 1, sw, aspect);
    static _Atomic uint32_t mismatch_count;
    uint32_t mismatch = atomic_fetch_add_explicit(&mismatch_count, 1, memory_order_relaxed) + 1;
    if (nvn_texslot_diag_enabled()) {
        if (mismatch <= 200 || (mismatch & (mismatch - 1)) == 0) {
            NvnTextureSlotDiag slot = {0};
            bool history = diag && diag->entry && nvn_texture_slot_diag_read(diag->entry, &slot);
            uint64_t uptime = nvn_texslot_uptime_ns();
            uint64_t age_ms = history && uptime >= slot.register_uptime_ns
                ? (uptime - slot.register_uptime_ns) / 1000000ull : 0;
            diag_log_detail("[tex] type mismatch #%u want=%d have=%d stage=%d shader_slot=%d handle=%016llx "
                "guest_pool=%08x host_pool=%p descriptor_slot=%u entry=%p entry_texture=%p history_texture=%p view_texture=%p "
                "guest_thread=%x texture=%ux%ux%u target=%u fmt=%#x layers=%u base_type=%d gpu_owned=%u dynamic=%u "
                "history=%u entry_matches_history=%u texture_id=%llu live=%d live_known=%u finalize_event=%llu "
                "finalize_uptime_ms=%llu finalize_thread=%x register_event=%llu register_age_ms=%llu register_thread=%x "
                "previous_id=%llu previous=%ux%ux%u target=%u fmt=%#x previous_live_at_replace=%u "
                "previous_live_now=%d previous_live_known=%u previous_finalize_event=%llu "
                "alloc_event=%llu alloc_thread=%x alloc_bit=%d->%d alloc_word=%u alloc_bit_index=%u "
                "free_begin=%llu thread=%x free_begin_bit=%d->%d "
                "free_return=%llu thread=%x free_return_bit=%d->%d "
                "reclaim=%llu thread=%x reclaim_bit=%d->%d uptime_ms=%llu "
                "note=overwrite_or_previous_live_is_context_not_collision_proof\n",
                mismatch, want, have, diag ? diag->stage : -1, diag ? diag->slot : -1,
                (unsigned long long)(diag ? diag->handle : 0),
                history ? slot.guest_pool : 0, diag ? diag->pool : NULL,
                history ? slot.pool_index : (diag ? diag->pool_index : 0),
                diag ? diag->entry : NULL, (void *)(history ? slot.entry_texture : 0),
                (void *)(history ? slot.history_texture : 0),
                diag ? diag->pool_texture : NULL, diag ? diag->guest_thread : 0,
                t->width, t->height, t->depth, t->target, t->format, b->layers, (int)b->base_type,
                b->gpu_owned, b->dynamic, history, history ? slot.entry_matches_history : 0,
                (unsigned long long)(history ? slot.texture_id : 0),
                history ? slot.current_live : 0, history ? slot.current_live_known : 0,
                (unsigned long long)(history ? slot.current_finalize_sequence : 0),
                (unsigned long long)(history ? slot.current_finalize_uptime_ns / 1000000ull : 0),
                history ? slot.current_finalize_thread : 0,
                (unsigned long long)(history ? slot.register_sequence : 0),
                (unsigned long long)age_ms, history ? slot.register_thread : 0,
                (unsigned long long)(history ? slot.previous_id : 0),
                history ? slot.previous_width : 0, history ? slot.previous_height : 0,
                history ? slot.previous_depth : 0, history ? slot.previous_target : 0,
                history ? slot.previous_format : 0,
                history ? slot.previous_live_at_replace : 0,
                history ? slot.previous_live : 0, history ? slot.previous_live_known : 0,
                (unsigned long long)(history ? slot.previous_finalize_sequence : 0),
                (unsigned long long)(history ? slot.alloc_sequence : 0), history ? slot.alloc_thread : 0,
                history ? slot.alloc_bit_before : -1, history ? slot.alloc_bit_after : -1,
                history ? slot.bitmap_word : 0, history ? slot.bitmap_bit : 0,
                (unsigned long long)(history ? slot.free_begin_sequence : 0),
                history ? slot.free_begin_thread : 0,
                history ? slot.free_begin_bit_before : -1, history ? slot.free_begin_bit_after : -1,
                (unsigned long long)(history ? slot.free_end_sequence : 0),
                history ? slot.free_end_thread : 0,
                history ? slot.free_end_bit_before : -1, history ? slot.free_end_bit_after : -1,
                (unsigned long long)(history ? slot.reclaim_sequence : 0),
                history ? slot.reclaim_thread : 0,
                history ? slot.reclaim_bit_before : -1, history ? slot.reclaim_bit_after : -1,
                (unsigned long long)(uptime / 1000000ull));
        }
    } else {
        static int nlog;
        if (nlog++ < 30) diag_log_detail("[tex] type mismatch: want %d have %d (%ux%ux%u target %u fmt %#x layers %u)\n",
                             want, have, t->width, t->height, t->depth, t->target, t->format, b->layers);
    }
    return vk_dummy_view(want_textype);
}

VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype) {
    return vk_view_context(t, v, has_view, render, want_textype, NULL);
}

VkImageView vk_view_sampled(NvnTexture *t, const NvnTextureView *v, bool has_view, int want_textype,
                            int stage, int slot, uint64_t handle, uint32_t pool_index, const void *pool,
                            const void *pool_texture, uint32_t guest_thread, const void *entry) {
    TexViewDiagContext diag = {stage, slot, handle, pool_index, guest_thread, pool, entry, pool_texture};
    return vk_view_context(t, v, has_view, false, want_textype, &diag);
}

// 1x1 black textures for unbound slots, per type
VkImageView vk_dummy_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype < 0 || textype >= 10) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    TexBackend *b = &dummies[textype];
    VkImageViewType vt = view_type_for(textype);
    bool cube = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                                       : vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = cube ? 6 : 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VK_CHECK(vk_create_image(&ci, &b->image, &b->mem));
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6 : 1};
    vkCmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->levels = 1;
    b->layers = cube ? 6 : 1;
    views[textype] = vk_image_view(b, vt, b->format, 0, 1, 0, cube ? 6 : 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    return views[textype];
}

// [Performance] Shadows Off: a skipped shadow atlas is sampled as depth 1.0, so no shadow is cast and the old atlas
// memory is never read. One image/view is retained per format and 2D view kind for the renderer's lifetime.
VkImageView vk_far_depth_view(VkFormat fmt, VkImageAspectFlags aspect, int textype) {
    static struct { VkFormat format; int type; TexBackend backend; VkImageView view; } far[8];
    static int nfar;
    VkImageViewType vt = view_type_for(textype);
    if (vt != VK_IMAGE_VIEW_TYPE_2D && vt != VK_IMAGE_VIEW_TYPE_2D_ARRAY) return VK_NULL_HANDLE;
    for (int i = 0; i < nfar; i++)
        if (far[i].format == fmt && far[i].type == (int)vt) return far[i].view;
    if (nfar >= (int)(sizeof far / sizeof far[0])) return VK_NULL_HANDLE;

    VkImageAspectFlags all = aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (!(all & VK_IMAGE_ASPECT_DEPTH_BIT)) return VK_NULL_HANDLE;
    const VkImageUsageFlags want = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageUsageFlags usage = vk_usage_supported(fmt, want);
    if ((usage & want) != want) return VK_NULL_HANDLE;

    TexBackend *b = &far[nfar].backend;
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
    if (vk_create_image(&ci, &b->image, &b->mem) != VK_SUCCESS) return VK_NULL_HANDLE;

    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, all);
    VkClearDepthStencilValue clear = {1.0f, 0};
    VkImageSubresourceRange range = {all, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    vk_full_barrier(cb);

    b->format = fmt;
    b->width = b->height = b->depth = b->layers = b->levels = b->samples = 1;
    b->aspect = all;
    b->base_type = VK_IMAGE_VIEW_TYPE_2D;
    b->gpu_owned = b->uploaded = true;
    far[nfar].format = fmt;
    far[nfar].type = (int)vt;
    far[nfar].view = vk_image_view(b, vt, fmt, 0, 1, 0, 1, IDENTITY, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (far[nfar].view)
        LOG("[vk] shadows off: shadow atlas sampled from a 1x1 far-depth view (format %d)\n", fmt);
    return far[nfar++].view;
}

// ================================================================== samplers
static VkCompareOp compare_op(uint32_t f) {
    switch (f) {
    case 1: return VK_COMPARE_OP_NEVER;
    case 2: return VK_COMPARE_OP_LESS;
    case 3: return VK_COMPARE_OP_EQUAL;
    case 4: return VK_COMPARE_OP_LESS_OR_EQUAL;
    case 5: return VK_COMPARE_OP_GREATER;
    case 6: return VK_COMPARE_OP_NOT_EQUAL;
    case 7: return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default: return VK_COMPARE_OP_ALWAYS;
    }
}

// The sampler the game asked for (vk_sampler, and the pixelated ones from it); cb: where a custom border colour goes
static void sampler_info(const NvnSamplerDesc *d, VkSamplerCreateInfo *out, VkSamplerCustomBorderColorCreateInfoEXT *cb) {
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = d->mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    uint32_t mf = d->min_filter;
    si.minFilter = (mf == 1 || mf == 3 || mf == 5) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mf == 4 || mf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode modes[3];
    bool border = false;
    for (int i = 0; i < 3; i++) {
        switch (d->wrap[i]) {
        case 0: case 7: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
        case 1: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
        case 2: case 3:
            modes[i] = g_vk.mirror_clamp ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            break;
        case 4: case 5: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; border = true; break;
        case 6: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; break;
        default: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }
    si.addressModeU = modes[0]; si.addressModeV = modes[1]; si.addressModeW = modes[2];
    si.minLod = d->lod_min;
    si.maxLod = d->lod_max > 1000 ? VK_LOD_CLAMP_NONE : d->lod_max;
    if (mf <= 1) si.maxLod = si.minLod + 0.25f;  // not mipmapped: stay on the base level
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    si.mipLodBias = d->lod_bias;
    if (mf > 1) si.mipLodBias += g_fsr_lod_bias;  // (FSR: textures as sharp as at the output size; config.c)
    const char *force = getenv("MHGU_TEX_LOD");  // (debug) mipmapped samplers: only this level (shows mip contents)
    if (force && mf > 1) { si.minLod = si.maxLod = (float)atof(force); si.mipLodBias = 0; }
    // (Low-end mode: no anisotropic filtering, and one texture fetch for each: a Mali's trilinear takes two. A desktop's
    // keeps both, without which the mip levels' steps show on every floor; Toaster leaves out the anisotropic only)
#ifdef __ANDROID__
    bool no_aniso = g_config.low_end != 0, nearest_mips = g_config.low_end != 0;
#else
    bool no_aniso = g_config.low_end >= LOW_END_TOASTER, nearest_mips = false;
#endif
    if (d->max_aniso > 1 && !no_aniso) { si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = fminf(d->max_aniso, 16); }
    if (nearest_mips && mf > 1) si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    if (d->compare_mode) { si.compareEnable = VK_TRUE; si.compareOp = compare_op(d->compare_func); }
    *cb = (VkSamplerCustomBorderColorCreateInfoEXT){.sType = VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT};
    if (border) {  // the standard colours; others need VK_EXT_custom_border_color (else the nearest standard one)
        const float *c = d->border;
        if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0) si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        else if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if (g_vk.custom_border) {
            memcpy(cb->customBorderColor.float32, c, 16);
            si.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            si.pNext = cb;
        } else {
            float l = (c[0] + c[1] + c[2]) / 3;
            si.borderColor = c[3] < 0.5f ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                           : l < 0.5f ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
            static float told[8][4];  // (each colour once: what a GPU without the extension draws otherwise, #171)
            static int ntold;
            bool known = false;
            for (int i = 0; i < ntold; i++) known |= !memcmp(told[i], c, 16);
            if (!known && ntold < 8) {
                memcpy(told[ntold++], c, 16);
                LOG("[vk] border colour %g,%g,%g,%g: no custom border colours here, %s instead\n", c[0], c[1], c[2], c[3],
                    c[3] < 0.5f ? "transparent black" : l < 0.5f ? "opaque black" : "opaque white");
            }
        }
    }
    *out = si;
}

VkSampler vk_sampler(NvnSamplerDesc *d) {
    if (d->backend) return (VkSampler)d->backend;
    VkSamplerCreateInfo si;
    VkSamplerCustomBorderColorCreateInfoEXT cb;
    sampler_info(d, &si, &cb);
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    if (getenv("MHGU_SAMPLER_LOG"))
        LOG("[sampler] min %u mag %u wrap %u,%u,%u lod %g..%g bias %g aniso %g compare %u\n", d->min_filter, d->mag_filter,
            d->wrap[0], d->wrap[1], d->wrap[2], d->lod_min, d->lod_max, d->lod_bias, d->max_aniso, d->compare_mode);
    d->backend = (void *)s;
    return s;
}

// Pixelated textures (1.0.1.1: [Graphics] PS1Filter, [Performance] LowEnd Brick; exec.c texture_info picks it for the 3D
// world's draws only): the sampler d as the consoles of the late 90s drew textures, each texel a big sharp square: its
// nearest texel when magnified, minified and between mip levels, no anisotropic filtering, and never from a mip level
// larger than `level` of the image (texture_info: the game's level PS1_TEX_LEVEL, less what a phone's memory already
// left out, mip_skip), so even the ground right in front of the camera is in big blocks, as in the owner's reference
// (the suggestion's screenshot, our MHGU with a fixed small mip level). Everything else (wrapping, the LOD range above
// it and its bias, the border, the comparison) stays the game's.
static VkSampler ps1_make(const NvnSamplerDesc *d, int level) {
    VkSamplerCreateInfo si;
    VkSamplerCustomBorderColorCreateInfoEXT cb;
    sampler_info(d, &si, &cb);
    if (si.pNext) return VK_NULL_HANDLE;  // (a custom border colour: a GPU allows only so many of those samplers)
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.anisotropyEnable = VK_FALSE;
    si.maxAnisotropy = 1;
    if (si.minLod < (float)level) si.minLod = (float)level;
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    VkSampler s;
    if (vkCreateSampler(g_vk.dev, &si, NULL, &s) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (getenv("MHGU_SAMPLER_LOG"))
        LOG("[ps1] sampler: level %d, min %u mag %u lod %g..%g bias %g\n", level, d->min_filter, d->mag_filter,
            (double)si.minLod, (double)si.maxLod, (double)si.mipLodBias);
    return s;
}
// Made once for each sampler state and level (tab), shared by the game's samplers with that state; found again by the
// game's sampler (its VkSampler) and the level in a hash table (find), as each draw binds its textures. The render
// thread only, as vk_sampler: no lock. Never more than PS1_SAMPLERS: past them the game's own sampler (smooth).
#define PS1_SAMPLERS 1024  // (each sampler state the game uses, times the levels seen: some hundreds at the most)
#define PS1_FIND 4096      // (the game's samplers and levels seen, at most half of it: a power of two)
VkSampler vk_sampler_ps1(NvnSamplerDesc *d, int level) {
    static struct { NvnSamplerDesc key; int level; VkSampler s; } tab[PS1_SAMPLERS];
    static struct { VkSampler base, s; int level; } find[PS1_FIND];
    static int n, nfind;
    static bool full_said;
    level = level < 0 ? 0 : level > 15 ? 15 : level;
    VkSampler base = vk_sampler(d);
    uint64_t h = ((uint64_t)(uintptr_t)base ^ (uint64_t)level * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full;
    uint32_t at = (uint32_t)(h >> 40) & (PS1_FIND - 1);
    while (find[at].base) {
        if (find[at].base == base && find[at].level == level) return find[at].s;
        at = (at + 1) & (PS1_FIND - 1);
    }
    VkSampler s = VK_NULL_HANDLE;
    NvnSamplerDesc key = *d;
    key.backend = NULL;
    for (int i = 0; i < n && !s; i++)  // (another of the game's samplers with the same state: its pixelated one)
        if (tab[i].level == level && !memcmp(&tab[i].key, &key, offsetof(NvnSamplerDesc, backend))) s = tab[i].s;
    if (!s && n == PS1_SAMPLERS) {
        if (!full_said) full_said = true, LOG("[ps1] %d pixelated samplers made, no more: the others stay smooth\n", n);
        return base;
    }
    if (!s) {
        s = ps1_make(d, level);
        if (!s) s = base;  // (one that can't be: the game's own, found so again)
        tab[n].key = key, tab[n].level = level, tab[n++].s = s;
    }
    if (nfind < PS1_FIND / 2) find[at].base = base, find[at].level = level, find[at].s = s, nfind++;
    return s;
}

VkSampler vk_default_sampler(bool linear) {
    static VkSampler s[2];
    if (!s[linear]) {
        VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                  .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f};
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s[linear]));
    }
    return s[linear];
}
