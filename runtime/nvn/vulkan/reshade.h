#pragma once

#include "vk.h"

/* ReShade FX executor. Poll compiles the selected effect and allocates its
 * offscreen resources; execute records its techniques before the swapchain pass.
 * Returns input unchanged whenever the effect cannot be executed safely. */
void vk_reshade_poll(TexBackend *input);
TexBackend *vk_reshade_execute(VkCommandBuffer cb, TexBackend *input);
bool vk_reshade_output_active(void);
bool vk_reshade_has_techniques(void);
bool vk_reshade_last_execute_ok(void);
void vk_reshade_pre_hud_mark_applied(void);
void vk_reshade_pre_hud_mark_skipped(void);
bool vk_reshade_pre_hud_consume(void);
/* True when an enabled ReShade effect samples the current scene depth. */
bool vk_reshade_needs_depth(void);
