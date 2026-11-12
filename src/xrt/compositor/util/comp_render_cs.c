// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Compositor (compute shader) rendering code.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Christoph Haag <christoph.haag@collabora.com>
 * @author Fernando Velazquez Innella <finnella@magicleap.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @ingroup comp_util
 */

#include "util/comp_layer_accum.h"
#include "xrt/xrt_compositor.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_trace_marker.h"

#include "vk/vk_helpers.h"

#include "render/render_interface.h"

#include "layer_defines.inc.glsl"

#include "util/comp_render.h"
#include "util/comp_render_helpers.h"
#include "util/comp_base.h"

#include <float.h>

/*
 * What the supersample filter starts as. -1 (default): on, the number of
 * samples per target pixel follows the size of the app's image. 0 or 1: off,
 * always the single sample. 2 to 4: on, always that grid.
 */
DEBUG_GET_ONCE_NUM_OPTION(supersample_filter, "XRT_COMPOSITOR_SUPERSAMPLE_FILTER", -1)

//! Set at runtime: -1 not yet (the env decides), 0 off, 1 on. Process wide, there is one compositor.
static xrt_atomic_s32_t supersample_filter_runtime = -1;

/*!
 * The mode right now, with the meaning of XRT_COMPOSITOR_SUPERSAMPLE_FILTER.
 */
static long
get_supersample_filter_mode(void)
{
	const long env = debug_get_num_option_supersample_filter();
	const int32_t runtime = xrt_atomic_s32_load(&supersample_filter_runtime);

	if (runtime == 0) {
		return 0;
	}
	if (runtime == 1) {
		// Switched on: as the env asks for it, if it asks for something.
		return env >= 2 ? env : -1;
	}

	return env;
}

void
comp_render_set_supersample_filter(bool enabled)
{
	xrt_atomic_s32_store(&supersample_filter_runtime, enabled ? 1 : 0);
}

bool
comp_render_get_supersample_filter(void)
{
	const long mode = get_supersample_filter_mode();

	return mode < 0 || mode >= 2;
}

/*
 * One bilinear sample reads 2x2 source texels, so it starts skipping texels
 * once the source has more than two per target pixel, and aliases before
 * that. Above START texels per target pixel (the larger axis) more samples
 * are taken, one per axis for every PER_SAMPLE texels, two at least.
 *
 * The distortion maps the view onto the panel, and squeezes the edge of the
 * view more than the centre: a view made for the panel is 1.4 times its size
 * on a lighthouse headset and stays on the single sample in the centre. That
 * grid is what every pixel of the view gets at least: an app image has
 * aliasing of its own, which one sample in the centre lets through even where
 * the texels would allow it. Where the lens squeezes the view the shader
 * takes more, by the texels each pixel covers, see @ref render_sample_grid;
 * tests/bench_supersample has the measurements. Squashing into the
 * scratch image maps texels to pixels evenly, so anything larger than the
 * scratch image counts, with a little room for an app that rounds its size up.
 */
#define SAMPLE_GRID_START_DISTORTION (1.45)
#define SAMPLE_GRID_TEXELS_PER_SAMPLE_DISTORTION (1.6)
#define SAMPLE_GRID_START_SQUASH (1.02)
#define SAMPLE_GRID_TEXELS_PER_SAMPLE_SQUASH (1.15)

/*!
 * Samples per target pixel and axis for reading a @p src_w x @p src_h source
 * rect into a @p dst_w x @p dst_h target view.
 */
static uint32_t
calc_sample_grid(int32_t src_w, int32_t src_h, uint32_t dst_w, uint32_t dst_h, double start, double texels_per_sample)
{
	const long mode = get_supersample_filter_mode();
	if (mode >= 0) {
		return (uint32_t)CLAMP(mode, 1, RENDER_MAX_SAMPLE_GRID);
	}

	if (src_w <= 0 || src_h <= 0 || dst_w == 0 || dst_h == 0) {
		return 1;
	}

	const double ratio = MAX((double)src_w / (double)dst_w, (double)src_h / (double)dst_h);
	if (ratio <= start) {
		return 1;
	}

	const double grid = ceil(ratio / texels_per_sample);

	return (uint32_t)CLAMP(grid, 2.0, (double)RENDER_MAX_SAMPLE_GRID);
}

/*!
 * The sample grid of one view of the distortion, reading a @p src_w x @p src_h
 * source rect: the grid of @ref calc_sample_grid for every pixel at least,
 * and more where the lens squeezes the view, unless the filter is off or held
 * to one grid.
 */
static void
calc_distortion_sample_grid(
    int32_t src_w, int32_t src_h, uint32_t dst_w, uint32_t dst_h, uint32_t view, struct render_sample_grid *grid)
{
	grid->min[view] = calc_sample_grid(            //
	    src_w,                                     //
	    src_h,                                     //
	    dst_w,                                     //
	    dst_h,                                     //
	    SAMPLE_GRID_START_DISTORTION,              //
	    SAMPLE_GRID_TEXELS_PER_SAMPLE_DISTORTION); //
	grid->max[view] = get_supersample_filter_mode() < 0 ? RENDER_MAX_SAMPLE_GRID : grid->min[view];
	grid->texels_per_sample = (float)SAMPLE_GRID_TEXELS_PER_SAMPLE_DISTORTION;
}

/*!
 * Says in the log when the first view starts or stops being read with more
 * than one sample per pixel, @p last is the caller's memory of what it was.
 */
static void
log_sample_grid_change(const char *what, uint32_t *last, uint32_t grid, int32_t src_w, int32_t src_h, uint32_t dst_w, uint32_t dst_h)
{
	if (*last == grid) {
		return;
	}
	*last = grid;

	// Not behind the global log level, which defaults to warnings only: this is rare and says what the filter does.
	U_LOG_IFL_I(U_LOGGING_INFO,
	            "Supersample filter: %s reads a %dx%d app image into a %ux%u view with %ux%u sample(s) per pixel",
	            what, src_w, src_h, dst_w, dst_h, grid, grid);
}


/*
 *
 * Helpers
 *
 */

static inline const struct comp_swapchain_image *
get_layer_image(const struct comp_layer *layer, uint32_t swapchain_index, uint32_t image_index)
{

	const struct comp_swapchain *sc = (struct comp_swapchain *)(comp_layer_get_swapchain(layer, swapchain_index));
	return &sc->images[image_index];
}

static inline const struct comp_swapchain_image *
get_layer_depth_image(const struct comp_layer *layer, uint32_t swapchain_index, uint32_t image_index)
{

	const struct comp_swapchain *sc =
	    (struct comp_swapchain *)(comp_layer_get_depth_swapchain(layer, swapchain_index));
	return &sc->images[image_index];
}


static inline uint32_t
xrt_layer_to_cs_layer_type(const struct xrt_layer_data *data)
{
	switch (data->type) {
	case XRT_LAYER_QUAD: return LAYER_COMP_TYPE_QUAD;
	case XRT_LAYER_CYLINDER: return LAYER_COMP_TYPE_CYLINDER;
	case XRT_LAYER_EQUIRECT2: return LAYER_COMP_TYPE_EQUIRECT2;
	case XRT_LAYER_PROJECTION:
	case XRT_LAYER_PROJECTION_DEPTH:
		if ((data->flags & XRT_LAYER_SPLIT_QUAD_VIEW_CONTEXT) != 0) {
			return LAYER_COMP_TYPE_CONTEXT;
		} else if ((data->flags & XRT_LAYER_SPLIT_QUAD_VIEW_INSET) != 0) {
			return LAYER_COMP_TYPE_INSET;
		} else {
			return LAYER_COMP_TYPE_PROJECTION;
		}
	default: U_LOG_E("Invalid layer type! %u", data->type); return LAYER_COMP_TYPE_NOOP;
	}
}


/*
 *
 * Compute layer data builders.
 *
 */

