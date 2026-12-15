// BC1-BC5 compute decoding for GPUs without native BC texture sampling.
// The source remains in the game's compressed block layout until it is copied/deswizzled
// into a transient storage buffer. The compute shader writes texels into another transient
// buffer, which textures.c copies into the final Vulkan image.
#include "bcn_gpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcn.h"
#include "../tegra.h"
#include "../../diag.h"
#include "../../platform.h"

static VkDescriptorSetLayout bc_set_layout;
static VkPipelineLayout bc_pipeline_layout;
static VkPipeline bc_pipeline;
static int bc_pipeline_state;  // 0: not tried, 1: ready, -1: unavailable
static const char *bc_pipeline_reason;

static const char *bc_kind_name(int kind) {
    switch (kind) {
    case BCN_BC1: return "BC1";
    case BCN_BC2: return "BC2";
    case BCN_BC3: return "BC3";
    case BCN_BC4U: return "BC4";
    case BCN_BC4S: return "BC4_SNORM";
    case BCN_BC5U: return "BC5";
    case BCN_BC5S: return "BC5_SNORM";
    default: return "BCn";
    }
}

#define BC_GPU_QUERY_SLOTS 256
typedef struct {
    uint64_t seq;
    uint32_t kind, width, height;
    bool used;
} BcGpuQuerySlot;
static VkQueryPool bc_query_pool;
static BcGpuQuerySlot bc_query_slots[BC_GPU_QUERY_SLOTS];
static uint32_t bc_query_cursor;
static int bc_query_state;  // 0: not tried, 1: ready, -1: unavailable
static bool bc_query_ring_warned;

static bool bc_gpu_query_init(void) {
    if (bc_query_state) return bc_query_state > 0;
    if (!diag_detailed_log_enabled()) return false;
    bc_query_state = -1;
    if (!g_vk.props.limits.timestampComputeAndGraphics || !g_vk.timestamp_valid_bits ||
        !(g_vk.props.limits.timestampPeriod > 0.0f)) {
        diag_log_detail("[vk] BC GPU timestamps unavailable: queue timestamps unsupported (valid bits %u, compute+graphics %u)\n",
                        g_vk.timestamp_valid_bits, g_vk.props.limits.timestampComputeAndGraphics);
        return false;
    }
    VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = BC_GPU_QUERY_SLOTS * 2};
    VkResult r = vkCreateQueryPool(g_vk.dev, &qi, NULL, &bc_query_pool);
    if (r != VK_SUCCESS) {
        diag_log_detail("[vk] BC GPU timestamps unavailable: query-pool creation failed (%d)\n", r);
        return false;
    }
    bc_query_state = 1;
    diag_log_detail("[vk] BC GPU timestamps enabled: %u valid bits, %.4f ns/tick, non-blocking readback\n",
                    g_vk.timestamp_valid_bits, g_vk.props.limits.timestampPeriod);
    return true;
}

void vk_bcn_gpu_poll(void) {
    if (!bc_query_pool) return;
    uint64_t done = vk_completed_seq();
    for (uint32_t i = 0; i < BC_GPU_QUERY_SLOTS; i++) {
        BcGpuQuerySlot *q = &bc_query_slots[i];
        if (!q->used || q->seq > done) continue;
        uint64_t t[2] = {0, 0};
        VkResult r = vkGetQueryPoolResults(g_vk.dev, bc_query_pool, i * 2, 2, sizeof t, t, sizeof(uint64_t),
                                           VK_QUERY_RESULT_64_BIT);
        if (r == VK_NOT_READY) continue;
        q->used = false;
        if (r != VK_SUCCESS) {
            diag_log_detail("[tex] BC GPU timestamp read failed: VkResult %d for %s %ux%u (submission %llu)\n",
                            r, bc_kind_name(q->kind), q->width, q->height, (unsigned long long)q->seq);
            continue;
        }
        uint32_t bits = g_vk.timestamp_valid_bits;
        uint64_t ticks = t[1] - t[0];
        if (bits < 64) ticks &= (1ull << bits) - 1ull;
        double ns = (double)ticks * (double)g_vk.props.limits.timestampPeriod;
        if (!(ns >= 0.0) || ns > (double)UINT64_MAX) continue;
        uint64_t elapsed = (uint64_t)(ns + 0.5);
        diag_bc_gpu_time_record(elapsed);
        if (diag_detailed_log_enabled()) {
            static uint32_t detail_lines;
            if (detail_lines < 64)
                diag_log_detail("[tex] BC GPU compute: %s %ux%u %.3f ms (submission %llu)\n",
                                bc_kind_name(q->kind), q->width, q->height, elapsed / 1e6, (unsigned long long)q->seq);
            else if (detail_lines == 64)
                diag_log_detail("[tex] further per-level BC GPU timestamp lines suppressed; interval totals continue\n");
            detail_lines++;
        }
    }
}

