// Copyright 2019, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Common direct mode window code.
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */


#include "comp_window_direct.h"

#include "os/os_time.h"

#include "util/u_misc.h"
#include "util/u_time.h"

#include <math.h>


/*!
 * How far (in Hz) a requested refresh rate may be from a mode's refresh rate
 * and still select that mode, lets `90` match a `89.91 Hz` EDID mode.
 */
#define REFRESH_RATE_MATCH_TOLERANCE_HZ (0.5f)


static inline struct vk_bundle *
get_vk(struct comp_target_swapchain *cts)
{
	return &cts->base.c->base.vk;
}

static inline float
mode_refresh_hz(const VkDisplayModePropertiesKHR *props)
{
	return (float)props->parameters.refreshRate / 1000.f;
}

static inline uint32_t
mode_pixels(const VkDisplayModePropertiesKHR *props)
{
	return props->parameters.visibleRegion.width * props->parameters.visibleRegion.height;
}

static inline int64_t
mode_frame_interval_ns(const VkDisplayModePropertiesKHR *props)
{
	// refreshRate is in mHz.
	return (int64_t)(1000. * 1000. * 1000. * 1000. / (double)props->parameters.refreshRate);
}

static int
choose_best_vk_mode_auto(struct comp_target *ct, VkDisplayModePropertiesKHR *mode_properties, int mode_count)
{
	if (mode_count == 1)
		return 0;

	int best_index = 0;

	// First priority: choose mode that maximizes rendered pixels.
	// Second priority: choose mode with highest refresh rate.
	for (int i = 1; i < mode_count; i++) {
		VkDisplayModeParametersKHR *current = &mode_properties[i].parameters;
		VkDisplayModeParametersKHR best = mode_properties[best_index].parameters;

		int best_pixels = best.visibleRegion.width * best.visibleRegion.height;
		int pixels = current->visibleRegion.width * current->visibleRegion.height;
		if (pixels > best_pixels) {
			best_index = i;
		} else if (pixels == best_pixels && current->refreshRate > best.refreshRate) {
			best_index = i;
		}
	}
	VkDisplayModeParametersKHR best = mode_properties[best_index].parameters;
	COMP_DEBUG(ct->c, "Auto choosing Vk direct mode %d: %dx%d@%.2f", best_index, best.visibleRegion.width,
	           best.visibleRegion.height, (float)best.refreshRate / 1000.f);
	return best_index;
}

static void
print_modes(struct comp_target *ct, VkDisplayModePropertiesKHR *mode_properties, int mode_count)
{
	COMP_PRINT_MODE(ct->c, "Available Vk modes for direct mode");
	for (int i = 0; i < mode_count; i++) {
		VkDisplayModePropertiesKHR *props = &mode_properties[i];
		uint32_t width = props->parameters.visibleRegion.width;
		uint32_t height = props->parameters.visibleRegion.height;
		float refresh = mode_refresh_hz(props);

		COMP_PRINT_MODE(ct->c, "| %2d | %dx%d@%.2f", i, width, height, refresh);
	}
	COMP_PRINT_MODE(ct->c, "Listed %d modes", mode_count);
}

/*!
 * Enumerate the modes of @p display and cache them on the target, no-op if
 * they have already been cached. The cached modes are what the runtime
 * refresh rate switching selects from.
 */
static VkResult
cache_display_modes(struct comp_target_swapchain *cts, VkDisplayKHR display)
{
	struct vk_bundle *vk = get_vk(cts);
	struct comp_target *ct = &cts->base;
	VkDisplayModePropertiesKHR *mode_properties = NULL;
	uint32_t mode_count = 0;
	VkResult ret;

	if (cts->direct_modes.modes != NULL) {
		return VK_SUCCESS;
	}

	ret = vk_enumerate_display_mode_properties( //
	    vk,                                     //
	    vk->physical_device,                    //
	    display,                                //
	    &mode_count,                            //
	    &mode_properties);                      //
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c, "vk_enumerate_display_mode_properties: %s", vk_str_result(ret));
		return ret;
	}
	if (mode_count == 0) {
		COMP_ERROR(ct->c, "No Vulkan display modes available");
		free(mode_properties);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	cts->direct_modes.modes = mode_properties;
	cts->direct_modes.mode_count = mode_count;
	cts->direct_modes.current_mode_index = -1;


	/*
	 * Debug information.
	 */

	COMP_INFO(ct->c, "Direct mode: found %u display mode(s) on display 0x%016" PRIx64, mode_count,
	          (uint64_t)display);
	for (uint32_t i = 0; i < mode_count; i++) {
		VkDisplayModePropertiesKHR *props = &mode_properties[i];
		COMP_INFO(ct->c, "Direct mode: mode %2u: %ux%u@%.3f Hz", i, props->parameters.visibleRegion.width,
		          props->parameters.visibleRegion.height, mode_refresh_hz(props));
	}
	print_modes(ct, mode_properties, mode_count);

	return VK_SUCCESS;
}