/// Data setup for a cylinder layer
static inline void
do_cs_cylinder_layer(const struct comp_layer *layer,
                     const struct xrt_matrix_4x4 *eye_view_mat,
                     const struct xrt_matrix_4x4 *world_view_mat,
                     uint32_t view_index,
                     uint32_t cur_layer,
                     uint32_t cur_image,
                     VkSampler clamp_to_edge,
                     VkSampler clamp_to_border_black,
                     VkSampler src_samplers[RENDER_MAX_IMAGES_SIZE],
                     VkImageView src_image_views[RENDER_MAX_IMAGES_SIZE],
                     struct render_compute_layer_ubo_data *ubo_data,
                     uint32_t *out_cur_image)
{
	const struct xrt_layer_data *layer_data = &layer->data;
	const struct xrt_layer_cylinder_data *c = &layer_data->cylinder;
	const uint32_t array_index = c->sub.array_index;
	const struct comp_swapchain_image *image = get_layer_image(layer, 0, c->sub.image_index);

	// Image to use.
	src_samplers[cur_image] = clamp_to_edge;
	src_image_views[cur_image] = get_image_view(image, layer_data->flags, array_index);

	// Used for Subimage and OpenGL flip.
	set_post_transform_rect(                           //
	    layer_data,                                    // data
	    &c->sub.norm_rect,                             // src_norm_rect
	    false,                                         // invert_flip
	    &ubo_data->layers[cur_layer].post_transforms); // out_norm_rect

	ubo_data->layers[cur_layer].cylinder_data.central_angle = c->central_angle;
	ubo_data->layers[cur_layer].cylinder_data.aspect_ratio = c->aspect_ratio;

	struct xrt_vec3 scale = {1.f, 1.f, 1.f};

	struct xrt_matrix_4x4 model;
	math_matrix_4x4_model(&c->pose, &scale, &model);

	struct xrt_matrix_4x4 model_inv;
	math_matrix_4x4_inverse(&model, &model_inv);

	const struct xrt_matrix_4x4 *v = is_layer_view_space(layer_data) ? eye_view_mat : world_view_mat;

	struct xrt_matrix_4x4 v_inv;
	math_matrix_4x4_inverse(v, &v_inv);

	math_matrix_4x4_multiply(&model_inv, &v_inv, &ubo_data->layers[cur_layer].mv_inverse);

	// Simplifies the shader.
	if (c->radius >= INFINITY) {
		ubo_data->layers[cur_layer].cylinder_data.radius = 0.f;
	} else {
		ubo_data->layers[cur_layer].cylinder_data.radius = c->radius;
	}

	ubo_data->layers[cur_layer].cylinder_data.central_angle = c->central_angle;
	ubo_data->layers[cur_layer].cylinder_data.aspect_ratio = c->aspect_ratio;

	ubo_data->layers[cur_layer].image_info.color_image_index = cur_image;
	cur_image++;

	*out_cur_image = cur_image;
}

/// Data setup for an "equirect2" layer
static inline void
do_cs_equirect2_layer(const struct comp_layer *layer,
                      const struct xrt_matrix_4x4 *eye_view_mat,
                      const struct xrt_matrix_4x4 *world_view_mat,
                      uint32_t view_index,
                      uint32_t cur_layer,
                      uint32_t cur_image,
                      VkSampler clamp_to_edge,
                      VkSampler clamp_to_border_black,
                      VkSampler src_samplers[RENDER_MAX_IMAGES_SIZE],
                      VkImageView src_image_views[RENDER_MAX_IMAGES_SIZE],
                      struct render_compute_layer_ubo_data *ubo_data,
                      uint32_t *out_cur_image)
{
	const struct xrt_layer_data *layer_data = &layer->data;
	const struct xrt_layer_equirect2_data *eq2 = &layer_data->equirect2;
	const uint32_t array_index = eq2->sub.array_index;
	const struct comp_swapchain_image *image = get_layer_image(layer, 0, eq2->sub.image_index);

	// Image to use.
	src_samplers[cur_image] = clamp_to_edge;
	src_image_views[cur_image] = get_image_view(image, layer_data->flags, array_index);

	// Used for Subimage and OpenGL flip.
	set_post_transform_rect(                           //
	    layer_data,                                    // data
	    &eq2->sub.norm_rect,                           // src_norm_rect
	    false,                                         // invert_flip
	    &ubo_data->layers[cur_layer].post_transforms); // out_norm_rect

	struct xrt_vec3 scale = {1.f, 1.f, 1.f};

	struct xrt_matrix_4x4 model;
	math_matrix_4x4_model(&eq2->pose, &scale, &model);

	struct xrt_matrix_4x4 model_inv;
	math_matrix_4x4_inverse(&model, &model_inv);

	const struct xrt_matrix_4x4 *v = is_layer_view_space(layer_data) ? eye_view_mat : world_view_mat;

	struct xrt_matrix_4x4 v_inv;
	math_matrix_4x4_inverse(v, &v_inv);

	math_matrix_4x4_multiply(&model_inv, &v_inv, &ubo_data->layers[cur_layer].mv_inverse);

	// Simplifies the shader.
	if (eq2->radius >= INFINITY) {
		ubo_data->layers[cur_layer].eq2_data.radius = 0.f;
	} else {
		ubo_data->layers[cur_layer].eq2_data.radius = eq2->radius;
	}

	ubo_data->layers[cur_layer].eq2_data.central_horizontal_angle = eq2->central_horizontal_angle;
	ubo_data->layers[cur_layer].eq2_data.upper_vertical_angle = eq2->upper_vertical_angle;
	ubo_data->layers[cur_layer].eq2_data.lower_vertical_angle = eq2->lower_vertical_angle;

	ubo_data->layers[cur_layer].image_info.color_image_index = cur_image;
	cur_image++;

	*out_cur_image = cur_image;
}

