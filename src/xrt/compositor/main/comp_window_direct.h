// Copyright 2019, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Common direct mode window code header.
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */

#pragma once

#include "main/comp_window.h"

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * Enumerate (and cache on the target) the modes of @p display, select the
 * startup mode from the settings or automatically and create the surface for
 * it, see @ref comp_window_direct_create_surface_for_mode.
 */
VkResult
comp_window_direct_create_surface(struct comp_target_swapchain *cts,
                                  VkDisplayKHR display,
                                  uint32_t width,
                                  uint32_t height);

/*!
 * Create the @p VkSurfaceKHR for one of the cached modes (index into
 * @ref comp_target_swapchain::direct_modes), overriding the target extents to
 * the mode size and updating the compositor's frame interval to the mode's
 * refresh rate. The target must not already have a surface.
 */
VkResult
comp_window_direct_create_surface_for_mode(struct comp_target_swapchain *cts, VkDisplayKHR display, int32_t mode_index);

/*!
 * Create the surface again on a display that was lost and has been acquired
 * again: enumerates the display's modes anew (the cached mode handles are from
 * before the loss) and creates the surface for the mode that was in use when
 * the display was given up with @ref comp_target_swapchain_release_lost_display.
 * The target must not have a surface.
 */
VkResult
comp_window_direct_recreate_surface_after_loss(struct comp_target_swapchain *cts, VkDisplayKHR display);

/*!
 * Set the @ref comp_target refresh rate functions (get_refresh_rates,
 * get_current_refresh_rate and request_refresh_rate) to the direct mode
 * implementations, which switch between the cached display modes at runtime.
 * Call from the creation function of direct mode targets that create their
 * surface with @ref comp_window_direct_create_surface.
 */
void
comp_window_direct_set_refresh_rate_fnptrs(struct comp_target_swapchain *cts);

#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT

int
comp_window_direct_connect(struct comp_target_swapchain *cts, Display **dpy);

VkResult
comp_window_direct_acquire_xlib_display(struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display);

bool
comp_window_direct_init_swapchain(
    struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display, uint32_t width, uint32_t height);

#endif


#ifdef __cplusplus
}
#endif