/*!
 * Find the cached mode that best matches the given refresh rate, returns
 * false if no mode is within @ref REFRESH_RATE_MATCH_TOLERANCE_HZ. Ties on
 * refresh rate are broken by preferring the mode with the most pixels.
 */
static bool
find_mode_for_refresh_rate(struct comp_target_swapchain *cts, float refresh_rate_hz, int32_t *out_index)
{
	int32_t best = -1;
	float best_diff = REFRESH_RATE_MATCH_TOLERANCE_HZ;

	for (uint32_t i = 0; i < cts->direct_modes.mode_count; i++) {
		const VkDisplayModePropertiesKHR *props = &cts->direct_modes.modes[i];
		float diff = fabsf(mode_refresh_hz(props) - refresh_rate_hz);

		if (diff > best_diff) {
			continue;
		}

		// Same rate (within float noise), prefer more pixels.
		if (best >= 0 && fabsf(diff - best_diff) < 0.0005f &&
		    mode_pixels(props) <= mode_pixels(&cts->direct_modes.modes[best])) {
			continue;
		}

		best = (int32_t)i;
		best_diff = diff;
	}

	if (best < 0) {
		return false;
	}

	*out_index = best;
	return true;
}

/*!
 * Select the mode to use at startup from the settings, or automatically.
 */
static int32_t
select_startup_mode(struct comp_target_swapchain *cts)
{
	struct comp_target *ct = &cts->base;
	VkDisplayModePropertiesKHR *modes = cts->direct_modes.modes;
	int mode_count = (int)cts->direct_modes.mode_count;

	int desired_mode = ct->c->settings.desired_mode;
	float desired_hz = ct->c->settings.desired_refresh_rate_hz;

	if (desired_mode >= 0 && desired_mode < mode_count) {
		COMP_INFO(ct->c, "Direct mode: using manually chosen mode %d (XRT_COMPOSITOR_DESIRED_MODE)",
		          desired_mode);
		return desired_mode;
	}

	if (desired_mode >= mode_count) {
		COMP_ERROR(ct->c,
		           "Requested mode index %d, but max is %d. Falling "
		           "back to automatic mode selection",
		           desired_mode, mode_count);
	}

	if (desired_hz > 0.f) {
		int32_t index = -1;
		if (find_mode_for_refresh_rate(cts, desired_hz, &index)) {
			COMP_INFO(ct->c, "Direct mode: using mode %d for requested %.2f Hz (%s)", index, desired_hz,
			          "XRT_COMPOSITOR_DESIRED_REFRESH_RATE");
			return index;
		}
		COMP_ERROR(ct->c,
		           "Requested refresh rate %.2f Hz has no matching mode. Falling back to automatic mode "
		           "selection",
		           desired_hz);
	}

	return choose_best_vk_mode_auto(ct, modes, mode_count);
}

static VkDisplayPlaneAlphaFlagBitsKHR
choose_alpha_mode(VkDisplayPlaneAlphaFlagsKHR flags)
{
	if (flags & VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR) {
		return VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR;
	}
	if (flags & VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR) {
		return VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_BIT_KHR;
	}
	return VK_DISPLAY_PLANE_ALPHA_GLOBAL_BIT_KHR;
}

/*!
 * Tear down the swapchain and surface and create a new surface with the
 * given mode, reverting to the old mode if the new one fails. Only the
 * target side of a mode switch: the caller (compositor) has to drain the
 * renderer before and recreate the target images after.
 */