/// Data setup for a projection layer
static inline void
do_cs_projection_layer(const struct comp_layer *layer,
                       const struct xrt_pose *world_pose_scanout_begin,
                       uint32_t view_index,
                       uint32_t cur_layer,
                       uint32_t cur_image,
                       VkSampler clamp_to_edge,
                       VkSampler clamp_to_border_black,
                       VkSampler src_samplers[RENDER_MAX_IMAGES_SIZE],
                       VkImageView src_image_views[RENDER_MAX_IMAGES_SIZE],
                       struct render_compute_layer_ubo_data *ubo_data,
                       bool do_timewarp,
                       uint32_t *out_cur_image)
{
	const struct xrt_layer_data *layer_data = &layer->data;
	const struct xrt_layer_projection_view_data *vd = NULL;
	const struct xrt_layer_depth_data *dvd = NULL;

	if (layer_data->type == XRT_LAYER_PROJECTION) {
		view_index_to_projection_data(view_index, layer_data, &vd);
	} else {
		view_index_to_depth_data(view_index, layer_data, &vd, &dvd);
	}

	// An app image much larger than this view needs more than one sample per pixel, each layer by its own size.
	uint32_t sample_grid = calc_sample_grid(          //
	    vd->sub.rect.extent.w,                        //
	    vd->sub.rect.extent.h,                        //
	    ubo_data->view.w,                             //
	    ubo_data->view.h,                             //
	    SAMPLE_GRID_START_SQUASH,                     //
	    SAMPLE_GRID_TEXELS_PER_SAMPLE_SQUASH);        //
	ubo_data->layers[cur_layer].layer_data.sample_grid = sample_grid;
	if (view_index == 0) {
		static uint32_t last_grid = 1;
		log_sample_grid_change("the layer squasher", &last_grid, sample_grid, vd->sub.rect.extent.w,
		                       vd->sub.rect.extent.h, ubo_data->view.w, ubo_data->view.h);
	}

	uint32_t sc_array_index = is_view_index_right(view_index) ? 1 : 0;
	uint32_t array_index = vd->sub.array_index;
	const struct comp_swapchain_image *image = get_layer_image(layer, sc_array_index, vd->sub.image_index);

	// Color
	src_samplers[cur_image] = clamp_to_border_black;
	src_image_views[cur_image] = get_image_view(image, layer_data->flags, array_index);
	ubo_data->layers[cur_layer + 0].image_info.color_image_index = cur_image++;

	// Depth
	if (layer_data->type == XRT_LAYER_PROJECTION_DEPTH) {
		uint32_t d_array_index = dvd->sub.array_index;
		const struct comp_swapchain_image *d_image =
		    get_layer_depth_image(layer, sc_array_index, dvd->sub.image_index);

		src_samplers[cur_image] = clamp_to_edge; // Edge to keep depth stable at edges.
		src_image_views[cur_image] = get_image_view(d_image, layer_data->flags, d_array_index);
		ubo_data->layers[cur_layer + 0].image_info.depth_image_index = cur_image++;
	}

	// Chroma key - per layer settings
	const struct xrt_layer_chroma_key_data *ck = (layer_data->type == XRT_LAYER_PROJECTION_DEPTH)
	                                                 ? &layer_data->depth.chroma_key
	                                                 : &layer_data->proj.chroma_key;
	ubo_data->layers[cur_layer].chroma_key.hsv_min_h = ck->hsv_min.h;
	ubo_data->layers[cur_layer].chroma_key.hsv_min_s = ck->hsv_min.s;
	ubo_data->layers[cur_layer].chroma_key.hsv_min_v = ck->hsv_min.v;
	ubo_data->layers[cur_layer].chroma_key.hsv_max_h = ck->hsv_max.h;
	ubo_data->layers[cur_layer].chroma_key.hsv_max_s = ck->hsv_max.s;
	ubo_data->layers[cur_layer].chroma_key.hsv_max_v = ck->hsv_max.v;
	ubo_data->layers[cur_layer].chroma_key.curve = ck->curve;
	ubo_data->layers[cur_layer].chroma_key.despill = ck->despill;

	set_post_transform_rect(                           //
	    layer_data,                                    // data
	    &vd->sub.norm_rect,                            // src_norm_rect
	    false,                                         // invert_flip
	    &ubo_data->layers[cur_layer].post_transforms); // out_norm_rect

	// unused if timewarp is off
	if (do_timewarp) {
		render_calc_time_warp_matrix(                 //
		    &vd->pose,                                //
		    &vd->fov,                                 //
		    world_pose_scanout_begin,                 //
		    &ubo_data->layers[cur_layer].transforms); //
	} else {
		render_calc_time_warp_projection(             //
		    &vd->fov,                                 //
		    &ubo_data->layers[cur_layer].transforms); //
	}

	*out_cur_image = cur_image;
}

/// Data setup for a quad layer
static inline void
do_cs_quad_layer(const struct comp_layer *layer,
                 const struct xrt_matrix_4x4 *eye_view_mat,
                 const struct xrt_matrix_4x4 *world_view_mat,
                 uint32_t view_index,
                 uint32_t cur_layer,
                 uint32_t cur_image,
                 VkSampler clamp_to_edge,
                 VkSampler clamp_to_border_black,
                 VkSampler src_samplers[RENDER_MAX_IMAGES_SIZE],
                 VkImageView src_image_views[RENDER_MAX_IMAGES_SIZE],
                 struct render_compute_layer_ubo_data *ubo_data,
                 uint32_t *out_cur_image)
{
	const struct xrt_layer_data *layer_data = &layer->data;
	const struct xrt_layer_quad_data *q = &layer_data->quad;
	const uint32_t array_index = q->sub.array_index;
	const struct comp_swapchain_image *image = get_layer_image(layer, 0, q->sub.image_index);

	// Image to use.
	src_samplers[cur_image] = clamp_to_edge;
	src_image_views[cur_image] = get_image_view(image, layer_data->flags, array_index);

	// Set the normalized post transform values.
	struct xrt_normalized_rect post_transform = XRT_STRUCT_INIT;

	// Used for Subimage and OpenGL flip.
	set_post_transform_rect( //
	    layer_data,          // data
	    &q->sub.norm_rect,   // src_norm_rect
	    true,                // invert_flip
	    &post_transform);    // out_norm_rect

	// Is this layer viewspace or not.
	const struct xrt_matrix_4x4 *view_mat = is_layer_view_space(layer_data) ? eye_view_mat : world_view_mat;

	// Transform quad pose into view space.
	struct xrt_vec3 quad_position = XRT_STRUCT_INIT;
	math_matrix_4x4_transform_vec3(view_mat, &layer_data->quad.pose.position, &quad_position);

	// neutral quad layer faces +z, towards the user
	struct xrt_vec3 normal = (struct xrt_vec3){.x = 0, .y = 0, .z = 1};

	// rotation of the quad normal in world space
	struct xrt_quat rotation = layer_data->quad.pose.orientation;
	math_quat_rotate_vec3(&rotation, &normal, &normal);

	/*
	 * normal is a vector that originates on the plane, not on the origin.
	 * Instead of using the inverse quad transform to transform it into view space we can
	 * simply add up vectors:
	 *
	 * combined_normal [in world space] = plane_origin [in world space] + normal [in plane
	 * space] [with plane in world space]
	 *
	 * Then combined_normal can be transformed to view space via view matrix and a new
	 * normal_view_space retrieved:
	 *
	 * normal_view_space = combined_normal [in view space] - plane_origin [in view space]
	 */
	struct xrt_vec3 normal_view_space = normal;
	math_vec3_accum(&layer_data->quad.pose.position, &normal_view_space);
	math_matrix_4x4_transform_vec3(view_mat, &normal_view_space, &normal_view_space);
	math_vec3_subtract(&quad_position, &normal_view_space);

	struct xrt_vec3 scale = {1.f, 1.f, 1.f};
	struct xrt_matrix_4x4 plane_transform_view_space, inverse_quad_transform;
	math_matrix_4x4_model(&layer_data->quad.pose, &scale, &plane_transform_view_space);
	math_matrix_4x4_multiply(view_mat, &plane_transform_view_space, &plane_transform_view_space);
	math_matrix_4x4_inverse(&plane_transform_view_space, &inverse_quad_transform);

	// Write all of the UBO data.
	ubo_data->layers[cur_layer].post_transforms = post_transform;
	ubo_data->layers[cur_layer].quad_extent.val = layer_data->quad.size;
	ubo_data->layers[cur_layer].quad_position.val = quad_position;
	ubo_data->layers[cur_layer].quad_normal.val = normal_view_space;
	ubo_data->layers[cur_layer].inverse_quad_transform = inverse_quad_transform;
	ubo_data->layers[cur_layer].image_info.color_image_index = cur_image;
	cur_image++;

	*out_cur_image = cur_image;
}

static void
crc_clear_output(struct render_compute *render, const struct comp_render_dispatch_data *d)
{
	if (d->target.view_count > XRT_MAX_VIEWS) {
		U_LOG_E("Only supports max %d views!", XRT_MAX_VIEWS);
		assert(d->target.view_count <= XRT_MAX_VIEWS);
		return;
	}

	struct render_viewport_data target_viewport_datas[XRT_MAX_VIEWS];
	for (uint32_t i = 0; i < d->target.view_count; ++i) {
		target_viewport_datas[i] = d->views[i].target.viewport_data;
	}


	render_compute_clear(          //
	    render,                    //
	    d->target.cs.image,        //
	    d->target.cs.storage_view, // target_image_view
	    d->target.cs.final_layout, // final_layout
	    target_viewport_datas);    // views
}

/*
 *
 * Compute distortion helpers.
 *
 */

