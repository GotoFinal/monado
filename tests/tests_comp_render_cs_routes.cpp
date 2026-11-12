// Copyright 2026, GotoFinal
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Which route the compute renderer takes for the layers of a frame,
 *        and that the routes put the same picture on the target: an app's
 *        projection layer with a quad layer above it, with the app's layer
 *        kept out of the squash and with everything squashed.
 */

#include "catch_amalgamated.hpp"

#include "render/render_interface.h"

#include "math/m_api.h"
#include "util/comp_layer_accum.h"
#include "util/comp_render.h"
#include "util/comp_swapchain.h"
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

// Linear colours: the app's image, and what the other layers show, premultiplied with an alpha of a half.
constexpr float kAppLinear[3] = {0.8f, 0.6f, 0.4f};
constexpr float kOverLinear[4] = {0.1f, 0.3f, 0.45f, 0.5f};

struct Pixel
{
	uint8_t r, g, b, a;
};

uint8_t
linear_to_srgb_u8(float value)
{
	double v = value < 0.0031308 ? 12.92 * value : 1.055 * std::pow((double)value, 1.0 / 2.4) - 0.055;
	return (uint8_t)std::lround(v * 255.0);
}

bool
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

const VkImageSubresourceRange kRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

//! An 8 bit image with a view for linear samples, one that reads an alpha of one, and one to store into.
struct Image
{
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	VkImageView unorm = VK_NULL_HANDLE;
	VkImageView srgb[1] = {VK_NULL_HANDLE};
	VkImageView srgb_no_alpha[1] = {VK_NULL_HANDLE};
};

//! The layers of a frame, by what is in them.
enum class Frame
{
	//! The app's projection layer.
	APP,
	//! The app's layer and a quad layer over the left half of the view.
	APP_AND_QUAD,
	//! The app's layer and a projection layer that is half see-through over the whole view.
	APP_AND_PROJECTION,
	//! The app's layer, a small turned quad layer up and to the right, and a cylinder layer down and to the left.
	APP_AND_SHAPES,
	//! The app's layer and a quad layer of a few pixels in the lower right quarter of the view.
	APP_AND_SMALL_QUAD,
};

const xrt_fov kFov = {-0.7f, 0.7f, 0.7f, -0.7f};

//! An app's projection layer with these flags, without its images.
comp_layer
make_projection_layer(enum xrt_layer_composition_flags flags = (enum xrt_layer_composition_flags)0)
{
	comp_layer l = {};
	l.data.type = XRT_LAYER_PROJECTION;
	l.data.flags = flags;
	for (uint32_t v = 0; v < 2; v++) {
		l.data.proj.v[v].sub.rect.extent.w = (int32_t)kViewSize;
		l.data.proj.v[v].sub.rect.extent.h = (int32_t)kViewSize;
		l.data.proj.v[v].sub.norm_rect = xrt_normalized_rect{0, 0, 1, 1};
		l.data.proj.v[v].fov = kFov;
		l.data.proj.v[v].pose = XRT_POSE_IDENTITY;
	}
	return l;
}

//! A quad layer fixed to the view that covers its left half, and more than its height, without its image.
comp_layer
make_quad_layer()
{
	comp_layer l = {};
	l.data.type = XRT_LAYER_QUAD;
	l.data.flags = (enum xrt_layer_composition_flags)(XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT |
	                                                  XRT_LAYER_COMPOSITION_VIEW_SPACE_BIT);
	l.data.quad.visibility = XRT_LAYER_EYE_VISIBILITY_BOTH;
	l.data.quad.sub.rect.extent.w = (int32_t)kViewSize;
	l.data.quad.sub.rect.extent.h = (int32_t)kViewSize;
	l.data.quad.sub.norm_rect = xrt_normalized_rect{0, 0, 1, 1};
	l.data.quad.pose = XRT_POSE_IDENTITY;
	l.data.quad.pose.position = xrt_vec3{-1.0f, 0.0f, -1.0f};
	l.data.quad.size = xrt_vec2{2.0f, 4.0f};
	return l;
}