static xrt_result_t
switch_mode(struct comp_target_swapchain *cts, int32_t new_index)
{
	struct comp_target *ct = &cts->base;
	int32_t old_index = cts->direct_modes.current_mode_index;
	VkDisplayKHR display = cts->display;
	VkResult ret;

	if (display == VK_NULL_HANDLE) {
		COMP_ERROR(ct->c, "Direct mode: can not switch mode, no display acquired");
		return XRT_ERROR_VULKAN;
	}

	const VkDisplayModePropertiesKHR *new_props = &cts->direct_modes.modes[new_index];
	COMP_INFO(ct->c, "Direct mode: switching from mode %d to mode %d (%ux%u@%.3f Hz)", old_index, new_index,
	          new_props->parameters.visibleRegion.width, new_props->parameters.visibleRegion.height,
	          mode_refresh_hz(new_props));

	int64_t start_ns = os_monotonic_get_ns();

	// Keeps display, vblank thread, semaphores and pacer.
	comp_target_swapchain_destroy_images_and_surface(cts);

	int64_t destroyed_ns = os_monotonic_get_ns();
	COMP_INFO(ct->c, "Direct mode: old swapchain and surface destroyed after %.2f ms",
	          time_ns_to_ms_f(destroyed_ns - start_ns));

	ret = comp_window_direct_create_surface_for_mode(cts, display, new_index);
	if (ret == VK_SUCCESS) {
		int64_t created_ns = os_monotonic_get_ns();
		COMP_INFO(ct->c, "Direct mode: new surface created after %.2f ms (create took %.2f ms)",
		          time_ns_to_ms_f(created_ns - start_ns), time_ns_to_ms_f(created_ns - destroyed_ns));

		// New period, start the pacer from a clean state.
		comp_target_swapchain_recreate_pacer(cts);

		return XRT_SUCCESS;
	}

	COMP_ERROR(ct->c, "Direct mode: creating surface for mode %d failed: %s, reverting to mode %d", new_index,
	           vk_str_result(ret), old_index);

	if (old_index < 0) {
		return XRT_ERROR_VULKAN;
	}

	ret = comp_window_direct_create_surface_for_mode(cts, display, old_index);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c,
		           "Direct mode: reverting to mode %d also failed: %s, target left without a surface "
		           "(not ready)",
		           old_index, vk_str_result(ret));
		return XRT_ERROR_VULKAN;
	}

	COMP_WARN(ct->c, "Direct mode: reverted to mode %d", old_index);

	// Period is unchanged but the old swapchain is gone, restart pacing.
	comp_target_swapchain_recreate_pacer(cts);

	return XRT_ERROR_VULKAN;
}


/*
 *
 * Refresh rate member functions.
 *
 */

static xrt_result_t
comp_window_direct_get_refresh_rates(struct comp_target *ct, uint32_t *out_count, float *out_display_refresh_rates_hz)
{
	struct comp_target_swapchain *cts = (struct comp_target_swapchain *)ct;
	uint32_t count = 0;

	for (uint32_t i = 0; i < cts->direct_modes.mode_count; i++) {
		float hz = mode_refresh_hz(&cts->direct_modes.modes[i]);

		// Deduplicate, several resolutions can share a rate.
		bool seen = false;
		for (uint32_t k = 0; k < count; k++) {
			if (fabsf(out_display_refresh_rates_hz[k] - hz) < 0.0005f) {
				seen = true;
				break;
			}
		}
		if (seen) {
			continue;
		}

		if (count >= XRT_MAX_SUPPORTED_REFRESH_RATES) {
			COMP_WARN(ct->c, "Direct mode: more than %u distinct refresh rates, truncating",
			          (uint32_t)XRT_MAX_SUPPORTED_REFRESH_RATES);
			break;
		}

		// Insert sorted ascending.
		uint32_t pos = count;
		while (pos > 0 && out_display_refresh_rates_hz[pos - 1] > hz) {
			out_display_refresh_rates_hz[pos] = out_display_refresh_rates_hz[pos - 1];
			pos--;
		}
		out_display_refresh_rates_hz[pos] = hz;
		count++;
	}

	*out_count = count;

	return count > 0 ? XRT_SUCCESS : XRT_ERROR_VULKAN;
}