static int bc_gpu_query_reserve(int kind, uint32_t width, uint32_t height) {
    if (!diag_detailed_log_enabled() || !bc_gpu_query_init()) return -1;
    for (uint32_t n = 0; n < BC_GPU_QUERY_SLOTS; n++) {
        uint32_t i = (bc_query_cursor + n) % BC_GPU_QUERY_SLOTS;
        BcGpuQuerySlot *q = &bc_query_slots[i];
        if (q->used) continue;
        q->seq = vk_pending_seq();
        q->kind = (uint32_t)kind;
        q->width = width;
        q->height = height;
        q->used = true;
        bc_query_cursor = (i + 1) % BC_GPU_QUERY_SLOTS;
        return (int)i;
    }
    if (!bc_query_ring_warned) {
        bc_query_ring_warned = true;
        diag_log_detail("[tex] BC GPU timestamp ring full: compute decoding continues, some timings are omitted\n");
    }
    return -1;
}


static const char bc_decode_glsl[] =
    "#version 450\n"
    "layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
    "layout(std430, set = 0, binding = 0) readonly buffer Blocks { uint src[]; };\n"
    "layout(std430, set = 0, binding = 1) writeonly buffer Texels { uint dst[]; };\n"
    "layout(push_constant) uniform Params { uint src_word; uint width; uint height; uint blocks_wide; uint kind; } p;\n"
    "ivec3 rgb565(uint c) {\n"
    "    int r = int(c >> 11) & 31; int g = int(c >> 5) & 63; int b = int(c) & 31;\n"
    "    return ivec3((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));\n"
    "}\n"
    "uint alpha_index(uint lo, uint hi, uint n) {\n"
    "    uint bit = 16u + 3u * n;\n"
    "    if (bit >= 32u) return (hi >> (bit - 32u)) & 7u;\n"
    "    if (bit + 3u <= 32u) return (lo >> bit) & 7u;\n"
    "    return ((lo >> bit) | (hi << (32u - bit))) & 7u;\n"
    "}\n"
    "uint channel(uint lo, uint hi, uint n, bool sgn) {\n"
    "    int e0 = int(lo & 255u); int e1 = int((lo >> 8) & 255u);\n"
    "    if (sgn) { e0 = max(e0 >= 128 ? e0 - 256 : e0, -127); e1 = max(e1 >= 128 ? e1 - 256 : e1, -127); }\n"
    "    int k = int(alpha_index(lo, hi, n)); int v;\n"
    "    if (k == 0) v = e0;\n"
    "    else if (k == 1) v = e1;\n"
    "    else if (e0 > e1) v = ((8 - k) * e0 + (k - 1) * e1) / 7;\n"
    "    else if (k <= 5) v = ((6 - k) * e0 + (k - 1) * e1) / 5;\n"
    "    else if (k == 6) v = sgn ? -127 : 0;\n"
    "    else v = sgn ? 127 : 255;\n"
    "    return uint(v) & 255u;\n"
    "}\n"
    "void single_channels(uvec2 w) {\n"
    "    bool bc5 = p.kind >= 6u; bool sgn = p.kind == 5u || p.kind == 7u;\n"
    "    uint per = bc5 ? 2u : 4u;\n"
    "    if (w.x * per >= p.width || w.y >= p.height) return;\n"
    "    uint x = w.x * per;\n"
    "    uint at = p.src_word + ((w.y >> 2) * p.blocks_wide + (x >> 2)) * (bc5 ? 4u : 2u);\n"
    "    uint row = (w.y & 3u) * 4u; uint out_word = 0u;\n"
    "    for (uint i = 0u; i < per; i++) {\n"
    "        uint n = row + ((x + i) & 3u);\n"
    "        if (bc5) out_word |= (channel(src[at], src[at + 1u], n, sgn) | (channel(src[at + 2u], src[at + 3u], n, sgn) << 8)) << (16u * i);\n"
    "        else out_word |= channel(src[at], src[at + 1u], n, sgn) << (8u * i);\n"
    "    }\n"
    "    dst[(w.y * p.width + x) / (4u / (bc5 ? 2u : 1u))] = out_word;\n"
    "}\n"
    "void main() {\n"
    "    uvec2 t = gl_GlobalInvocationID.xy;\n"
    "    if (p.kind >= 4u) { single_channels(t); return; }\n"
    "    if (t.x >= p.width || t.y >= p.height) return;\n"
    "    bool bc1 = p.kind == 1u;\n"
    "    uint at = p.src_word + ((t.y >> 2) * p.blocks_wide + (t.x >> 2)) * (bc1 ? 2u : 4u);\n"
    "    uint n = (t.y & 3u) * 4u + (t.x & 3u);\n"
    "    uint ends = src[at + (bc1 ? 0u : 2u)], indices = src[at + (bc1 ? 1u : 3u)];\n"
    "    uint c0 = ends & 0xffffu, c1 = ends >> 16;\n"
    "    ivec3 e0 = rgb565(c0), e1 = rgb565(c1);\n"
    "    uint sel = (indices >> (2u * n)) & 3u; ivec3 rgb; int a = 255;\n"
    "    if (sel == 0u) rgb = e0;\n"
    "    else if (sel == 1u) rgb = e1;\n"
    "    else if (c0 > c1 || !bc1) rgb = sel == 2u ? (2 * e0 + e1) / 3 : (e0 + 2 * e1) / 3;\n"
    "    else if (sel == 2u) rgb = (e0 + e1) / 2;\n"
    "    else { rgb = ivec3(0); a = 0; }\n"
    "    if (p.kind == 2u) a = int((src[at + (n >> 3)] >> (4u * (n & 7u))) & 15u) * 17;\n"
    "    else if (p.kind == 3u) {\n"
    "        uint lo = src[at], hi = src[at + 1u]; int a0 = int(lo & 255u), a1 = int((lo >> 8) & 255u);\n"
    "        int k = int(alpha_index(lo, hi, n));\n"
    "        if (k == 0) a = a0; else if (k == 1) a = a1;\n"
    "        else if (a0 > a1) a = ((8 - k) * a0 + (k - 1) * a1) / 7;\n"
    "        else if (k <= 5) a = ((6 - k) * a0 + (k - 1) * a1) / 5;\n"
    "        else a = k == 6 ? 0 : 255;\n"
    "    }\n"
    "    dst[t.y * p.width + t.x] = uint(rgb.r) | (uint(rgb.g) << 8) | (uint(rgb.b) << 16) | (uint(a) << 24);\n"
    "}\n";

