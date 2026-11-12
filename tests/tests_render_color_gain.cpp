// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Runs the compute distortion shader and the graphics mesh distortion
 *        shaders with and without a display colour gain on the GPU and checks
 *        the output, including that a unity gain is bit identical to no gain.
 */

#include "catch_amalgamated.hpp"

#include "render/render_interface.h"

#include "util/comp_vulkan.h"
#include "util/u_distortion_mesh.h"
#include "util/u_extension_list.h"
#include "vk/vk_cmd.h"
#include "vk/vk_helpers.h"
#include "xrt/xrt_defines.h"
#include "xrt/xrt_device.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kViewSize = 16;
constexpr uint32_t kTargetWidth = kViewSize * 2;
constexpr uint32_t kTargetHeight = kViewSize;

// The linear colour the source images are cleared to.
constexpr float kSourceLinear[3] = {0.8f, 0.6f, 0.4f};

struct Pixel
{
	uint8_t r, g, b, a;
};

static uint8_t
linear_to_srgb_u8(float value)
{
	double v = value < 0.0031308 ? 12.92 * value : 1.055 * std::pow((double)value, 1.0 / 2.4) - 0.055;
	return (uint8_t)std::lround(v * 255.0);
}

static bool
init_vk(vk_bundle *vk)
{
	static const char *required_instance_extensions[] = {nullptr};
	static const char *optional_instance_extensions[] = {
	    VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
	};
	static const char *required_device_extensions[] = {nullptr};
	static const char *optional_device_extensions[] = {nullptr};

	auto required_instance_ext_list =
	    u_extension_list_create_from_array(required_instance_extensions, ARRAY_SIZE(required_instance_extensions));
	auto optional_instance_ext_list =
	    u_extension_list_create_from_array(optional_instance_extensions, ARRAY_SIZE(optional_instance_extensions));
	auto required_device_ext_list =
	    u_extension_list_create_from_array(required_device_extensions, ARRAY_SIZE(required_device_extensions));
	auto optional_device_ext_list =
	    u_extension_list_create_from_array(optional_device_extensions, ARRAY_SIZE(optional_device_extensions));

	struct comp_vulkan_arguments vk_args = {
	    .required_instance_version = VK_MAKE_VERSION(1, 0, 0),
	    .get_instance_proc_address = vkGetInstanceProcAddr,
	    .required_instance_extensions = required_instance_ext_list,
	    .optional_instance_extensions = optional_instance_ext_list,
	    .required_device_extensions = required_device_ext_list,
	    .optional_device_extensions = optional_device_ext_list,
	    .log_level = U_LOGGING_WARN,
	    .only_compute_queue = false,
	    .timeline_semaphore = false,
	    .selected_gpu_index = -1,
	    .lookup_with_uuid = false,
	    .selected_gpu_uuid = {},
	    .client_gpu_index = -1,
	};

	struct comp_vulkan_results vk_res = {};
	const bool ok = comp_vulkan_init_bundle(vk, &vk_args, &vk_res);

	u_extension_list_destroy(&required_instance_ext_list);
	u_extension_list_destroy(&optional_instance_ext_list);
	u_extension_list_destroy(&required_device_ext_list);
	u_extension_list_destroy(&optional_device_ext_list);

	return ok;
}

//! Everything needed to run the compute distortion on a small target.
struct Fixture
{
	vk_bundle vk{};
	bool vk_ok = false;

	xrt_hmd_parts parts{};
	xrt_device xdev{};

	render_shaders shaders{};
	render_resources r{};
	bool resources_ok = false;

	VkDeviceMemory src_mem = VK_NULL_HANDLE;
	VkImage src_image = VK_NULL_HANDLE;
	VkImageView src_view = VK_NULL_HANDLE;

	VkDeviceMemory dst_mem = VK_NULL_HANDLE;
	VkImage dst_image = VK_NULL_HANDLE;
	VkImageView dst_view = VK_NULL_HANDLE;

	// Graphics path target, sRGB so the hardware does the encoding.
	VkDeviceMemory gfx_mem = VK_NULL_HANDLE;
	VkImage gfx_image = VK_NULL_HANDLE;
	VkImageView gfx_view = VK_NULL_HANDLE;
	render_gfx_render_pass rgrp{};
	render_gfx_target_resources rtr{};
	bool gfx_ok = false;