//! Everything needed to run the compute renderer's dispatch on a small target.
struct Fixture
{
	vk_bundle vk{};
	bool vk_ok = false;

	xrt_hmd_parts parts{};
	xrt_device xdev{};

	render_shaders shaders{};
	render_resources r{};
	bool resources_ok = false;

	Image app{};
	Image over{};
	Image scratch[2]{};

	VkDeviceMemory dst_mem = VK_NULL_HANDLE;
	VkImage dst_image = VK_NULL_HANDLE;
	VkImageView dst_view = VK_NULL_HANDLE;

	struct comp_swapchain *app_sc = nullptr;
	struct comp_swapchain *over_sc = nullptr;

	render_buffer readback{};

	void
	create_image(uint32_t size, Image *out)
	{
		VkImageCreateInfo info = {};
		info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
		info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
		info.imageType = VK_IMAGE_TYPE_2D;
		info.format = VK_FORMAT_R8G8B8A8_UNORM;
		info.extent = {size, size, 1};
		info.mipLevels = 1;
		info.arrayLayers = 1;
		info.samples = VK_SAMPLE_COUNT_1_BIT;
		info.tiling = VK_IMAGE_TILING_OPTIMAL;
		info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
		             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		REQUIRE(vk.vkCreateImage(vk.device, &info, nullptr, &out->image) == VK_SUCCESS);

		VkMemoryRequirements requirements = {};
		vk.vkGetImageMemoryRequirements(vk.device, out->image, &requirements);
		REQUIRE(vk_alloc_and_bind_image_memory(&vk, out->image, &requirements, nullptr, "tests", &out->mem) ==
		        VK_SUCCESS);

		const VkImageUsageFlags sampled = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		const VkComponentMapping no_alpha = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
		                                     VK_COMPONENT_SWIZZLE_ONE};