static bool bc_gpu_init(void) {
    if (bc_pipeline_state) return bc_pipeline_state > 0;
    bc_pipeline_state = -1;
    bc_pipeline_reason = "compute decoder is unavailable";

    const char *force_cpu = getenv("MHGU_VK_BC_GPU");
    if (force_cpu && atoi(force_cpu) == 0) {
        bc_pipeline_reason = "disabled by MHGU_VK_BC_GPU=0";
        LOG("[vk] BC1-BC5 compute decode disabled (MHGU_VK_BC_GPU=0); CPU fallback selected\n");
        return false;
    }

    VkShaderModule module = vk_compile_glsl(bc_decode_glsl, STAGE_COMPUTE, "bc_decode");
    if (!module) {
        bc_pipeline_reason = "compute shader compilation failed";
        LOG("[vk] BC1-BC5 compute decode unavailable: shader compilation failed; CPU fallback selected\n");
        return false;
    }

    const VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}
    };
    VkDescriptorSetLayoutCreateInfo dli = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings
    };
    VkResult result = vkCreateDescriptorSetLayout(g_vk.dev, &dli, NULL, &bc_set_layout);
    if (result != VK_SUCCESS) {
        vkDestroyShaderModule(g_vk.dev, module, NULL);
        bc_pipeline_reason = "descriptor-set layout creation failed";
        LOG("[vk] BC1-BC5 compute decode unavailable: descriptor layout creation failed (%d); CPU fallback selected\n", result);
        return false;
    }

    VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 5u * sizeof(uint32_t)};
    VkPipelineLayoutCreateInfo pli = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &bc_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push
    };
    result = vkCreatePipelineLayout(g_vk.dev, &pli, NULL, &bc_pipeline_layout);
    if (result != VK_SUCCESS) {
        vkDestroyShaderModule(g_vk.dev, module, NULL);
        vkDestroyDescriptorSetLayout(g_vk.dev, bc_set_layout, NULL);
        bc_set_layout = VK_NULL_HANDLE;
        bc_pipeline_reason = "pipeline layout creation failed";
        LOG("[vk] BC1-BC5 compute decode unavailable: pipeline layout creation failed (%d); CPU fallback selected\n", result);
        return false;
    }

    VkComputePipelineCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main"
        },
        .layout = bc_pipeline_layout
    };
    result = vkCreateComputePipelines(g_vk.dev, g_vk.pcache, 1, &pci, NULL, &bc_pipeline);
    vkDestroyShaderModule(g_vk.dev, module, NULL);
    if (result != VK_SUCCESS) {
        vkDestroyPipelineLayout(g_vk.dev, bc_pipeline_layout, NULL);
        vkDestroyDescriptorSetLayout(g_vk.dev, bc_set_layout, NULL);
        bc_pipeline_layout = VK_NULL_HANDLE;
        bc_set_layout = VK_NULL_HANDLE;
        bc_pipeline_reason = "compute pipeline creation failed";
        LOG("[vk] BC1-BC5 compute decode unavailable: pipeline creation failed (%d); CPU fallback selected\n", result);
        return false;
    }

    bc_pipeline_state = 1;
    bc_pipeline_reason = NULL;
    LOG("[vk] BC1-BC5 compute decoder ready; CPU fallback retained for BC6H/BC7 and failed dispatch setup\n");
    return true;
}