	render_buffer readback{};

	bool
	init()
	{
		vk_ok = init_vk(&vk);
		if (!vk_ok) {
			return false;
		}

		// A two view HMD without distortion.
		xdev.hmd = &parts;
		parts.view_count = 2;
		for (uint32_t i = 0; i < 2; i++) {
			parts.views[i].rot = xrt_matrix_2x2{{{1, 0, 0, 1}}};
			parts.distortion.fov[i] = xrt_fov{-0.7f, 0.7f, 0.7f, -0.7f};
		}
		u_distortion_mesh_set_none(&xdev);

		REQUIRE(render_shaders_load(&shaders, &vk));
		resources_ok = render_resources_init(&r, &shaders, &vk, &xdev);
		REQUIRE(resources_ok);
		REQUIRE(render_distortion_images_ensure(&r, &vk, &xdev, false));

		VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		// Source, sampled through an sRGB view so the shader sees linear values.
		REQUIRE(vk_create_image_simple(&vk, VkExtent2D{kViewSize, kViewSize}, VK_FORMAT_R8G8B8A8_SRGB,
		                               VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &src_mem,
		                               &src_image) == VK_SUCCESS);
		REQUIRE(vk_create_view(&vk, src_image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_SRGB, range,
		                       &src_view) == VK_SUCCESS);

		// Target, a UNORM storage image like the direct mode targets.
		REQUIRE(vk_create_image_simple(&vk, VkExtent2D{kTargetWidth, kTargetHeight}, VK_FORMAT_R8G8B8A8_UNORM,
		                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &dst_mem,
		                               &dst_image) == VK_SUCCESS);
		REQUIRE(vk_create_view(&vk, dst_image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, range,
		                       &dst_view) == VK_SUCCESS);

		REQUIRE(vk_create_image_simple(&vk, VkExtent2D{kTargetWidth, kTargetHeight}, VK_FORMAT_R8G8B8A8_SRGB,
		                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		                               &gfx_mem, &gfx_image) == VK_SUCCESS);
		REQUIRE(vk_create_view(&vk, gfx_image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_SRGB, range,
		                       &gfx_view) == VK_SUCCESS);
		REQUIRE(render_gfx_render_pass_init(&rgrp, &r, VK_FORMAT_R8G8B8A8_SRGB, VK_ATTACHMENT_LOAD_OP_CLEAR,
		                                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL));
		REQUIRE(render_gfx_target_resources_init(&rtr, &r, &rgrp, gfx_view,
		                                         VkExtent2D{kTargetWidth, kTargetHeight}));
		gfx_ok = true;

		REQUIRE(render_buffer_init(&vk, &readback, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		                           kTargetWidth * kTargetHeight * sizeof(Pixel)) == VK_SUCCESS);
		REQUIRE(render_buffer_map(&vk, &readback) == VK_SUCCESS);

		return true;
	}

	~Fixture()
	{
		if (!vk_ok) {
			return;
		}

		vk.vkDeviceWaitIdle(vk.device);

		render_buffer_fini(&vk, &readback);
		if (gfx_ok) {
			render_gfx_target_resources_fini(&rtr);
			render_gfx_render_pass_fini(&rgrp);
		}
		vk.vkDestroyImageView(vk.device, gfx_view, nullptr);
		vk.vkDestroyImage(vk.device, gfx_image, nullptr);
		vk.vkFreeMemory(vk.device, gfx_mem, nullptr);
		vk.vkDestroyImageView(vk.device, dst_view, nullptr);
		vk.vkDestroyImage(vk.device, dst_image, nullptr);
		vk.vkFreeMemory(vk.device, dst_mem, nullptr);
		vk.vkDestroyImageView(vk.device, src_view, nullptr);
		vk.vkDestroyImage(vk.device, src_image, nullptr);
		vk.vkFreeMemory(vk.device, src_mem, nullptr);

		if (resources_ok) {
			render_resources_fini(&r);
		}
		render_shaders_fini(&shaders, &vk);

		free(parts.distortion.mesh.vertices);
		free(parts.distortion.mesh.indices);

		vk.vkDestroyDevice(vk.device, nullptr);
		vk_deinit_mutex(&vk);
		vk.vkDestroyInstance(vk.instance, nullptr);
	}