/// For use after squashing layers
static void
crc_distortion_after_squash(struct render_compute *render, const struct comp_render_dispatch_data *d)
{
	if (d->target.view_count > XRT_MAX_VIEWS) {
		U_LOG_E("Only supports max %d views!", XRT_MAX_VIEWS);
		assert(d->target.view_count <= XRT_MAX_VIEWS);
		return;
	}
	VkSampler clamp_to_border_black = render->r->samplers.clamp_to_border_black;

	// Data to fill in.
	VkImageView src_image_views[XRT_MAX_VIEWS];
	VkSampler src_samplers[XRT_MAX_VIEWS];
	struct render_viewport_data target_viewport_datas[XRT_MAX_VIEWS];
	struct xrt_normalized_rect src_norm_rects[XRT_MAX_VIEWS];
	struct xrt_fov src_fovs[XRT_MAX_VIEWS];
	struct xrt_pose world_poses_scanout_begin[XRT_MAX_VIEWS];
	struct xrt_pose world_poses_scanout_end[XRT_MAX_VIEWS];
	struct render_sample_grid sample_grid = {0};

	for (uint32_t i = 0; i < d->target.view_count; i++) {
		// Data to be filled in.
		VkImageView src_image_view;
		struct render_viewport_data viewport_data;
		struct xrt_normalized_rect src_norm_rect;

		// The scratch image is sized for the view, but the lens still squeezes its edge.
		sample_grid.min[i] = 1;
		sample_grid.max[i] = get_supersample_filter_mode() < 0 ? RENDER_MAX_SAMPLE_GRID : 1;
		sample_grid.texels_per_sample = (float)SAMPLE_GRID_TEXELS_PER_SAMPLE_DISTORTION;

		// Gather data.
		src_image_view = d->views[i].squash_as_src.sample_view;
		src_norm_rect = d->views[i].squash_as_src.norm_rect;
		viewport_data = d->views[i].target.viewport_data;

		// Fill in data.
		src_image_views[i] = src_image_view;
		src_norm_rects[i] = src_norm_rect;
		src_samplers[i] = clamp_to_border_black;
		target_viewport_datas[i] = viewport_data;

		if (d->do_timewarp) {
			world_poses_scanout_begin[i] = d->views[i].world_pose_scanout_begin;
			world_poses_scanout_end[i] = d->views[i].world_pose_scanout_end;
			src_fovs[i] = d->views[i].fov;
		}
	}

	if (!d->do_timewarp) {
		render_compute_projection_no_timewarp( //
		    render,                            //
		    src_samplers,                      //
		    src_image_views,                   //
		    src_norm_rects,                    //
		    d->target.cs.image,                //
		    d->target.cs.storage_view,         // target_image_view
		    d->target.cs.final_layout,         // target_final_layout
		    target_viewport_datas,             // views
		    &d->color_gain,                    // color_gain
		    &sample_grid,                      // sample_grid
		    NULL);                             // overlay
	} else {
		render_compute_projection_scanout_compensation( //
		    render,                                     //
		    src_samplers,                               //
		    src_image_views,                            //
		    src_norm_rects,                             //
		    src_fovs,                                   //
		    world_poses_scanout_begin,                  //
		    world_poses_scanout_end,                    //
		    d->target.cs.image,                         //
		    d->target.cs.storage_view,                  // target_image_view
		    d->target.cs.final_layout,                  // target_final_layout
		    target_viewport_datas,                      // views
		    &d->color_gain,                             // color_gain
		    &sample_grid);                              // sample_grid
	}
}

/*
 *
 * Where the layers above the app's can be in a view.
 *
 */

//! Bounds of points in the UV of a view.
struct overlay_bounds
{
	float min_x, min_y, max_x, max_y;
};

/*!
 * Add a point of a layer, in the space of the layer, to the bounds. False if
 * the point is not in front of the eye, where it has no place in the view.
 */
static bool
overlay_bounds_add(struct overlay_bounds *b,
                   const struct xrt_matrix_4x4 *model_view,
                   const struct xrt_normalized_rect *pre_transform,
                   float x,
                   float y,
                   float z)
{
	struct xrt_vec3 p = {x, y, z};
	math_matrix_4x4_transform_vec3(model_view, &p, &p);

	if (p.z > -0.001f) {
		return false;
	}

	// To tangent lengths, and from those to UV: what the layer squasher does to get a ray for a UV, backwards.
	const float u = (p.x / -p.z - pre_transform->x) / pre_transform->w;
	const float v = (p.y / p.z - pre_transform->y) / pre_transform->h;

	b->min_x = MIN(b->min_x, u);
	b->min_y = MIN(b->min_y, v);
	b->max_x = MAX(b->max_x, u);
	b->max_y = MAX(b->max_y, v);

	return true;
}

/*!
 * The part of a view a quad or cylinder layer can show in, false if that
 * can't be told and has to be taken as all of it.
 */
static bool
calc_overlay_layer_bounds(const struct xrt_layer_data *data,
                          const struct xrt_matrix_4x4 *eye_view_mat,
                          const struct xrt_matrix_4x4 *world_view_mat,
                          const struct xrt_normalized_rect *pre_transform,
                          struct overlay_bounds *out_bounds)
{
	const struct xrt_matrix_4x4 *view_mat = is_layer_view_space(data) ? eye_view_mat : world_view_mat;
	const struct xrt_vec3 scale = {1.f, 1.f, 1.f};
	struct xrt_matrix_4x4 model_view;
	struct overlay_bounds b = {FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
	bool ok = true;

	if (pre_transform->w == 0.0f || pre_transform->h == 0.0f) {
		return false;
	}

	switch (data->type) {
	case XRT_LAYER_QUAD: {
		const struct xrt_layer_quad_data *q = &data->quad;
		const float hw = fabsf(q->size.x) / 2.f;
		const float hh = fabsf(q->size.y) / 2.f;

		math_matrix_4x4_model(&q->pose, &scale, &model_view);
		math_matrix_4x4_multiply(view_mat, &model_view, &model_view);

		// A flat layer in front of the eye shows inside its four corners.
		ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, -hw, -hh, 0.f);
		ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, hw, -hh, 0.f);
		ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, -hw, hh, 0.f);
		ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, hw, hh, 0.f);
		break;
	}
	case XRT_LAYER_CYLINDER: {
		const struct xrt_layer_cylinder_data *c = &data->cylinder;
		const float radius = c->radius;
		const float angle = c->central_angle;

		if (!(radius > 0.f) || radius >= INFINITY || !(angle > 0.f) || !(c->aspect_ratio > 0.f)) {
			return false;
		}

		math_matrix_4x4_model(&c->pose, &scale, &model_view);
		math_matrix_4x4_multiply(view_mat, &model_view, &model_view);

		/*
		 * The arc lies inside the polygon of its two ends and of the
		 * points where the tangents at the ends of each of a few
		 * pieces of it meet, so the layer shows inside the corners
		 * of that polygon at the top and the bottom of the layer.
		 */
		enum { PIECES = 8 };
		const float piece = angle / (float)PIECES;
		const float outer = radius / cosf(piece / 2.f);
		const float hh = radius * angle / c->aspect_ratio / 2.f;

		for (int i = 0; i <= PIECES + 1 && ok; i++) {
			const bool end = i == 0 || i == PIECES + 1;
			// The two ends, and the middles of the pieces between them.
			const float a = -angle / 2.f + (i == 0 ? 0.f : i == PIECES + 1 ? angle : ((float)i - 0.5f) * piece);
			const float r = end ? radius : outer;
			const float x = r * sinf(a);
			const float z = -r * cosf(a);

			ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, x, -hh, z);
			ok = ok && overlay_bounds_add(&b, &model_view, pre_transform, x, hh, z);
		}
		break;
	}
	default: return false;
	}

	*out_bounds = b;

	return ok;
}

/*!
 * Where in a view the layers above the app's can be, see
 * @ref calc_overlay_area.
 */