static xrt_result_t
comp_window_direct_get_current_refresh_rate(struct comp_target *ct, float *out_display_refresh_rate_hz)
{
	struct comp_target_swapchain *cts = (struct comp_target_swapchain *)ct;
	int32_t index = cts->direct_modes.current_mode_index;

	if (index < 0 || (uint32_t)index >= cts->direct_modes.mode_count) {
		// No surface at the moment, report what the compositor is pacing at.
		*out_display_refresh_rate_hz = (float)(1. / time_ns_to_s(ct->c->frame_interval_ns));
		return XRT_SUCCESS;
	}

	*out_display_refresh_rate_hz = mode_refresh_hz(&cts->direct_modes.modes[index]);

	return XRT_SUCCESS;
}

static xrt_result_t
comp_window_direct_request_refresh_rate(struct comp_target *ct, float display_refresh_rate_hz)
{
	struct comp_target_swapchain *cts = (struct comp_target_swapchain *)ct;
	int32_t new_index = -1;

	if (cts->direct_modes.mode_count == 0) {
		COMP_ERROR(ct->c, "Direct mode: no cached modes, can not switch refresh rate");
		return XRT_ERROR_VULKAN;
	}

	if (!find_mode_for_refresh_rate(cts, display_refresh_rate_hz, &new_index)) {
		COMP_ERROR(ct->c, "Direct mode: no mode within %.1f Hz of requested %.2f Hz",
		           REFRESH_RATE_MATCH_TOLERANCE_HZ, display_refresh_rate_hz);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	if (new_index == cts->direct_modes.current_mode_index) {
		COMP_INFO(ct->c, "Direct mode: already in mode %d (%.3f Hz), nothing to do", new_index,
		          mode_refresh_hz(&cts->direct_modes.modes[new_index]));
		return XRT_SUCCESS;
	}

	return switch_mode(cts, new_index);
}


/*
 *
 * 'Exported' functions.
 *
 */

void
comp_window_direct_set_refresh_rate_fnptrs(struct comp_target_swapchain *cts)
{
	cts->base.get_refresh_rates = comp_window_direct_get_refresh_rates;
	cts->base.get_current_refresh_rate = comp_window_direct_get_current_refresh_rate;
	cts->base.request_refresh_rate = comp_window_direct_request_refresh_rate;
}

VkResult
comp_window_direct_create_surface_for_mode(struct comp_target_swapchain *cts, VkDisplayKHR display, int32_t mode_index)
{
	struct vk_bundle *vk = get_vk(cts);
	struct comp_target *ct = &cts->base;
	VkDisplayPlanePropertiesKHR *plane_properties = NULL;
	uint32_t plane_property_count = 0;
	VkResult ret;

	if (cts->surface.handle != VK_NULL_HANDLE) {
		COMP_ERROR(ct->c, "Direct mode: surface already exists");
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	if (mode_index < 0 || (uint32_t)mode_index >= cts->direct_modes.mode_count) {
		COMP_ERROR(ct->c, "Direct mode: invalid mode index %d (have %u)", mode_index,
		           cts->direct_modes.mode_count);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	const VkDisplayModePropertiesKHR *props = &cts->direct_modes.modes[mode_index];
	VkDisplayModeKHR display_mode = props->displayMode;
	uint32_t mode_width = props->parameters.visibleRegion.width;
	uint32_t mode_height = props->parameters.visibleRegion.height;

	// Get plane properties
	ret = vk_enumerate_physical_display_plane_properties( //
	    vk,                                               //
	    vk->physical_device,                              //
	    &plane_property_count,                            //
	    &plane_properties);                               //
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c, "vk_enumerate_physical_display_plane_properties: %s", vk_str_result(ret));
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	if (plane_property_count == 0) {
		COMP_ERROR(ct->c, "No Vulkan display planes available");
		free(plane_properties);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	// Select the plane.
	//! @todo actually select the plane.
	uint32_t plane_index = 0;
	uint32_t plane_stack_index = plane_properties[plane_index].currentStackIndex;

	free(plane_properties);
	plane_properties = NULL;

	COMP_DEBUG(ct->c, "found display mode %dx%d@%.2f", mode_width, mode_height, mode_refresh_hz(props));

	// We need the capabilities of the selected plane.
	VkDisplayPlaneCapabilitiesKHR plane_caps;
	vk->vkGetDisplayPlaneCapabilitiesKHR(vk->physical_device, display_mode, plane_index, &plane_caps);

	VkDisplaySurfaceCreateInfoKHR surface_info = {
	    .sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR,
	    .pNext = NULL,
	    .flags = 0,
	    .displayMode = display_mode,
	    .planeIndex = plane_index,
	    .planeStackIndex = plane_stack_index,
	    .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
	    .globalAlpha = 1.0,
	    .alphaMode = choose_alpha_mode(plane_caps.supportedAlpha),
	    .imageExtent =
	        {
	            .width = mode_width,
	            .height = mode_height,
	        },
	};

	// This function is called seldom so ok to always print.
	vk_print_display_surface_create_info(vk, &surface_info, U_LOGGING_INFO);

	// Everything decided and logged, do the creation.
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	ret = vk->vkCreateDisplayPlaneSurfaceKHR( //
	    vk->instance,                         //
	    &surface_info,                        //
	    NULL,                                 //
	    &surface);                            //
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c, "vkCreateDisplayPlaneSurfaceKHR: %s", vk_str_result(ret));
		return ret;
	}

	VK_NAME_SURFACE(vk, surface, "comp_target_swapchain direct surface");
	cts->surface.handle = surface;
	cts->direct_modes.current_mode_index = mode_index;

	// Make the swapchain match the mode, see comment in comp_window_direct_create_surface.
	comp_target_swapchain_override_extents(cts, (VkExtent2D){mode_width, mode_height});

	// The compositor paces to the mode's refresh rate.
	int64_t new_frame_interval = mode_frame_interval_ns(props);

	COMP_INFO(ct->c, "Updating compositor frame interval from %" PRIu64 " (%.3f Hz) to %" PRIu64 " (%.3f Hz)",
	          ct->c->frame_interval_ns, 1000. * 1000. * 1000. / (float)ct->c->frame_interval_ns, new_frame_interval,
	          mode_refresh_hz(props));

	ct->c->frame_interval_ns = new_frame_interval;

	return VK_SUCCESS;
}

VkResult
comp_window_direct_create_surface(struct comp_target_swapchain *cts,
                                  VkDisplayKHR display,
                                  uint32_t width,
                                  uint32_t height)
{
	VkResult ret;

	ret = cache_display_modes(cts, display);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(cts->base.c, "Failed to find display mode!");
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	int32_t mode_index = select_startup_mode(cts);
	const VkDisplayModePropertiesKHR *props = &cts->direct_modes.modes[mode_index];
	uint32_t mode_width = props->parameters.visibleRegion.width;
	uint32_t mode_height = props->parameters.visibleRegion.height;

	/*
	 * This fixes a bug on NVIDIA Jetson. Note this isn't so much the NVIDIA
	 * Jetson fault, while the code was working on desktop, Monado did
	 * something wrong. What happned was that Monado would select a mode
	 * with one size, while then creating a VkSurface/VkSwapchain of a
	 * different size. This would work on hardware with scalers/panning
	 * modes. The NVIDIA Jetson apparently doesn't have support for that so
	 * failed when presenting. This patch makes sure that the VkSurface &
	 * VkSwapchain extents match the mode for all direct mode targets.
	 */
	if (mode_width != width || mode_height != height) {
		COMP_INFO(cts->base.c,
		          "Ignoring given extent %dx%d and using %dx%d from mode, bugs could happen otherwise.",
		          width,        //
		          height,       //
		          mode_width,   //
		          mode_height); //
	}

	return comp_window_direct_create_surface_for_mode(cts, display, mode_index);
}

VkResult
comp_window_direct_recreate_surface_after_loss(struct comp_target_swapchain *cts, VkDisplayKHR display)
{
	struct vk_bundle *vk = get_vk(cts);
	struct comp_target *ct = &cts->base;
	VkDisplayModePropertiesKHR *mode_properties = NULL;
	uint32_t mode_count = 0;
	VkResult ret;

	/*
	 * The mode handles belong to the display as it was before it went
	 * away, get them again.
	 */
	comp_compositor_blocking_begin(ct->c, "enumerating display modes");
	ret = vk_enumerate_display_mode_properties( //
	    vk,                                     //
	    vk->physical_device,                    //
	    display,                                //
	    &mode_count,                            //
	    &mode_properties);                      //
	comp_compositor_blocking_end(ct->c);
	if (ret != VK_SUCCESS) {
		COMP_DEBUG(ct->c, "vk_enumerate_display_mode_properties: %s", vk_str_result(ret));
		return ret;
	}
	if (mode_count == 0) {
		// Seen right after a hotplug, before the modes are known.
		COMP_DEBUG(ct->c, "Direct mode: display 0x%016" PRIx64 " has no modes yet", (uint64_t)display);
		free(mode_properties);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	if (mode_count == cts->direct_modes.mode_count) {
		/*
		 * The usual case, same display same modes. The array can be
		 * read from other threads so update it in place.
		 */
		memcpy(cts->direct_modes.modes, mode_properties, sizeof(*mode_properties) * mode_count);
		free(mode_properties);
	} else {
		COMP_WARN(ct->c, "Direct mode: display came back with %u mode(s), had %u", mode_count,
		          cts->direct_modes.mode_count);

		//! @todo Not safe against concurrent readers, and the advertised refresh rates are not updated.
		VkDisplayModePropertiesKHR *old = cts->direct_modes.modes;
		cts->direct_modes.modes = mode_properties;
		cts->direct_modes.mode_count = mode_count;
		free(old);
	}
	cts->direct_modes.current_mode_index = -1;

	// Go back to the mode that was in use, it may have been switched to at runtime.
	int32_t mode_index = -1;
	for (uint32_t i = 0; cts->loss.has_mode && i < cts->direct_modes.mode_count; i++) {
		const VkDisplayModeParametersKHR *p = &cts->direct_modes.modes[i].parameters;
		if (p->visibleRegion.width == cts->loss.mode.visibleRegion.width &&
		    p->visibleRegion.height == cts->loss.mode.visibleRegion.height &&
		    p->refreshRate == cts->loss.mode.refreshRate) {
			mode_index = (int32_t)i;
			break;
		}
	}
	if (mode_index < 0) {
		mode_index = select_startup_mode(cts);
		COMP_WARN(ct->c, "Direct mode: the mode in use before the display was lost is gone, using mode %d",
		          mode_index);
	}

	comp_compositor_blocking_begin(ct->c, "creating the display surface");
	ret = comp_window_direct_create_surface_for_mode(cts, display, mode_index);
	comp_compositor_blocking_end(ct->c);
	if (ret != VK_SUCCESS) {
		return ret;
	}

	// Nothing of the old pacing state applies to the new swapchain.
	comp_target_swapchain_recreate_pacer(cts);

	return VK_SUCCESS;
}

#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT

int
comp_window_direct_connect(struct comp_target_swapchain *cts, Display **dpy)
{
	*dpy = XOpenDisplay(NULL);
	if (*dpy == NULL) {
		COMP_ERROR(cts->base.c, "Could not open X display.");
		return false;
	}
	return true;
}

VkResult
comp_window_direct_acquire_xlib_display(struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display)
{
	struct vk_bundle *vk = get_vk(cts);
	VkResult ret;

	ret = vk->vkAcquireXlibDisplayEXT(vk->physical_device, dpy, display);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(cts->base.c, "vkAcquireXlibDisplayEXT: %s (0x%016" PRIx64 ")", vk_str_result(ret),
		           (uint64_t)display);
	}
	if (ret == VK_ERROR_INITIALIZATION_FAILED) {
		COMP_ERROR(
		    cts->base.c,
		    "If you are using the NVIDIA proprietary driver the above error can be caused by the AllowHMD "
		    "xorg.conf option. Please make sure that AllowHMD is not set (like in '99-HMD.conf' from OpenHMD) "
		    "and that the desktop is not currently extended to this display.");
	}
	return ret;
}

bool
comp_window_direct_init_swapchain(
    struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display, uint32_t width, uint32_t height)
{
	VkResult ret;
	ret = comp_window_direct_acquire_xlib_display(cts, dpy, display);

	if (ret != VK_SUCCESS) {
		return false;
	}

	ret = comp_window_direct_create_surface(cts, display, width, height);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(cts->base.c, "Failed to create surface! '%s'", vk_str_result(ret));
		return false;
	}

	return true;
}

#endif