		REQUIRE(vk_create_view(&vk, out->image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, kRange,
		                       &out->unorm) == VK_SUCCESS);
		REQUIRE(vk_create_view_usage(&vk, out->image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_SRGB, sampled,
		                             kRange, &out->srgb[0]) == VK_SUCCESS);
		REQUIRE(vk_create_view_swizzle_usage(&vk, out->image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_SRGB,
		                                     sampled, kRange, no_alpha, &out->srgb_no_alpha[0]) == VK_SUCCESS);
	}

	void
	destroy_image(Image *img)
	{
		vk.vkDestroyImageView(vk.device, img->srgb_no_alpha[0], nullptr);
		vk.vkDestroyImageView(vk.device, img->srgb[0], nullptr);
		vk.vkDestroyImageView(vk.device, img->unorm, nullptr);
		vk.vkDestroyImage(vk.device, img->image, nullptr);
		vk.vkFreeMemory(vk.device, img->mem, nullptr);
	}

	static struct comp_swapchain *
	swapchain_of(Image *img)
	{
		// Only the views of the first image are looked at.
		struct comp_swapchain *sc = static_cast<struct comp_swapchain *>(calloc(1, sizeof(struct comp_swapchain)));
		sc->images[0].views.alpha = img->srgb;
		sc->images[0].views.no_alpha = img->srgb_no_alpha;
		sc->images[0].array_size = 1;
		return sc;
	}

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
			parts.distortion.fov[i] = kFov;
		}
		u_distortion_mesh_set_none(&xdev);

		REQUIRE(render_shaders_load(&shaders, &vk));
		resources_ok = render_resources_init(&r, &shaders, &vk, &xdev);
		REQUIRE(resources_ok);
		REQUIRE(render_distortion_images_ensure(&r, &vk, &xdev, false));

		create_image(kViewSize, &app);
		create_image(kViewSize, &over);
		create_image(kViewSize, &scratch[0]);
		create_image(kViewSize, &scratch[1]);
		app_sc = swapchain_of(&app);
		over_sc = swapchain_of(&over);

		// Target, a UNORM storage image like the direct mode targets.
		REQUIRE(vk_create_image_simple(&vk, VkExtent2D{kTargetWidth, kTargetHeight}, VK_FORMAT_R8G8B8A8_UNORM,
		                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &dst_mem,
		                               &dst_image) == VK_SUCCESS);
		REQUIRE(vk_create_view(&vk, dst_image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, kRange,
		                       &dst_view) == VK_SUCCESS);

		REQUIRE(render_buffer_init(&vk, &readback, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		                           (kTargetWidth * kTargetHeight + kViewSize * kViewSize) * sizeof(Pixel)) ==
		        VK_SUCCESS);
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
		vk.vkDestroyImageView(vk.device, dst_view, nullptr);
		vk.vkDestroyImage(vk.device, dst_image, nullptr);
		vk.vkFreeMemory(vk.device, dst_mem, nullptr);
		free(over_sc);
		free(app_sc);
		destroy_image(&scratch[1]);
		destroy_image(&scratch[0]);
		destroy_image(&over);
		destroy_image(&app);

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

	//! Record clearing @p img to a linear colour and an alpha.
	void
	record_clear(VkCommandBuffer cmd, const Image &img, const float linear[3], float alpha)
	{
		vk_cmd_image_barrier_gpu_locked(&vk, cmd, img.image, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
		                                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kRange);

		// The image is UNORM, so the values have to be encoded here.
		VkClearColorValue clear = {};
		for (int c = 0; c < 3; c++) {
			clear.float32[c] = (float)linear_to_srgb_u8(linear[c]) / 255.0f;
		}
		clear.float32[3] = alpha;
		vk.vkCmdClearColorImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &kRange);

		vk_cmd_image_barrier_gpu_locked(&vk, cmd, img.image, VK_ACCESS_TRANSFER_WRITE_BIT,
		                                VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kRange);
	}

	//! The app's projection layer.
	comp_layer
	app_layer() const
	{
		comp_layer l = make_projection_layer();
		l.sc_array[0] = &app_sc->base.base;
		l.sc_array[1] = &app_sc->base.base;
		return l;
	}

	//! A projection layer over the whole view that is blended by its alpha.
	comp_layer
	over_projection_layer() const
	{
		comp_layer l = make_projection_layer(XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT);
		l.sc_array[0] = &over_sc->base.base;
		l.sc_array[1] = &over_sc->base.base;
		return l;
	}

	//! The quad layer over the left half of the view.
	comp_layer
	quad_layer() const
	{
		comp_layer l = make_quad_layer();
		l.sc_array[0] = &over_sc->base.base;
		return l;
	}

	//! A small quad layer up and to the right of the middle of the view, turned around two axes.
	comp_layer
	turned_quad_layer() const
	{
		comp_layer l = quad_layer();
		l.data.quad.pose.position = xrt_vec3{0.4f, 0.4f, -1.0f};
		l.data.quad.size = xrt_vec2{0.5f, 0.3f};

		const xrt_vec3 up = {0, 1, 0};
		const xrt_vec3 forward = {0, 0, -1};
		xrt_quat yaw, roll;
		math_quat_from_angle_vector(0.5f, &up, &yaw);
		math_quat_from_angle_vector(0.35f, &forward, &roll);
		math_quat_rotate(&yaw, &roll, &l.data.quad.pose.orientation);
		return l;
	}

	//! A quad layer of a few pixels in the middle of the lower right quarter of the view.
	comp_layer
	small_quad_layer() const
	{
		comp_layer l = quad_layer();
		const float edge = tanf(kFov.angle_right);
		l.data.quad.pose.position = xrt_vec3{0.5f * edge, -0.5f * edge, -1.0f};
		l.data.quad.size = xrt_vec2{0.3f * edge, 0.3f * edge};
		return l;
	}

	//! A cylinder layer around a point next to the eye, down and to the left of the middle of the view.
	comp_layer
	cylinder_layer() const
	{
		comp_layer l = quad_layer();
		l.data.type = XRT_LAYER_CYLINDER;
		l.data.cylinder = {};
		l.data.cylinder.visibility = XRT_LAYER_EYE_VISIBILITY_BOTH;
		l.data.cylinder.sub.rect.extent.w = (int32_t)kViewSize;
		l.data.cylinder.sub.rect.extent.h = (int32_t)kViewSize;
		l.data.cylinder.sub.norm_rect = xrt_normalized_rect{0, 0, 1, 1};
		l.data.cylinder.pose = XRT_POSE_IDENTITY;
		l.data.cylinder.pose.position = xrt_vec3{-0.35f, -0.3f, 0.1f};
		l.data.cylinder.radius = 1.0f;
		l.data.cylinder.central_angle = 0.5f;
		l.data.cylinder.aspect_ratio = 1.25f;
		return l;
	}

	//! What a frame put on the target, and into the scratch image of the left view.
	struct Result
	{
		enum comp_render_cs_route route;
		std::vector<Pixel> target;
		std::vector<Pixel> scratch;
	};

	/*!
	 * Run a frame through the dispatch. @p fast_path and
	 * @p scratch_wanted (the left eye's scratch image is) are what the
	 * compositor tells it. With
	 * @p force_squash the app's layer has a colour scale of one, which
	 * shows the same and is nothing the distortion does: the frame is
	 * squashed as every frame with more than one layer once was.
	 */
	Result
	run(Frame frame, bool fast_path, bool scratch_wanted, bool timewarp, bool force_squash = false)
	{
		comp_layer layers[3];
		uint32_t count = 0;
		layers[count++] = app_layer();
		if (force_squash) {
			layers[0].data.flags = (enum xrt_layer_composition_flags)(layers[0].data.flags |
			                                                          XRT_LAYER_COMPOSITION_COLOR_BIAS_SCALE);
			layers[0].data.color_scale = xrt_colour_rgba_f32{1.0f, 1.0f, 1.0f, 1.0f};
			layers[0].data.color_bias = xrt_colour_rgba_f32{0.0f, 0.0f, 0.0f, 0.0f};
		}
		if (frame == Frame::APP_AND_QUAD) {
			layers[count++] = quad_layer();
		} else if (frame == Frame::APP_AND_PROJECTION) {
			layers[count++] = over_projection_layer();
		} else if (frame == Frame::APP_AND_SHAPES) {
			layers[count++] = turned_quad_layer();
			layers[count++] = cylinder_layer();
		} else if (frame == Frame::APP_AND_SMALL_QUAD) {
			layers[count++] = small_quad_layer();
		}

		comp_render_dispatch_data d;
		comp_render_initial_init(&d, fast_path, timewarp);
		d.scratch_view_mask = scratch_wanted ? 1 : 0;

		const xrt_pose pose = XRT_POSE_IDENTITY;
		const render_viewport_data scratch_viewport = {0, 0, kViewSize, kViewSize};
		const xrt_normalized_rect whole = {0, 0, 1, 1};
		for (uint32_t v = 0; v < 2; v++) {
			comp_render_cs_add_squash_view(&d, &pose, &pose, &pose, &parts.distortion.fov[v], scratch[v].image,
			                               scratch[v].unorm, &scratch_viewport);
		}
		comp_render_cs_add_target(&d, dst_image, dst_view, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		for (uint32_t v = 0; v < 2; v++) {
			const render_viewport_data viewport = {v * kViewSize, 0, kViewSize, kViewSize};
			comp_render_cs_add_target_view(&d, scratch[v].srgb[0], &whole, &viewport, &viewport);
		}

		Result result;
		result.route = comp_render_cs_get_route(layers, count, &d);

		render_compute rc{};
		REQUIRE(render_compute_init(&rc, &r));
		REQUIRE(render_compute_begin(&rc));

		VkCommandBuffer cmd = r.cmd;
		record_clear(cmd, app, kAppLinear, 1.0f);
		record_clear(cmd, over, kOverLinear, kOverLinear[3]);

		// What a frame that does not squash leaves in the scratch image: something that must not show.
		const float stale[3] = {1.0f, 0.0f, 1.0f};
		record_clear(cmd, scratch[0], stale, 1.0f);
		record_clear(cmd, scratch[1], stale, 1.0f);

		comp_render_cs_dispatch(&rc, layers, count, &d);

		// The target, then the scratch image of the left view behind it.
		vk_cmd_image_barrier_gpu_locked(&vk, cmd, dst_image, VK_ACCESS_SHADER_WRITE_BIT,
		                                VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kRange);
		VkBufferImageCopy region = {};
		region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageExtent = {kTargetWidth, kTargetHeight, 1};
		vk.vkCmdCopyImageToBuffer(cmd, dst_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1,
		                          &region);

		vk_cmd_image_barrier_gpu_locked(&vk, cmd, scratch[0].image, VK_ACCESS_SHADER_WRITE_BIT,
		                                VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kRange);
		region.bufferOffset = kTargetWidth * kTargetHeight * sizeof(Pixel);
		region.imageExtent = {kViewSize, kViewSize, 1};
		vk.vkCmdCopyImageToBuffer(cmd, scratch[0].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1,
		                          &region);

		REQUIRE(render_compute_end(&rc));

		VkSubmitInfo submit = {};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;
		REQUIRE(vk_cmd_submit_locked(&vk, vk.main_queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
		REQUIRE(vk.vkDeviceWaitIdle(vk.device) == VK_SUCCESS);
		render_compute_fini(&rc);

		const Pixel *pixels = static_cast<const Pixel *>(readback.mapped);
		result.target.assign(pixels, pixels + kTargetWidth * kTargetHeight);
		pixels += kTargetWidth * kTargetHeight;
		result.scratch.assign(pixels, pixels + kViewSize * kViewSize);

		return result;
	}
};

Pixel
srgb_pixel(float r, float g, float b)
{
	return Pixel{linear_to_srgb_u8(r), linear_to_srgb_u8(g), linear_to_srgb_u8(b), 255};
}

//! The app's colour, and the other layer blended over it.
Pixel
app_pixel()
{
	return srgb_pixel(kAppLinear[0], kAppLinear[1], kAppLinear[2]);
}

Pixel
blended_pixel()
{
	const float keep = 1.0f - kOverLinear[3];
	return srgb_pixel(kAppLinear[0] * keep + kOverLinear[0], kAppLinear[1] * keep + kOverLinear[1],
	                  kAppLinear[2] * keep + kOverLinear[2]);
}

void
require_near(const Pixel &got, const Pixel &expected, int tolerance)
{
	INFO("got " << (int)got.r << " " << (int)got.g << " " << (int)got.b << ", expected " << (int)expected.r << " "
	            << (int)expected.g << " " << (int)expected.b);
	REQUIRE(std::abs((int)got.r - (int)expected.r) <= tolerance);
	REQUIRE(std::abs((int)got.g - (int)expected.g) <= tolerance);
	REQUIRE(std::abs((int)got.b - (int)expected.b) <= tolerance);
}

/*!
 * Both views of the target: @p left in the columns the quad layer covers,
 * @p right in the others. The two columns in the middle are left out, the
 * edge of the quad runs between them.
 */
void
require_halves(const std::vector<Pixel> &target, const Pixel &left, const Pixel &right, int tolerance)
{
	for (uint32_t y = 0; y < kTargetHeight; y++) {
		for (uint32_t x = 0; x < kTargetWidth; x++) {
			const uint32_t vx = x % kViewSize;
			if (vx == kViewSize / 2 - 1 || vx == kViewSize / 2) {
				continue;
			}
			INFO("x " << x << " y " << y);
			require_near(target[y * kTargetWidth + x], vx < kViewSize / 2 ? left : right, tolerance);
		}
	}
}

} // namespace


TEST_CASE("compute renderer route selection")
{
	// No images are looked at, only what the layers are.
	comp_layer app = make_projection_layer();
	comp_layer quad = make_quad_layer();
	comp_layer cylinder = quad;
	cylinder.data.type = XRT_LAYER_CYLINDER;
	comp_layer equirect = quad;
	equirect.data.type = XRT_LAYER_EQUIRECT2;

	comp_render_dispatch_data d;
	comp_render_initial_init(&d, false, true);

	auto route = [&](std::vector<comp_layer> layers) {
		return comp_render_cs_get_route(layers.data(), (uint32_t)layers.size(), &d);
	};

	SECTION("as before the overlay route")
	{
		CHECK(route({}) == COMP_RENDER_CS_ROUTE_CLEAR);
		CHECK(route({quad}) == COMP_RENDER_CS_ROUTE_SQUASH);

		// An app alone is read by the distortion, also where the caller did not ask for the fast path.
		CHECK(route({app}) == COMP_RENDER_CS_ROUTE_DIRECT);

		d.fast_path = true;
		CHECK(route({app}) == COMP_RENDER_CS_ROUTE_DIRECT);
		// Asked for, but not possible.
		CHECK(route({quad}) == COMP_RENDER_CS_ROUTE_SQUASH);
	}

	SECTION("an app with other layers above it")
	{
		CHECK(route({app, quad}) == COMP_RENDER_CS_ROUTE_OVERLAY);
		CHECK(route({app, quad, cylinder, equirect}) == COMP_RENDER_CS_ROUTE_OVERLAY);

		comp_layer depth = app;
		depth.data.type = XRT_LAYER_PROJECTION_DEPTH;
		depth.data.depth.v[0] = app.data.proj.v[0];
		depth.data.depth.v[1] = app.data.proj.v[1];
		CHECK(route({depth, quad}) == COMP_RENDER_CS_ROUTE_OVERLAY);

		// Unpremultiplied only matters with an alpha that is read.
		comp_layer unpremultiplied = make_projection_layer(XRT_LAYER_COMPOSITION_UNPREMULTIPLIED_ALPHA_BIT);
		CHECK(route({unpremultiplied, quad}) == COMP_RENDER_CS_ROUTE_OVERLAY);
	}

	SECTION("the scratch images are read after the frame")
	{
		// That is no reason to take the app's image to the display another way.
		d.scratch_view_mask = 1;
		CHECK(route({app}) == COMP_RENDER_CS_ROUTE_DIRECT);
		CHECK(route({app, quad}) == COMP_RENDER_CS_ROUTE_OVERLAY);
		CHECK(route({app, app}) == COMP_RENDER_CS_ROUTE_SQUASH);
	}

	SECTION("layers the distortion can not stand in for")
	{
		// More than one projection layer, or the projection layer not at the bottom.
		CHECK(route({app, app}) == COMP_RENDER_CS_ROUTE_SQUASH);
		CHECK(route({app, quad, app}) == COMP_RENDER_CS_ROUTE_SQUASH);
		CHECK(route({quad, app}) == COMP_RENDER_CS_ROUTE_SQUASH);

		comp_layer biased = make_projection_layer(XRT_LAYER_COMPOSITION_COLOR_BIAS_SCALE);
		CHECK(route({biased, quad}) == COMP_RENDER_CS_ROUTE_SQUASH);
		CHECK(route({biased}) == COMP_RENDER_CS_ROUTE_SQUASH);

		comp_layer keyed = app;
		keyed.data.proj.chroma_key.curve = 1.0f;
		CHECK(route({keyed, quad}) == COMP_RENDER_CS_ROUTE_SQUASH);

		comp_layer unpremultiplied =
		    make_projection_layer((enum xrt_layer_composition_flags)(
		        XRT_LAYER_COMPOSITION_UNPREMULTIPLIED_ALPHA_BIT | XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT));
		CHECK(route({unpremultiplied, quad}) == COMP_RENDER_CS_ROUTE_SQUASH);

		comp_layer inset = make_projection_layer(XRT_LAYER_SPLIT_QUAD_VIEW_INSET);
		CHECK(route({inset, quad}) == COMP_RENDER_CS_ROUTE_SQUASH);
	}
}

TEST_CASE("compute renderer routes show the same picture")
{
	Fixture f;
	if (!f.init()) {
		SKIP("Vulkan device unavailable on this runner");
	}

	for (int i = 0; i < 2; i++) {
		const bool timewarp = i != 0;
		INFO("timewarp: " << timewarp);

		// The app alone, on the fast path.
		const Fixture::Result direct = f.run(Frame::APP, true, false, timewarp);
		REQUIRE(direct.route == COMP_RENDER_CS_ROUTE_DIRECT);
		require_halves(direct.target, app_pixel(), app_pixel(), 1);

		// With a quad layer above it: the app's layer stays out of the scratch image.
		const Fixture::Result overlay = f.run(Frame::APP_AND_QUAD, false, false, timewarp);
		REQUIRE(overlay.route == COMP_RENDER_CS_ROUTE_OVERLAY);
		require_halves(overlay.target, blended_pixel(), app_pixel(), 2);
		for (uint32_t y = 0; y < kViewSize; y++) {
			// The quad alone where it is, and where it is not the image is not even written.
			REQUIRE(std::abs((int)overlay.scratch[y * kViewSize].a - 128) <= 1);
			REQUIRE(overlay.scratch[y * kViewSize + kViewSize - 1].a == 255);
			REQUIRE(overlay.scratch[y * kViewSize + kViewSize - 1].g == 0);
		}

		// Where there is no other layer the app's image is what the fast path makes of it, to the bit.
		for (uint32_t y = 0; y < kTargetHeight; y++) {
			for (uint32_t x = 0; x < kTargetWidth; x++) {
				if (x % kViewSize <= kViewSize / 2) {
					continue;
				}
				const Pixel &a = overlay.target[y * kTargetWidth + x];
				const Pixel &b = direct.target[y * kTargetWidth + x];
				REQUIRE(memcmp(&a, &b, sizeof(Pixel)) == 0);
			}
		}

		// An app alone without the fast path, as with a debug window open: still read by the distortion.
		const Fixture::Result alone = f.run(Frame::APP, false, false, timewarp);
		REQUIRE(alone.route == COMP_RENDER_CS_ROUTE_DIRECT);
		REQUIRE(memcmp(alone.target.data(), direct.target.data(), direct.target.size() * sizeof(Pixel)) == 0);

		/*
		 * The same frames when a screenshot or the mirror wants the scratch
		 * image: the display gets what it got, to the bit, and after it
		 * everything is in the scratch image.
		 */
		const Fixture::Result alone_wanted = f.run(Frame::APP, false, true, timewarp);
		REQUIRE(alone_wanted.route == COMP_RENDER_CS_ROUTE_DIRECT);
		REQUIRE(memcmp(alone_wanted.target.data(), direct.target.data(), direct.target.size() * sizeof(Pixel)) == 0);

		const Fixture::Result wanted = f.run(Frame::APP_AND_QUAD, false, true, timewarp);
		REQUIRE(wanted.route == COMP_RENDER_CS_ROUTE_OVERLAY);
		REQUIRE(memcmp(wanted.target.data(), overlay.target.data(), overlay.target.size() * sizeof(Pixel)) == 0);
		for (uint32_t y = 0; y < kViewSize; y++) {
			REQUIRE(alone_wanted.scratch[y * kViewSize + kViewSize - 1].a == 255);
			require_near(alone_wanted.scratch[y * kViewSize + kViewSize - 1], app_pixel(), 1);
			REQUIRE(wanted.scratch[y * kViewSize + kViewSize - 1].a == 255);
			require_near(wanted.scratch[y * kViewSize + kViewSize - 1], app_pixel(), 1);
			require_near(wanted.scratch[y * kViewSize], blended_pixel(), 2);
		}

		// An app layer the distortion can not read by itself: everything is squashed, and shows the same.
		const Fixture::Result squash = f.run(Frame::APP_AND_QUAD, false, false, timewarp, true);
		REQUIRE(squash.route == COMP_RENDER_CS_ROUTE_SQUASH);
		require_halves(squash.target, blended_pixel(), app_pixel(), 2);
		for (uint32_t y = 0; y < kViewSize; y++) {
			REQUIRE(squash.scratch[y * kViewSize + kViewSize - 1].a == 255);
			require_near(squash.scratch[y * kViewSize + kViewSize - 1], app_pixel(), 1);
			require_near(squash.scratch[y * kViewSize], blended_pixel(), 2);
		}

		// The two routes agree on every pixel but the two columns the edge of the quad is in.
		for (size_t k = 0; k < overlay.target.size(); k++) {
			const uint32_t vx = (uint32_t)(k % kTargetWidth) % kViewSize;
			if (vx == kViewSize / 2 - 1 || vx == kViewSize / 2) {
				continue;
			}
			require_near(overlay.target[k], squash.target[k], 2);
		}

		/*
		 * Layers that are small, turned and bent: the distortion only
		 * reads the scratch image where it works out that they can be,
		 * and has to find all of them. Blending is linear, so over an
		 * app image of one colour the two routes agree on the edges of
		 * the layers as well.
		 */
		const Fixture::Result shapes = f.run(Frame::APP_AND_SHAPES, false, false, timewarp);
		const Fixture::Result shapes_squash = f.run(Frame::APP_AND_SHAPES, false, false, timewarp, true);
		REQUIRE(shapes.route == COMP_RENDER_CS_ROUTE_OVERLAY);
		REQUIRE(shapes_squash.route == COMP_RENDER_CS_ROUTE_SQUASH);
		uint32_t shown = 0;
		for (size_t k = 0; k < shapes.target.size(); k++) {
			INFO("x " << k % kTargetWidth << " y " << k / kTargetWidth);
			require_near(shapes.target[k], shapes_squash.target[k], 3);
			shown += memcmp(&shapes.target[k], &direct.target[k], sizeof(Pixel)) != 0 ? 1 : 0;
		}
		// Both layers are there, in both views, and they are not most of the view.
		REQUIRE(shown >= 2 * 12);
		REQUIRE(shown <= 2 * 120);

		/*
		 * With the scratch image wanted there are two squashes in the
		 * frame, the layers above the app's for the display and all
		 * of them for whoever reads the image, and the first must not
		 * get anything of the second. The small quad makes that show:
		 * only its corner of the scratch image is squashed for the
		 * display, and with the wrong corner written the display has
		 * the colour the image is filled with before the frame.
		 */
		const Fixture::Result small = f.run(Frame::APP_AND_SMALL_QUAD, false, false, timewarp);
		const Fixture::Result small_wanted = f.run(Frame::APP_AND_SMALL_QUAD, false, true, timewarp);
		REQUIRE(small.route == COMP_RENDER_CS_ROUTE_OVERLAY);
		REQUIRE(small_wanted.route == COMP_RENDER_CS_ROUTE_OVERLAY);
		// Not written for the display: the upper left corner. Written when wanted: all of it.
		REQUIRE(small.scratch[0].g == 0);
		REQUIRE(small.scratch[0].a == 255);
		require_near(small_wanted.scratch[0], app_pixel(), 1);
		REQUIRE(memcmp(small_wanted.target.data(), small.target.data(), small.target.size() * sizeof(Pixel)) == 0);
		uint32_t small_shown = 0;
		for (size_t k = 0; k < small.target.size(); k++) {
			INFO("x " << k % kTargetWidth << " y " << k / kTargetWidth);
			// The app or the quad over it, never the fill colour.
			REQUIRE(small.target[k].g >= std::min(app_pixel().g, blended_pixel().g) - 2);
			small_shown += memcmp(&small.target[k], &direct.target[k], sizeof(Pixel)) != 0 ? 1 : 0;
		}
		REQUIRE(small_shown >= 2 * 2);

		// Two projection layers are squashed, as they always were.
		const Fixture::Result two = f.run(Frame::APP_AND_PROJECTION, false, false, timewarp);
		REQUIRE(two.route == COMP_RENDER_CS_ROUTE_SQUASH);
		require_halves(two.target, blended_pixel(), blended_pixel(), 2);
	}
}