struct overlay_area
{
	//! In the UV of the view: there is nothing of the layers outside of these.
	struct xrt_normalized_rect rects[RENDER_MAX_OVERLAY_RECTS];
	uint32_t rect_count;

	//! In pixels of the view in the scratch image: what holds all of the rects, the part to squash.
	struct render_viewport_data region;

	//! In the UV of the view: the part the distortion may read, see @ref render_compute_overlay.
	struct xrt_normalized_rect bounds;
};

/*!
 * Where in a view the layers above the app's can be. Most of a view has no
 * such layer in most frames, and writing all of a scratch image costs about
 * as much as the whole distortion does. So only the part the layers are in is
 * squashed, and the distortion only reads the scratch image for the pixels
 * that are near a layer: up to @ref RENDER_MAX_OVERLAY_RECTS rects say where.
 * Each rect is two texels of the scratch image larger than its layer, so
 * that outermost there are empty texels and all that is outside of the rects
 * can be taken as empty without reading it.
 */
static void
calc_overlay_area(const struct comp_layer *layers,
                  uint32_t layer_count,
                  const struct comp_render_view_data *view,
                  uint32_t view_index,
                  struct overlay_area *out_area)
{
	const uint32_t w = view->squash.viewport_data.w;
	const uint32_t h = view->squash.viewport_data.h;

	// Past the view on all sides: no sample is held back.
	const struct xrt_normalized_rect unbound = {-1.f, -1.f, 3.f, 3.f};

	U_ZERO(out_area);
	out_area->bounds = unbound;

	if (w == 0 || h == 0) {
		return;
	}

	struct xrt_matrix_4x4 world_view_mat, eye_view_mat;
	math_matrix_4x4_view_from_pose(&view->world_pose_scanout_begin, &world_view_mat);
	math_matrix_4x4_view_from_pose(&view->eye_pose, &eye_view_mat);

	// A bilinear sample reaches one texel far, the other is the one that stays empty.
	const float pad_x = 2.f / (float)w;
	const float pad_y = 2.f / (float)h;

	struct overlay_bounds boxes[RENDER_MAX_OVERLAY_RECTS];
	struct overlay_bounds all = {FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX};
	uint32_t count = 0;

	for (uint32_t i = 0; i < layer_count; i++) {
		const struct xrt_layer_data *data = &layers[i].data;
		struct overlay_bounds b;

		if (!is_layer_view_visible(data, view_index)) {
			continue;
		}

		if (!calc_overlay_layer_bounds(data, &eye_view_mat, &world_view_mat, &view->pre_transform, &b)) {
			// Could be anywhere.
			out_area->rects[0] = (struct xrt_normalized_rect){0.f, 0.f, 1.f, 1.f};
			out_area->rect_count = 1;
			out_area->region = (struct render_viewport_data){0, 0, w, h};
			return;
		}

		b.min_x = MAX(b.min_x - pad_x, 0.f);
		b.min_y = MAX(b.min_y - pad_y, 0.f);
		b.max_x = MIN(b.max_x + pad_x, 1.f);
		b.max_y = MIN(b.max_y + pad_y, 1.f);

		// Not in the view at all.
		if (b.min_x >= b.max_x || b.min_y >= b.max_y) {
			continue;
		}

		all.min_x = MIN(all.min_x, b.min_x);
		all.min_y = MIN(all.min_y, b.min_y);
		all.max_x = MAX(all.max_x, b.max_x);
		all.max_y = MAX(all.max_y, b.max_y);

		if (count < RENDER_MAX_OVERLAY_RECTS) {
			boxes[count++] = b;
			continue;
		}

		// More layers than rects, the last rect holds the rest of them.
		struct overlay_bounds *last = &boxes[count - 1];
		last->min_x = MIN(last->min_x, b.min_x);
		last->min_y = MIN(last->min_y, b.min_y);
		last->max_x = MAX(last->max_x, b.max_x);
		last->max_y = MAX(last->max_y, b.max_y);
	}

	if (count == 0) {
		return;
	}

	for (uint32_t i = 0; i < count; i++) {
		out_area->rects[i] = (struct xrt_normalized_rect){
		    .x = boxes[i].min_x,
		    .y = boxes[i].min_y,
		    .w = boxes[i].max_x - boxes[i].min_x,
		    .h = boxes[i].max_y - boxes[i].min_y,
		};
	}
	out_area->rect_count = count;

	// The texels that have their centre inside of the rects, all in one box.
	const uint32_t x0 = (uint32_t)CLAMP(floorf(all.min_x * (float)w), 0.f, (float)w);
	const uint32_t y0 = (uint32_t)CLAMP(floorf(all.min_y * (float)h), 0.f, (float)h);
	const uint32_t x1 = (uint32_t)CLAMP(ceilf(all.max_x * (float)w), 0.f, (float)w);
	const uint32_t y1 = (uint32_t)CLAMP(ceilf(all.max_y * (float)h), 0.f, (float)h);

	out_area->region = (struct render_viewport_data){x0, y0, x1 - x0, y1 - y0};

	/*
	 * A sample from the middle of the two outermost texels of the box
	 * reads only texels of the box, and those two are empty. At the
	 * edge of the view there is no such margin and none is needed, the
	 * sampler stops there.
	 */
	const float bx0 = x0 == 0 ? unbound.x : (float)(x0 + 1) / (float)w;
	const float by0 = y0 == 0 ? unbound.y : (float)(y0 + 1) / (float)h;
	const float bx1 = x1 == w ? unbound.x + unbound.w : (float)(x1 - 1) / (float)w;
	const float by1 = y1 == h ? unbound.y + unbound.h : (float)(y1 - 1) / (float)h;

	out_area->bounds = (struct xrt_normalized_rect){bx0, by0, bx1 - bx0, by1 - by0};
}

/*!
 * Distortion straight from the app's projection layer: the fast path, and
 * with @p overlay_areas the same with the other layers, which are squashed
 * into the scratch images then where the areas say, blended over it.
 */