bool vk_bcn_gpu_decode(VkCommandBuffer cb, int kind, const uint8_t *src, uint32_t width, uint32_t height,
                       uint32_t blocks_wide, uint32_t block_rows, uint32_t texel_bytes, bool linear, uint32_t stride,
                       uint32_t block_height_log2, uint32_t block_depth_log2, VkSpan *output, uint32_t *row_length,
                       const char **fallback_reason) {
    if (fallback_reason) *fallback_reason = "invalid or incomplete decode input";
    if (!cb || !src || !output || !row_length || !width || !height || !blocks_wide || !block_rows) return false;
    if (kind < BCN_BC1 || kind > BCN_BC5S) {
        if (fallback_reason) *fallback_reason = "BC6H/BC7 intentionally remain CPU-decoded";
        return false;
    }
    if ((kind <= BCN_BC3 && texel_bytes != 4) ||
        ((kind == BCN_BC4U || kind == BCN_BC4S) && texel_bytes != 1) ||
        ((kind == BCN_BC5U || kind == BCN_BC5S) && texel_bytes != 2)) {
        if (fallback_reason) *fallback_reason = "unsupported decoded texel layout";
        return false;
    }
    if (!bc_gpu_init()) {
        if (fallback_reason) *fallback_reason = bc_pipeline_reason ? bc_pipeline_reason : "compute pipeline unavailable";
        return false;
    }

    const uint32_t per_word = texel_bytes == 1 ? 4u : texel_bytes == 2 ? 2u : 1u;
    const uint64_t row_texels64 = ((uint64_t)width + per_word - 1) / per_word * per_word;
    if (row_texels64 > UINT32_MAX || row_texels64 > UINT64_MAX / texel_bytes) {
        if (fallback_reason) *fallback_reason = "decoded row size overflow";
        return false;
    }
    const uint32_t padded_width = (uint32_t)row_texels64;
    const uint64_t pitch = row_texels64 * texel_bytes;
    const uint64_t source_row = (uint64_t)blocks_wide * bcn_block_bytes(kind);
    if (blocks_wide && source_row / blocks_wide != bcn_block_bytes(kind)) {
        if (fallback_reason) *fallback_reason = "compressed source row size overflow";
        return false;
    }
    if (block_rows && source_row > UINT64_MAX / block_rows) {
        if (fallback_reason) *fallback_reason = "compressed source size overflow";
        return false;
    }
    const uint64_t source_size = source_row * block_rows;
    if (height && pitch > UINT64_MAX / height) {
        if (fallback_reason) *fallback_reason = "decoded output size overflow";
        return false;
    }
    const uint64_t output_size = pitch * height;
    const VkPhysicalDeviceLimits *limits = &g_vk.props.limits;
    if (!pitch || !source_size || !output_size ||
        source_size > limits->maxStorageBufferRange || output_size > limits->maxStorageBufferRange) {
        static int nlog;
        if (nlog++ < 8)
            LOG("[vk] BC GPU decode skipped: staging range exceeds maxStorageBufferRange; CPU fallback selected\n");
        if (fallback_reason) *fallback_reason = "source or output exceeds maxStorageBufferRange";
        return false;
    }

    const uint64_t groups_x64 = (pitch / 4 + 7) / 8;
    const uint64_t groups_y64 = ((uint64_t)height + 7) / 8;
    if (!groups_x64 || !groups_y64 ||
        groups_x64 > limits->maxComputeWorkGroupCount[0] ||
        groups_y64 > limits->maxComputeWorkGroupCount[1]) {
        static int nlog;
        if (nlog++ < 8)
            LOG("[vk] BC GPU decode skipped: compute dispatch exceeds device limits; CPU fallback selected\n");
        if (fallback_reason) *fallback_reason = "compute dispatch exceeds device workgroup limits";
        return false;
    }

    if (diag_detailed_log_enabled()) bc_gpu_query_init();
    const uint64_t t0 = plat_now_ns();
    VkDescriptorSet set = vk_alloc_set(bc_set_layout);
    if (!set) {
        static int nlog;
        if (nlog++ < 8) LOG("[vk] BC GPU decode skipped: descriptor set allocation failed; CPU fallback selected\n");
        if (fallback_reason) *fallback_reason = "descriptor set allocation failed";
        return false;
    }

    VkDeviceSize align = limits->minStorageBufferOffsetAlignment;
    if (align < 16) align = 16;
    VkSpan blocks = vk_transient(source_size, align);
    VkSpan texels = vk_transient(output_size, align);
    if (!blocks.buf || !blocks.ptr || !texels.buf || !texels.ptr) {
        static int nlog;
        if (nlog++ < 8) LOG("[vk] BC GPU decode skipped: transient buffer unavailable; CPU fallback selected\n");
        if (fallback_reason) *fallback_reason = "transient storage buffer unavailable";
        return false;
    }

    if (linear && stride) {
        if (stride == source_row) {
            // Tightly packed rows are one contiguous range; avoid a per-row copy loop.
            memcpy(blocks.ptr, src, (size_t)source_size);
        } else {
            for (uint32_t y = 0; y < block_rows; y++)
                memcpy((uint8_t *)blocks.ptr + (size_t)y * source_row,
                       src + (uint64_t)y * stride, (size_t)source_row);
        }
    } else {
        tegra_deswizzle(src, blocks.ptr, blocks_wide, block_rows, 1, bcn_block_bytes(kind),
                        block_height_log2, block_depth_log2);
    }

    int query_slot = bc_gpu_query_reserve(kind, width, height);

    VkDescriptorBufferInfo infos[2] = {
        {blocks.buf, blocks.off, source_size},
        {texels.buf, texels.off, output_size}
    };
    VkWriteDescriptorSet writes[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &infos[0]
        },
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &infos[1]
        }
    };
    vkUpdateDescriptorSets(g_vk.dev, 2, writes, 0, NULL);

    VkMemoryBarrier host_writes = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
    };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &host_writes, 0, NULL, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, bc_pipeline);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, bc_pipeline_layout, 0, 1, &set, 0, NULL);
    const uint32_t params[5] = {0, padded_width, height, blocks_wide, (uint32_t)kind};
    vkCmdPushConstants(cb, bc_pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof params, params);
    if (query_slot >= 0) {
        vkCmdResetQueryPool(cb, bc_query_pool, (uint32_t)query_slot * 2, 2);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, bc_query_pool, (uint32_t)query_slot * 2);
    }
    vkCmdDispatch(cb, (uint32_t)groups_x64, (uint32_t)groups_y64, 1);
    if (query_slot >= 0)
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, bc_query_pool, (uint32_t)query_slot * 2 + 1);

    VkMemoryBarrier compute_writes = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT
    };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 1, &compute_writes, 0, NULL, 0, NULL);

    *output = texels;
    *row_length = padded_width;
    uint64_t prep_ns = plat_now_ns() - t0;
    diag_bc_decode_record(true, source_size, (uint64_t)width * height * texel_bytes, prep_ns);

    static int nlog;
    if (nlog++ < 16)
        diag_log_detail("[tex] BC GPU queued: %s %ux%u, %llu compressed bytes -> %llu output bytes\n",
            bc_kind_name(kind), width, height, (unsigned long long)source_size, (unsigned long long)output_size);
    if (diag_detailed_log_enabled()) {
        static int detailed_count;
        if (detailed_count++ < 64)
            diag_log_detail("[tex] BC GPU decode recorded: %s %ux%u, %llu -> %llu bytes, CPU prepare/record %.2f ms\n",
                            bc_kind_name(kind), width, height, (unsigned long long)source_size,
                            (unsigned long long)output_size, prep_ns / 1e6);
    }
    return true;
}