	//! Record clearing the source to @ref kSourceLinear.
	void
	record_source_clear(VkCommandBuffer cmd)
	{
		VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		vk_cmd_image_barrier_gpu_locked(&vk, cmd, src_image, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
		                                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, range);
		VkClearColorValue clear = {};
		clear.float32[0] = kSourceLinear[0];
		clear.float32[1] = kSourceLinear[1];
		clear.float32[2] = kSourceLinear[2];
		clear.float32[3] = 1.0f;
		vk.vkCmdClearColorImage(cmd, src_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
		vk_cmd_image_barrier_gpu_locked(&vk, cmd, src_image, VK_ACCESS_TRANSFER_WRITE_BIT,
		                                VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, range);
	}

	//! Record copying @p image (in TRANSFER_SRC_OPTIMAL) to the readback buffer.
	void
	record_readback(VkCommandBuffer cmd, VkImage image, VkAccessFlags src_access)
	{
		VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		vk_cmd_image_barrier_gpu_locked(&vk, cmd, image, src_access, VK_ACCESS_TRANSFER_READ_BIT,
		                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, range);
		VkBufferImageCopy region = {};
		region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageExtent = {kTargetWidth, kTargetHeight, 1};
		vk.vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1,
		                          &region);
	}

	//! Submit the command buffer, wait for it and return the readback buffer.
	std::vector<Pixel>
	submit_and_read(VkCommandBuffer cmd)
	{
		VkSubmitInfo submit = {};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;
		REQUIRE(vk_cmd_submit_locked(&vk, vk.main_queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
		REQUIRE(vk.vkDeviceWaitIdle(vk.device) == VK_SUCCESS);

		const Pixel *pixels = static_cast<const Pixel *>(readback.mapped);
		return std::vector<Pixel>(pixels, pixels + kTargetWidth * kTargetHeight);
	}

	/*!
	 * Clear the source, run the compute distortion shader with @p gain into
	 * the UNORM storage target and read the target back.
	 */
	std::vector<Pixel>
	run(const xrt_colour_rgb_f32 *gain, bool timewarp, const render_sample_grid *sample_grid = nullptr)
	{
		render_compute rc{};
		REQUIRE(render_compute_init(&rc, &r));
		REQUIRE(render_compute_begin(&rc));

		VkCommandBuffer cmd = r.cmd;
		record_source_clear(cmd);

		VkSampler samplers[XRT_MAX_VIEWS] = {r.samplers.clamp_to_edge, r.samplers.clamp_to_edge};
		VkImageView views[XRT_MAX_VIEWS] = {src_view, src_view};
		xrt_normalized_rect rects[XRT_MAX_VIEWS] = {{0, 0, 1, 1}, {0, 0, 1, 1}};
		render_viewport_data viewports[XRT_MAX_VIEWS] = {
		    {0, 0, kViewSize, kViewSize},
		    {kViewSize, 0, kViewSize, kViewSize},
		};

		if (timewarp) {
			// Same old and new pose, so the timewarp is an identity.
			xrt_pose poses[XRT_MAX_VIEWS] = {XRT_POSE_IDENTITY, XRT_POSE_IDENTITY};
			render_compute_projection_timewarp(&rc, samplers, views, rects, poses, parts.distortion.fov,
			                                   poses, poses, dst_image, dst_view,
			                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, viewports, gain,
			                                   sample_grid, nullptr);
		} else {
			render_compute_projection_no_timewarp(&rc, samplers, views, rects, dst_image, dst_view,
			                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, viewports, gain,
			                                      sample_grid, nullptr);
		}

		record_readback(cmd, dst_image, VK_ACCESS_SHADER_WRITE_BIT);

		REQUIRE(render_compute_end(&rc));
		std::vector<Pixel> ret = submit_and_read(cmd);
		render_compute_fini(&rc);

		return ret;
	}

	/*!
	 * Clear the source, run the graphics mesh distortion with @p gain into the
	 * sRGB colour attachment target and read the target back.
	 */
	std::vector<Pixel>
	run_gfx(const xrt_colour_rgb_f32 *gain, bool timewarp)
	{
		render_gfx rg{};
		REQUIRE(render_gfx_init(&rg, &r));
		REQUIRE(render_gfx_begin(&rg));

		VkCommandBuffer cmd = r.cmd;
		record_source_clear(cmd);

		VkDescriptorSet descriptor_sets[XRT_MAX_VIEWS] = {};
		for (uint32_t i = 0; i < 2; i++) {
			render_gfx_mesh_ubo_data data = {};
			data.vertex_rot = xrt_matrix_2x2{{{1, 0, 0, 1}}};
			data.post_transform = xrt_normalized_rect{0, 0, 1, 1};
			if (timewarp) {
				// Same old and new pose, so the timewarp is an identity.
				xrt_pose pose = XRT_POSE_IDENTITY;
				render_calc_uv_to_tangent_lengths_rect(&parts.distortion.fov[i], &data.pre_transform);
				render_calc_time_warp_matrix(&pose, &parts.distortion.fov[i], &pose,
				                             &data.transform_scanout_begin);
				render_calc_time_warp_matrix(&pose, &parts.distortion.fov[i], &pose,
				                             &data.transform_scanout_end);
			}
			render_calc_color_gain_data(gain, &data.color_gain);

			REQUIRE(render_gfx_mesh_alloc_and_write(&rg, &data, r.samplers.clamp_to_edge, src_view,
			                                        &descriptor_sets[i]) == VK_SUCCESS);
		}

		VkClearColorValue black = {};
		black.float32[3] = 1.0f;
		REQUIRE(render_gfx_begin_target(&rg, &rtr, &black));
		for (uint32_t i = 0; i < 2; i++) {
			render_viewport_data viewport = {i * kViewSize, 0, kViewSize, kViewSize};
			render_gfx_begin_view(&rg, i, &viewport, &viewport);
			render_gfx_mesh_draw(&rg, i, descriptor_sets[i], timewarp);
			render_gfx_end_view(&rg);
		}
		render_gfx_end_target(&rg);

		record_readback(cmd, gfx_image, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

		REQUIRE(render_gfx_end(&rg));
		std::vector<Pixel> ret = submit_and_read(cmd);
		render_gfx_fini(&rg);

		return ret;
	}
};

static void
require_uniform(const std::vector<Pixel> &pixels, Pixel expected, int tolerance)
{
	for (const Pixel &p : pixels) {
		REQUIRE(std::abs((int)p.r - (int)expected.r) <= tolerance);
		REQUIRE(std::abs((int)p.g - (int)expected.g) <= tolerance);
		REQUIRE(std::abs((int)p.b - (int)expected.b) <= tolerance);
	}
}

static bool
same_bytes(const std::vector<Pixel> &a, const std::vector<Pixel> &b)
{
	return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(Pixel)) == 0;
}

} // namespace


TEST_CASE("render_calc_color_gain_data")
{
	render_color_gain_data data{};

	render_calc_color_gain_data(nullptr, &data);
	CHECK(data.enabled == 0.0f);

	xrt_colour_rgb_f32 unity = {1.0f, 1.0f, 1.0f};
	render_calc_color_gain_data(&unity, &data);
	CHECK(data.enabled == 0.0f);
	CHECK(data.r == 1.0f);

	xrt_colour_rgb_f32 tint = {1.0f, 0.9f, 0.5f};
	render_calc_color_gain_data(&tint, &data);
	CHECK(data.enabled != 0.0f);
	CHECK(data.r == 1.0f);
	CHECK(data.g == 0.9f);
	CHECK(data.b == 0.5f);
}

TEST_CASE("distortion colour gain")
{
	Fixture f;
	if (!f.init()) {
		SKIP("Vulkan device unavailable on this runner");
	}

	for (int i = 0; i < 4; i++) {
		bool timewarp = (i & 1) != 0;
		bool gfx = (i & 2) != 0;
		INFO("timewarp: " << timewarp << " gfx: " << gfx);

		auto run = [&](const xrt_colour_rgb_f32 *gain) {
			return gfx ? f.run_gfx(gain, timewarp) : f.run(gain, timewarp);
		};

		const std::vector<Pixel> none = run(nullptr);

		// Sanity check the plain output, sRGB-8 round trips are within one step.
		Pixel expected_none = {linear_to_srgb_u8(kSourceLinear[0]), linear_to_srgb_u8(kSourceLinear[1]),
		                       linear_to_srgb_u8(kSourceLinear[2]), 255};
		require_uniform(none, expected_none, 1);

		// A unity gain must not change a single bit.
		xrt_colour_rgb_f32 unity = {1.0f, 1.0f, 1.0f};
		CHECK(same_bytes(run(&unity), none));

		// A tint, applied to linear colour before the sRGB encoding.
		xrt_colour_rgb_f32 tint = {0.5f, 1.0f, 0.0f};
		const std::vector<Pixel> tinted = run(&tint);
		Pixel expected_tint = {linear_to_srgb_u8(kSourceLinear[0] * 0.5f), none[0].g, 0, 255};
		require_uniform(tinted, expected_tint, 1);
		for (size_t i = 0; i < tinted.size(); i++) {
			// Gain of exactly one leaves the channel exactly as it was.
			REQUIRE(tinted[i].g == none[i].g);
			REQUIRE(tinted[i].b == 0);
		}

		// Going back to unity restores the original output exactly.
		CHECK(same_bytes(run(&unity), none));
	}
}

TEST_CASE("distortion sample grid")
{
	Fixture f;
	if (!f.init()) {
		SKIP("Vulkan device unavailable on this runner");
	}

	for (int i = 0; i < 2; i++) {
		bool timewarp = i != 0;
		INFO("timewarp: " << timewarp);

		const std::vector<Pixel> none = f.run(nullptr, timewarp);

		// A grid of one is the plain single sample, not a bit different.
		const render_sample_grid one = {{1, 1}, {1, 1}, 1.6f};
		CHECK(same_bytes(f.run(nullptr, timewarp, &one), none));

		// Averaging several samples of a source of one colour gives that colour, on both views.
		Pixel expected = {linear_to_srgb_u8(kSourceLinear[0]), linear_to_srgb_u8(kSourceLinear[1]),
		                  linear_to_srgb_u8(kSourceLinear[2]), 255};
		for (uint32_t grid = 2; grid <= RENDER_MAX_SAMPLE_GRID; grid++) {
			INFO("grid: " << grid);
			const render_sample_grid grids = {{grid, grid}, {grid, grid}, 1.6f};
			require_uniform(f.run(nullptr, timewarp, &grids), expected, 1);
		}

		// Out of range grids are clamped, and each view has its own.
		const render_sample_grid odd = {{0, 9}, {0, 9}, 1.6f};
		require_uniform(f.run(nullptr, timewarp, &odd), expected, 1);

		// A grid sized per pixel, from one sample to the most, also with a nonsense texel count.
		const render_sample_grid per_pixel = {{1, 2}, {RENDER_MAX_SAMPLE_GRID, 9}, 1.6f};
		require_uniform(f.run(nullptr, timewarp, &per_pixel), expected, 1);
		const render_sample_grid per_pixel_zero = {{1, 1}, {RENDER_MAX_SAMPLE_GRID, RENDER_MAX_SAMPLE_GRID}, 0.0f};
		require_uniform(f.run(nullptr, timewarp, &per_pixel_zero), expected, 1);

		// A most that is below the fewest is the fewest.
		const render_sample_grid below = {{1, 1}, {0, 0}, 1.6f};
		CHECK(same_bytes(f.run(nullptr, timewarp, &below), none));

		// The colour gain still applies to the averaged colour.
		xrt_colour_rgb_f32 tint = {0.5f, 1.0f, 0.0f};
		const render_sample_grid two = {{2, 2}, {RENDER_MAX_SAMPLE_GRID, RENDER_MAX_SAMPLE_GRID}, 1.6f};
		Pixel expected_tint = {linear_to_srgb_u8(kSourceLinear[0] * 0.5f), expected.g, 0, 255};
		require_uniform(f.run(&tint, timewarp, &two), expected_tint, 1);
	}
}