static void
crc_distortion_fast_path(struct render_compute *render,
                         const struct comp_render_dispatch_data *d,
                         const struct comp_layer *layer,
                         const struct xrt_layer_projection_view_data *vds[XRT_MAX_VIEWS],
                         const struct overlay_area *overlay_areas)
{
	if (d->target.view_count > XRT_MAX_VIEWS) {
		U_LOG_E("Only supports max %d views!", XRT_MAX_VIEWS);
		assert(d->target.view_count <= XRT_MAX_VIEWS);
		return;
	}

	// Fetch from this data.
	const struct xrt_layer_data *data = &layer->data;

	VkSampler clamp_to_border_black = render->r->samplers.clamp_to_border_black;

	// Data to fill in.
	VkImageView src_image_views[XRT_MAX_VIEWS];
	VkSampler src_samplers[XRT_MAX_VIEWS];
	struct render_viewport_data target_viewport_datas[XRT_MAX_VIEWS];
	struct xrt_normalized_rect src_norm_rects[XRT_MAX_VIEWS];
	struct xrt_fov src_fovs[XRT_MAX_VIEWS];
	struct xrt_pose src_poses[XRT_MAX_VIEWS];
	struct xrt_pose world_poses_scanout_begin[XRT_MAX_VIEWS];
	struct xrt_pose world_poses_scanout_end[XRT_MAX_VIEWS];
	struct render_sample_grid sample_grid = {0};

	const bool with_overlay = overlay_areas != NULL;

	// The scratch images are read as the distortion after a squash reads them, see there.
	struct render_compute_overlay overlay = {
	    .max_grid = get_supersample_filter_mode() < 0 ? RENDER_MAX_SAMPLE_GRID : 1,
	};

	for (uint32_t i = 0; i < d->target.view_count; i++) {
		// Data to be filled in.
		VkImageView src_image_view;
		struct render_viewport_data viewport_data;
		struct xrt_normalized_rect src_norm_rect;
		struct xrt_fov src_fov;
		struct xrt_pose src_pose;
		struct xrt_pose world_pose_scanout_begin;
		struct xrt_pose world_pose_scanout_end;
		uint32_t array_index = vds[i]->sub.array_index;
		const struct comp_swapchain_image *image = get_layer_image(layer, i, vds[i]->sub.image_index);

		// Gather data.
		src_image_view = get_image_view(image, data->flags, array_index);
		src_norm_rect = vds[i]->sub.norm_rect;
		viewport_data = d->views[i].target.viewport_data;
		src_fov = vds[i]->fov;
		src_pose = vds[i]->pose;
		world_pose_scanout_begin = d->views[i].world_pose_scanout_begin;
		world_pose_scanout_end = d->views[i].world_pose_scanout_end;

		// No layer squasher has handled this for us already
		if (data->flip_y) {
			src_norm_rect.y += src_norm_rect.h;
			src_norm_rect.h = -src_norm_rect.h;
		}

		// Fill in data.
		src_image_views[i] = src_image_view;
		src_norm_rects[i] = src_norm_rect;
		src_samplers[i] = clamp_to_border_black;
		target_viewport_datas[i] = viewport_data;
		src_fovs[i] = src_fov;
		src_poses[i] = src_pose;
		world_poses_scanout_begin[i] = world_pose_scanout_begin;
		world_poses_scanout_end[i] = world_pose_scanout_end;

		// Past the edge of a scratch image there is no layer, not black as past the edge of the app's image.
		overlay.samplers[i] = render->r->samplers.clamp_to_edge;
		overlay.image_views[i] = d->views[i].squash_as_src.sample_view;
		overlay.norm_rects[i] = d->views[i].squash_as_src.norm_rect;
		overlay.fovs[i] = d->views[i].fov;
		overlay.new_poses_scanout_begin[i] = world_pose_scanout_begin;
		overlay.new_poses_scanout_end[i] = world_pose_scanout_end;
		if (with_overlay) {
			const struct overlay_area *area = &overlay_areas[i];

			for (uint32_t k = 0; k < area->rect_count; k++) {
				overlay.rects[i][k] = area->rects[k];
			}
			overlay.rect_counts[i] = area->rect_count;
			overlay.bounds[i] = area->bounds;
		}

		// The app's image goes straight to the display, it may be much larger than the view on it.
		calc_distortion_sample_grid(   //
		    vds[i]->sub.rect.extent.w, //
		    vds[i]->sub.rect.extent.h, //
		    viewport_data.w,           //
		    viewport_data.h,           //
		    i,                         //
		    &sample_grid);             //
		if (i == 0) {
			static uint32_t last_grid = 1;
			log_sample_grid_change("the distortion", &last_grid, sample_grid.min[i], vds[i]->sub.rect.extent.w,
			                       vds[i]->sub.rect.extent.h, viewport_data.w, viewport_data.h);
		}
	}

	if (!d->do_timewarp) {
		render_compute_projection_no_timewarp( //
		    render,                            //
		    src_samplers,                      //
		    src_image_views,                   //
		    src_norm_rects,                    //
		    d->target.cs.image,                //
		    d->target.cs.storage_view,         //
		    d->target.cs.final_layout,         //
		    target_viewport_datas,             //
		    &d->color_gain,                    // color_gain
		    &sample_grid,                      // sample_grid
		    with_overlay ? &overlay : NULL);   // overlay
	} else {
		render_compute_projection_timewarp( //
		    render,                         //
		    src_samplers,                   //
		    src_image_views,                //
		    src_norm_rects,                 //
		    src_poses,                      //
		    src_fovs,                       //
		    world_poses_scanout_begin,      //
		    world_poses_scanout_end,        //
		    d->target.cs.image,             //
		    d->target.cs.storage_view,      //
		    d->target.cs.final_layout,       //
		    target_viewport_datas,           //
		    &d->color_gain,                  // color_gain
		    &sample_grid,                    // sample_grid
		    with_overlay ? &overlay : NULL); // overlay
	}
}


/*
 *
 * 'Exported' function(s).
 *
 */

