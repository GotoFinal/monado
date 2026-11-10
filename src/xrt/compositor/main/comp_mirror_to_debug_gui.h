// Copyright 2019-2023, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Compositor mirroring code.
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_results.h"
#include "util/u_sink.h"
#include "vk/vk_image_readback_to_xf_pool.h"

#include "main/comp_compositor.h"


#ifdef __cplusplus
extern "C" {
#endif

struct render_blit_pipeline_cache;


/*!
 * Helper struct for mirroring the compositors rendering to the debug ui,
 * which also enables recording. Currently embedded in @ref comp_renderer.
 *
 * @ingroup comp_main
 */
struct comp_mirror_to_debug_gui
{
	/*
	 * Hint: enable/disable is in c->mirroring_to_debug_gui. It is there
	 * because the ccomp_renderer struct is just a forward decl in the
	 * header and then defined properly in the comp_renderer.c file.
	 */

	struct u_frame_times_widget push_frame_times;

	float target_frame_time_ms;
	uint64_t last_push_ts_ns;
	int push_every_frame_out_of_X;

	struct u_sink_debug debug_sink;
	VkExtent2D image_extent;

	struct vk_image_readback_to_xf_pool *pool;

	struct
	{
		VkImage image;
		VkImageView unorm_view;
		VkDeviceMemory mem;
	} bounce;

	struct
	{
		//! Vulkan pipeline cache object passed to vkCreateComputePipelines.
		VkPipelineCache driver_pipeline_cache;

		//! Get-or-create cache for blit.comp specialization variants.
		struct render_blit_pipeline_cache *pipeline_cache;

		//! Descriptor pool for blit.
		VkDescriptorPool descriptor_pool;

		//! Descriptor set layout for compute.
		VkDescriptorSetLayout descriptor_set_layout;

		//! Pipeline layout used for compute distortion.
		VkPipelineLayout pipeline_layout;

		//! Doesn't depend on target so is static.
		VkPipeline pipeline;
	} blit;

	struct vk_cmd_pool cmd_pool;
};

/*!
 * Initialise the struct.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
VkResult
comp_mirror_init(struct comp_mirror_to_debug_gui *m,
                 struct vk_bundle *vk,
                 struct render_shaders *shaders,
                 VkExtent2D extent);

/*!
 * A blit that was submitted to the GPU but not waited for, see @ref
 * comp_mirror_blit_to_frame_async.
 */
struct comp_mirror_pending_blit
{
	VkFence fence;
	VkCommandBuffer cmd;
};

/*!
 * Like @ref comp_mirror_blit_to_frame, but only submits the work to the GPU:
 * the frame's pixels are not valid until @ref comp_mirror_blit_finish has
 * returned for @p out_pending, which may be called from another thread. Only
 * one blit may be pending per instance, and the instance must not be used for
 * anything else until it is finished.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
XRT_CHECK_RESULT xrt_result_t
comp_mirror_blit_to_frame_async(struct comp_mirror_to_debug_gui *m,
                                struct vk_bundle *vk,
                                uint64_t frame_id,
                                uint64_t predicted_display_time_ns,
                                VkImage from_image,
                                VkImageView from_view,
                                VkSampler from_sampler,
                                VkExtent2D from_extent,
                                struct xrt_normalized_rect from_rect,
                                struct xrt_frame **out_frame,
                                struct comp_mirror_pending_blit *out_pending);

/*!
 * Allocate now what the first blit would otherwise allocate (the bounce image
 * and one readback image), for instances whose first use must not stall.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
void
comp_mirror_prewarm(struct comp_mirror_to_debug_gui *m, struct vk_bundle *vk);

/*!
 * Wait for a pending blit and release what it used. Returns false if the GPU
 * work did not complete, the frame's pixels are then not valid.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
bool
comp_mirror_blit_finish(struct comp_mirror_to_debug_gui *m,
                        struct vk_bundle *vk,
                        struct comp_mirror_pending_blit *pending);

/*!
 * Like @ref comp_mirror_init, with the readback images at most @p max_height
 * high instead of the mirror's 1080 (0 = as high as @p extent). For a second
 * instance used for one-off readbacks with @ref comp_mirror_blit_to_frame.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
VkResult
comp_mirror_init_with_height(struct comp_mirror_to_debug_gui *m,
                             struct vk_bundle *vk,
                             struct render_shaders *shaders,
                             VkExtent2D extent,
                             uint32_t max_height);

/*!
 * One time adding of the debug variables.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
void
comp_mirror_add_debug_vars(struct comp_mirror_to_debug_gui *m, struct comp_compositor *c);

/*!
 * Fixup various timing state.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
void
comp_mirror_fixup_ui_state(struct comp_mirror_to_debug_gui *m, struct comp_compositor *c);

/*!
 * Is this struct ready and capable of mirroring the image, can only
 * call @ref comp_mirror_do_blit if this function has returned true.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
bool
comp_mirror_is_ready_and_active(struct comp_mirror_to_debug_gui *m,
                                struct comp_compositor *c,
                                uint64_t predicted_display_time_ns);

/*!
 * Run the GPU readback/blit and return the resulting host-visible frame, with a
 * single reference transferred to the caller via @p out_frame, instead of
 * pushing it to the debug sink. Shared by the debug-GUI mirror (@ref
 * comp_mirror_do_blit) and the screenshot path.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
XRT_CHECK_RESULT xrt_result_t
comp_mirror_blit_to_frame(struct comp_mirror_to_debug_gui *m,
                          struct vk_bundle *vk,
                          uint64_t frame_id,
                          uint64_t predicted_display_time_ns,
                          VkImage from_image,
                          VkImageView from_view,
                          VkSampler from_sampler,
                          VkExtent2D from_extent,
                          struct xrt_normalized_rect from_rect,
                          struct xrt_frame **out_frame);

/*!
 * Do the blit, pushing the result to the debug sink.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
XRT_CHECK_RESULT xrt_result_t
comp_mirror_do_blit(struct comp_mirror_to_debug_gui *m,
                    struct vk_bundle *vk,
                    uint64_t frame_id,
                    uint64_t predicted_display_time_ns,
                    VkImage from_image,
                    VkImageView from_view,
                    VkSampler from_sampler,
                    VkExtent2D from_extent,
                    struct xrt_normalized_rect from_rect);

/*!
 * Finalise the struct, frees and resources.
 *
 * @public @memberof comp_mirror_to_debug_gui
 */
void
comp_mirror_fini(struct comp_mirror_to_debug_gui *m, struct vk_bundle *vk);


#ifdef __cplusplus
}
#endif