void
comp_render_cs_layer(struct render_compute *render,
                     uint32_t run_index,
                     uint32_t view_index,
                     const struct comp_layer *layers,
                     const uint32_t layer_count,
                     const struct xrt_normalized_rect *pre_transform,
                     const struct xrt_pose *world_pose_scanout_begin,
                     const struct xrt_pose *world_pose_scanout_end,
                     const struct xrt_pose *eye_pose,
                     VkImage target_image,
                     VkImageView target_image_view,
                     const struct render_viewport_data *target_view,
                     const struct render_viewport_data *region,
                     bool do_timewarp)
{
	VkSampler clamp_to_edge = render->r->samplers.clamp_to_edge;
	VkSampler clamp_to_border_black = render->r->samplers.clamp_to_border_black;

	// Not the transform of the views, but the inverse: actual view matrices.
	struct xrt_matrix_4x4 world_view_mat_scanout_begin, eye_view;
	math_matrix_4x4_view_from_pose(world_pose_scanout_begin, &world_view_mat_scanout_begin);
	math_matrix_4x4_view_from_pose(eye_pose, &eye_view);

	assert(run_index < RENDER_MAX_LAYER_RUNS_COUNT(render->r));

	struct render_buffer *ubo = &render->r->compute.layer.ubos[run_index];
	struct render_compute_layer_ubo_data *ubo_data = ubo->mapped;

	// Tightly pack layers in data struct.
	uint32_t cur_layer = 0;

	// Tightly pack color and optional depth images.
	uint32_t cur_image = 0;
	VkSampler src_samplers[RENDER_MAX_IMAGES_SIZE];
	VkImageView src_image_views[RENDER_MAX_IMAGES_SIZE];

	// All of the view, unless only a part of it is asked for.
	const struct render_viewport_data whole_view = {0, 0, target_view->w, target_view->h};
	if (region == NULL) {
		region = &whole_view;
	}

	ubo_data->view = *target_view;
	ubo_data->region = *region;
	ubo_data->pre_transform = *pre_transform;

	// Initialize chroma key settings for all layers to zero, and the sample grid, set by the projection layers.
	for (uint32_t i = 0; i < RENDER_MAX_LAYERS; i++) {
		ubo_data->layers[i].chroma_key = (struct render_chroma_key_info){0};
		ubo_data->layers[i].layer_data.sample_grid = 0;
	}

	for (uint32_t c_layer_i = 0; c_layer_i < layer_count; c_layer_i++) {
		const struct comp_layer *layer = &layers[c_layer_i];
		const struct xrt_layer_data *data = &layer->data;

		if (!is_layer_view_visible(data, view_index)) {
			continue;
		}

		/*!
		 * Stop compositing layers if device's sampled image limit is
		 * reached. For most hardware this isn't a problem, most have
		 * well over 32 max samplers. But notably the RPi4 only have 16
		 * which is a limit we may run into. But if you got 16+ layers
		 * on a RPi4 you have more problems then max samplers.
		 */
		uint32_t required_image_samplers;
		switch (data->type) {
		case XRT_LAYER_CYLINDER: required_image_samplers = 1; break;
		case XRT_LAYER_EQUIRECT2: required_image_samplers = 1; break;
		case XRT_LAYER_PROJECTION: required_image_samplers = 1; break;
		case XRT_LAYER_PROJECTION_DEPTH: required_image_samplers = 2; break;
		case XRT_LAYER_QUAD: required_image_samplers = 1; break;
		default:
			VK_ERROR(render->r->vk, "Skipping layer #%u, unknown type: %u", c_layer_i, data->type);
			continue; // Skip this layer if don't know about it.
		}

		//! Exit loop if shader cannot receive more image samplers
		if (cur_image + required_image_samplers > render->r->compute.layer.image_array_size) {
			break;
		}

		switch (data->type) {
		case XRT_LAYER_CYLINDER:
			do_cs_cylinder_layer(              //
			    layer,                         // layer
			    &eye_view,                     // eye_view_mat
			    &world_view_mat_scanout_begin, // world_view_mat
			    view_index,                    // view_index
			    cur_layer,                     // cur_layer
			    cur_image,                     // cur_image
			    clamp_to_edge,                 // clamp_to_edge
			    clamp_to_border_black,         // clamp_to_border_black
			    src_samplers,                  // src_samplers
			    src_image_views,               // src_image_views
			    ubo_data,                      // ubo_data
			    &cur_image);                   // out_cur_image
			break;
		case XRT_LAYER_EQUIRECT2:
			do_cs_equirect2_layer(             //
			    layer,                         // layer
			    &eye_view,                     // eye_view_mat
			    &world_view_mat_scanout_begin, // world_view_mat
			    view_index,                    // view_index
			    cur_layer,                     // cur_layer
			    cur_image,                     // cur_image
			    clamp_to_edge,                 // clamp_to_edge
			    clamp_to_border_black,         // clamp_to_border_black
			    src_samplers,                  // src_samplers
			    src_image_views,               // src_image_views
			    ubo_data,                      // ubo_data
			    &cur_image);                   // out_cur_image
			break;
		case XRT_LAYER_PROJECTION_DEPTH:
		case XRT_LAYER_PROJECTION: {
			do_cs_projection_layer(       //
			    layer,                    // layer
			    world_pose_scanout_begin, // world_pose_scanout_begin
			    view_index,               // view_index
			    cur_layer,                // cur_layer
			    cur_image,                // cur_image
			    clamp_to_edge,            // clamp_to_edge
			    clamp_to_border_black,    // clamp_to_border_black
			    src_samplers,             // src_samplers
			    src_image_views,          // src_image_views
			    ubo_data,                 // ubo_data
			    do_timewarp,              // do_timewarp
			    &cur_image);              // out_cur_image
		} break;
		case XRT_LAYER_QUAD: {
			do_cs_quad_layer(                  //
			    layer,                         // layer
			    &eye_view,                     // eye_view_mat
			    &world_view_mat_scanout_begin, // world_view_mat_scanout_begin
			    view_index,                    // view_index
			    cur_layer,                     // cur_layer
			    cur_image,                     // cur_image
			    clamp_to_edge,                 // clamp_to_edge
			    clamp_to_border_black,         // clamp_to_border_black
			    src_samplers,                  // src_samplers
			    src_image_views,               // src_image_views
			    ubo_data,                      // ubo_data
			    &cur_image);                   // out_cur_image
		} break;
		default:
			// Should not get here!
			assert(false);
			VK_ERROR(render->r->vk, "Should not get here!");
			continue;
		}

		// Shared with shader source, no enums there.
		uint32_t cs_layer_type = xrt_layer_to_cs_layer_type(data);

		// Context should always have a layer after it.
		assert((cs_layer_type != LAYER_COMP_TYPE_CONTEXT || cur_layer < (layer_count - 1)) &&
		       "Context should always have a layer after it.");

		// Inset should always have a layer before it.
		assert((cs_layer_type != LAYER_COMP_TYPE_INSET || cur_layer >= 1) &&
		       "Inset should always have a layer before it.");

		ubo_data->layers[cur_layer].layer_data.layer_type = cs_layer_type;
		ubo_data->layers[cur_layer].layer_data.unpremultiplied_alpha = is_layer_unpremultiplied(data);
		ubo_data->layers[cur_layer].layer_data.inverted_alpha = is_layer_alpha_inverted(data);
		apply_advanced_blend_from_layer(data, &ubo_data->layers[cur_layer].layer_data.advanced_blending,
		                                &ubo_data->layers[cur_layer].advanced_blend);
		apply_bias_and_scale_from_layer(data, &ubo_data->layers[cur_layer].color_scale,
		                                &ubo_data->layers[cur_layer].color_bias);

		// Finally okay to increment the current layer.
		cur_layer++;
	}

	// Set the number of layers.
	ubo_data->layer_count.value = cur_layer;

	for (uint32_t i = cur_layer; i < RENDER_MAX_LAYERS; i++) {
		ubo_data->layers[i].layer_data.layer_type = LAYER_COMP_TYPE_NOOP; // Explicit no-op.
	}

	//! @todo: If Vulkan 1.2, use VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT and skip this
	while (cur_image < render->r->compute.layer.image_array_size) {
		src_samplers[cur_image] = clamp_to_edge;
		src_image_views[cur_image] = render->r->mock.color.image_view;
		cur_image++;
	}

	VkDescriptorSet descriptor_set = render->layer_descriptor_sets[run_index];

	render_compute_layers( //
	    render,            //
	    descriptor_set,    //
	    ubo->buffer,       //
	    src_samplers,      //
	    src_image_views,   //
	    cur_image,         //
	    target_image_view, //
	    region,            // Only the size is used, for how much to dispatch.
	    do_timewarp);      //
}

/*!
 * Squash the layers into the scratch images. With @p areas only the region
 * of each is written, and what else is in the image is not to be read.
 * @p composition is which of the squashes of the frame this is, 0 or 1: a
 * frame can squash twice, see @ref RENDER_LAYER_COMPOSITIONS. Only the views
 * with their bit in @p view_mask are squashed.
 */
static void
squash_layers(struct render_compute *render,
              const struct comp_layer *layers,
              const uint32_t layer_count,
              const struct comp_render_dispatch_data *d,
              VkImageLayout transition_to,
              const struct overlay_area *areas,
              uint32_t composition,
              uint32_t view_mask)
{
	cmd_barrier_view_squash_images(            //
	    render->r->vk,                         //
	    d,                                     //
	    render->r->cmd,                        // cmd
	    0,                                     // src_access_mask
	    VK_ACCESS_SHADER_WRITE_BIT,            // dst_access_mask
	    VK_IMAGE_LAYOUT_UNDEFINED,             // transition_from
	    VK_IMAGE_LAYOUT_GENERAL,               // transition_to
	    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,    // src_stage_mask
	    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT); // dst_stage_mask

	for (uint32_t view_index = 0; view_index < d->squash_view_count; view_index++) {
		const struct comp_render_view_data *view = &d->views[view_index];

		if ((view_mask & (1u << view_index)) == 0) {
			continue;
		}
		const struct render_viewport_data *region = areas != NULL ? &areas[view_index].region : NULL;

		// No layer in this view.
		if (region != NULL && (region->w == 0 || region->h == 0)) {
			continue;
		}

		comp_render_cs_layer(                                 //
		    render,                                           //
		    composition * render->r->view_count + view_index, // run_index
		    view_index,                                       //
		    layers,                          //
		    layer_count,                     //
		    &view->pre_transform,            //
		    &view->world_pose_scanout_begin, //
		    &view->world_pose_scanout_end,   //
		    &view->eye_pose,                 //
		    view->squash.image,              //
		    view->squash.cs.storage_view,    //
		    &view->squash.viewport_data,     //
		    region,                          //
		    d->do_timewarp);                 //
	}

	cmd_barrier_view_squash_images(            //
	    render->r->vk,                         //
	    d,                                     //
	    render->r->cmd,                        // cmd
	    VK_ACCESS_SHADER_WRITE_BIT,            // src_access_mask
	    VK_ACCESS_MEMORY_READ_BIT,             // dst_access_mask
	    VK_IMAGE_LAYOUT_GENERAL,               // transition_from
	    transition_to,                         //
	    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,  // src_stage_mask
	    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT); // dst_stage_mask
}

void
comp_render_cs_layers(struct render_compute *render,
                      const struct comp_layer *layers,
                      const uint32_t layer_count,
                      const struct comp_render_dispatch_data *d,
                      VkImageLayout transition_to)
{
	squash_layers(render, layers, layer_count, d, transition_to, NULL, 0, UINT32_MAX);
}

/*!
 * Can the distortion read this layer by itself, as the bottom layer of a
 * frame? What the layer squasher does to a projection layer and the
 * distortion does not: colour scale and bias, the chroma key, the two parts
 * of a quad view layer, and an alpha the colour still has to be multiplied
 * with.
 */
static bool
is_layer_for_distortion(const struct xrt_layer_data *data)
{
	const struct xrt_layer_chroma_key_data *ck = NULL;

	switch (data->type) {
	case XRT_LAYER_PROJECTION: ck = &data->proj.chroma_key; break;
	case XRT_LAYER_PROJECTION_DEPTH: ck = &data->depth.chroma_key; break;
	default: return false;
	}

	if (xrt_layer_to_cs_layer_type(data) != LAYER_COMP_TYPE_PROJECTION) {
		return false;
	}
	if ((data->flags & XRT_LAYER_COMPOSITION_COLOR_BIAS_SCALE) != 0 || ck->curve > 0.0f) {
		return false;
	}

	// Nothing is below the layer, so its alpha only matters where the squasher multiplies the colour with it.
	if ((data->flags & XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT) != 0 && is_layer_unpremultiplied(data)) {
		return false;
	}

	return true;
}

enum comp_render_cs_route
comp_render_cs_get_route(const struct comp_layer *layers,
                         const uint32_t layer_count,
                         const struct comp_render_dispatch_data *d)
{
	if (layer_count == 0) {
		return COMP_RENDER_CS_ROUTE_CLEAR;
	}

	const enum xrt_layer_type type = layers[0].data.type;
	const bool projection = type == XRT_LAYER_PROJECTION || type == XRT_LAYER_PROJECTION_DEPTH;

	// The caller has looked at the layers, see can_do_one_projection_layer_fast_path.
	if (d->fast_path && projection) {
		return COMP_RENDER_CS_ROUTE_DIRECT;
	}

	// Without the fast path there are scratch images, and the layers alone decide.
	if (d->fast_path || !is_layer_for_distortion(&layers[0].data)) {
		return COMP_RENDER_CS_ROUTE_SQUASH;
	}

	/*
	 * One projection layer, alone or with other kinds of layers above
	 * it: an app and its overlays. A second projection layer would hide
	 * the first, or be one that is meant to be blended with it, squash
	 * those.
	 */
	for (uint32_t i = 1; i < layer_count; i++) {
		switch (layers[i].data.type) {
		case XRT_LAYER_QUAD:
		case XRT_LAYER_CYLINDER:
		case XRT_LAYER_EQUIRECT2: break;
		default: return COMP_RENDER_CS_ROUTE_SQUASH;
		}
	}

	return layer_count == 1 ? COMP_RENDER_CS_ROUTE_DIRECT : COMP_RENDER_CS_ROUTE_OVERLAY;
}

/*!
 * Says in the log when the route of the frames changes, they are rare and say
 * what happens to the app's image.
 */
static void
log_route_change(enum comp_render_cs_route route, uint32_t layer_count, bool also_squashed)
{
	static enum comp_render_cs_route last_route = COMP_RENDER_CS_ROUTE_CLEAR;
	static bool last_also_squashed = false;
	if (last_route == route && last_also_squashed == also_squashed) {
		return;
	}
	last_route = route;
	last_also_squashed = also_squashed;

	const char *what = "";
	switch (route) {
	case COMP_RENDER_CS_ROUTE_CLEAR: what = "no layers, the display is cleared"; break;
	case COMP_RENDER_CS_ROUTE_DIRECT: what = "direct, the distortion reads the app's image"; break;
	case COMP_RENDER_CS_ROUTE_OVERLAY:
		what = "overlay, the distortion reads the app's image and blends the other layers, squashed, over it";
		break;
	case COMP_RENDER_CS_ROUTE_SQUASH:
		what = "squash, the distortion reads the scratch image all layers were squashed into";
		break;
	}

	// As the log of the sample grid: not behind the global log level.
	U_LOG_IFL_I(U_LOGGING_INFO, "Compositor route with %u layer(s): %s%s", layer_count, what,
	            also_squashed ? "; all layers are squashed into a scratch image as well, something reads it" : "");
}

void
comp_render_cs_dispatch(struct render_compute *render,
                        const struct comp_layer *layers,
                        const uint32_t layer_count,
                        const struct comp_render_dispatch_data *d)
{
	if (!d->target.initialized) {
		VK_ERROR(render->r->vk, "Target hasn't been initialized, not rendering anything.");
		assert(d->target.initialized);
		return;
	}

	const enum comp_render_cs_route route = comp_render_cs_get_route(layers, layer_count, d);

	// A mirror or a screenshot wants the whole picture in the scratch images, and the display did not need it there.
	const bool also_squash = d->scratch_view_mask != 0 && d->squash_view_count > 0 &&
	                         (route == COMP_RENDER_CS_ROUTE_DIRECT || route == COMP_RENDER_CS_ROUTE_OVERLAY);
	log_route_change(route, layer_count, also_squash);

	// We want to read from the images afterwards.
	VkImageLayout transition_to = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

	switch (route) {
	case COMP_RENDER_CS_ROUTE_DIRECT:
	case COMP_RENDER_CS_ROUTE_OVERLAY: {
		// The distortion reads the first layer, the app's.
		const struct comp_layer *layer = &layers[0];
		const struct xrt_layer_projection_view_data *vds[XRT_MAX_VIEWS];
		for (uint32_t view = 0; view < d->target.view_count; ++view) {
			if (layer->data.type == XRT_LAYER_PROJECTION) {
				vds[view] = &layer->data.proj.v[view];
			} else {
				vds[view] = &layer->data.depth.v[view];
			}
		}

		const bool with_overlay = route == COMP_RENDER_CS_ROUTE_OVERLAY;
		struct overlay_area areas[XRT_MAX_VIEWS];
		if (with_overlay) {
			for (uint32_t view = 0; view < XRT_MAX_VIEWS; view++) {
				calc_overlay_area(layers + 1, layer_count - 1, &d->views[view], view, &areas[view]);
			}

			// The other layers into the scratch images, where they are: see-through around them, not written beyond.
			squash_layers(       //
			    render,          //
			    layers + 1,      //
			    layer_count - 1, //
			    d,               //
			    transition_to,   //
			    areas,           //
			    0,               // composition
			    UINT32_MAX);     // view_mask
		}

		crc_distortion_fast_path(         //
		    render,                       //
		    d,                            //
		    layer,                        //
		    vds,                          //
		    with_overlay ? areas : NULL); // overlay_areas

		/*
		 * The display is done. Whoever looks at the scratch images
		 * after the frame gets them as they always were, with every
		 * layer: that costs a squash for each view looked at, and
		 * only when somebody looks.
		 */
		if (also_squash) {
			squash_layers(     //
			    render,        //
			    layers,        //
			    layer_count,   //
			    d,             //
			    transition_to, //
			    NULL,                     // areas
			    1,                        // composition
			    d->scratch_view_mask);    // view_mask
		}
	} break;
	case COMP_RENDER_CS_ROUTE_SQUASH:
		if (d->fast_path) {
			U_LOG_W("Wanted fast path but no projection layer, falling back to layer squasher.");
		}

		/*
		 * Layer squashing.
		 */
		comp_render_cs_layers( //
		    render,            //
		    layers,            //
		    layer_count,       //
		    d,                 //
		    transition_to);    //

		/*
		 * Distortion.
		 */
		crc_distortion_after_squash( //
		    render,                  //
		    d);                      //
		break;
	case COMP_RENDER_CS_ROUTE_CLEAR:
		// Just clear the screen
		crc_clear_output( //
		    render,       //
		    d);           //
		break;
	}
}
