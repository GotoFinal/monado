// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main compositor written using Vulkan header.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @ingroup comp_main
 */

#pragma once

#include "xrt/xrt_gfx_vk.h"
#include "xrt/xrt_config_build.h"

#include "util/u_threading.h"
#include "util/u_index_fifo.h"
#include "util/u_logging.h"
#include "util/u_frame_times_widget.h"
#include "util/comp_base.h"
#include "util/comp_sync.h"
#include "util/comp_scratch.h"
#include "util/comp_swapchain.h"
#include "util/comp_high_level_scratch.h"

#include "render/render_interface.h"

#include "main/comp_target.h"
#include "main/comp_window.h"
#include "main/comp_settings.h"
#include "main/comp_renderer.h"

struct comp_window_peek;
struct comp_target_factory;

#ifdef __cplusplus
extern "C" {
#endif


/*
 *
 * Defines
 *
 */

// clang-format off
#define COMP_INSTANCE_EXTENSIONS_COMMON                         \
	VK_EXT_DEBUG_REPORT_EXTENSION_NAME,                     \
	VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME,      \
	VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,     \
	VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,  \
	VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, \
	VK_KHR_SURFACE_EXTENSION_NAME
// clang-format on


/*
 *
 * Structs
 *
 */

/*!
 * Tracking frame state.
 */
struct comp_frame
{
	int64_t id;
	uint64_t predicted_display_time_ns;
	uint64_t desired_present_time_ns;
	uint64_t present_slop_ns;

	//! When the frame was predicted, for the frame timing log.
	int64_t predict_ns;

	//! When the pacer wanted the compositor to wake up for this frame.
	int64_t wake_up_time_ns;

	//! When the compositor woke up for this frame, 0 if not marked.
	int64_t woke_ns;
};

/*!
 * Main compositor struct tying everything in the compositor together.
 *
 *
 * This ultimately implements @ref xrt_compositor_native but does so by
 * extending @ref comp_base. Yes, it looks like a little bit of "code reuse
 * through inheritance," but it is useful here to avoid lots of boilerplate
 * due to the use of C.
 *
 * @ingroup comp_main
 * @extends comp_base
 */
struct comp_compositor
{
	struct comp_base base;

	//! The active view configurations, protected by @ref view_config_lock after init.
	struct xrt_view_config view_configs[XRT_MAX_COMPOSITOR_VIEW_CONFIGS_COUNT];
	//! The amount of view configs
	uint32_t view_config_count;

	/*!
	 * Protects @ref view_configs: they are read from client (IPC) threads
	 * through @ref xrt_system_compositor::get_view_config and updated by
	 * the render thread on a display mode switch.
	 */
	struct os_mutex view_config_lock;

	//! The settings.
	struct comp_settings settings;

	/*!
	 * The current display colour gain (white point tint), seeded from
	 * @ref comp_settings::color_gain. Set from IPC threads through
	 * @ref xrt_compositor::set_display_color_gain and read by the render
	 * thread once per frame, so it is protected by @p mutex which is only
	 * ever held for the copy.
	 */
	struct
	{
		struct os_mutex mutex;
		struct xrt_colour_rgb_f32 value;
	} color_gain;

	//! The device we are displaying to.
	struct xrt_device *xdev;

	//! Vulkan shaders that the compositor (renderer) uses.
	struct render_shaders shaders;

	//! Vulkan resources that the compositor (renderer) uses.
	struct render_resources nr;

	//! The selected target factory that we create our target from.
	const struct comp_target_factory *target_factory;

	//! The target we are displaying to.
	struct comp_target *target;

	//! Renderer helper.
	struct comp_renderer *r;

	//! Duration of a frame at current refresh rate.
	int64_t frame_interval_ns;

	//! Timestamp of last-rendered (immersive) frame.
	int64_t last_frame_time_ns;

	// Extents of one view, in pixels.
	VkExtent2D view_extents;

	//! Are we mirroring any of the views to the debug gui? If so, turn off the fast path.
	bool mirroring_to_debug_gui;

	//! On screen window to display the content of the HMD.
	struct comp_window_peek *peek;

	/*!
	 * @brief Data exclusive to the begin_frame/end_frame for computing an
	 * estimate of the app's needs.
	 */
	struct
	{
		int64_t last_begin;
		int64_t last_end;
	} app_profiling;

	struct u_frame_times_widget compositor_frame_times;

	struct
	{
		struct comp_frame waited;
		struct comp_frame rendering;
	} frame;

	// Scratch images for the renderer.
	struct chl_scratch scratch;

	struct
	{
		//! Temporarily disable ATW
		bool atw_off;

		//! Should the fast path be disabled.
		bool disable_fast_path;

		/*!
		 * The views a debug window shows, a bit for each: their
		 * scratch images are filled with the whole picture of every
		 * frame. Set by that window, zero when it shows none.
		 */
		uint32_t mirror_view_mask;
	} debug;

	//! If true, part of the compositor startup will be delayed until a session is started
	bool deferred_surface;

	/*!
	 * Names the possibly blocking call (into the Vulkan driver) that the
	 * render thread is in right now, so that the watchdog thread can put
	 * a stall into the log: a thread stuck in the driver leaves no other
	 * trace. See @ref comp_compositor_blocking_begin.
	 */
	struct
	{
		//! Watchdog thread, its lock protects the fields below.
		struct os_thread_helper oth;

		//! Has the watchdog thread been started.
		bool started;

		//! String literal naming the call, NULL when not in one.
		const char *what;

		//! When the call started.
		int64_t since_ns;

		//! When the watchdog reports this call the next time.
		int64_t next_report_ns;
	} stall;

	/*!
	 * State of recovering from the target losing its display (direct
	 * mode display unplugged), only touched by the render thread.
	 */
	struct
	{
		//! The target has given up its display, we are waiting for it to return.
		bool waiting;

		//! When the display was found lost.
		int64_t lost_ns;

		//! When to try to get the display back the next time.
		int64_t next_try_ns;

		//! How many times we have tried so far.
		uint32_t tries;
	} display_loss;
};


/*
 *
 * Functions and helpers.
 *
 */

/*!
 * Convenience function to convert an xrt_compositor to a comp_compositor.
 *
 * @private @memberof comp_compositor
 */
static inline struct comp_compositor *
comp_compositor(struct xrt_compositor *xc)
{
	return (struct comp_compositor *)xc;
}

/*!
 * Get the current display colour gain, safe to call from any thread.
 *
 * @private @memberof comp_compositor
 */
static inline struct xrt_colour_rgb_f32
comp_compositor_get_color_gain(struct comp_compositor *c)
{
	os_mutex_lock(&c->color_gain.mutex);
	struct xrt_colour_rgb_f32 gain = c->color_gain.value;
	os_mutex_unlock(&c->color_gain.mutex);

	return gain;
}

/*!
 * Mark that the calling thread is about to make a call that can block for a
 * long time (waiting on the display or the GPU in the Vulkan driver). If the
 * call does not return the watchdog thread logs where the compositor is stuck.
 * Only one such call is tracked at a time: use from the render thread, or from
 * the thread tearing down the compositor once the render thread has stopped.
 *
 * @param what String literal naming the call.
 *
 * @private @memberof comp_compositor
 */
void
comp_compositor_blocking_begin(struct comp_compositor *c, const char *what);

/*!
 * The call marked with @ref comp_compositor_blocking_begin has returned.
 *
 * @private @memberof comp_compositor
 */
void
comp_compositor_blocking_end(struct comp_compositor *c);

/*!
 * Helper define for printing Vulkan errors.
 *
 * @relates comp_compositor
 */
#define CVK_ERROR(C, FUNC, MSG, RET) COMP_ERROR(C, FUNC ": %s\n\t" MSG, vk_str_result(RET));

/*!
 * Spew level logging.
 *
 * @relates comp_compositor
 */
#define COMP_SPEW(c, ...) U_LOG_IFL_T(c->settings.log_level, __VA_ARGS__);

/*!
 * Debug level logging.
 *
 * @relates comp_compositor
 */
#define COMP_DEBUG(c, ...) U_LOG_IFL_D(c->settings.log_level, __VA_ARGS__);

/*!
 * Info level logging.
 *
 * @relates comp_compositor
 */
#define COMP_INFO(c, ...) U_LOG_IFL_I(c->settings.log_level, __VA_ARGS__);

/*!
 * Warn level logging.
 *
 * @relates comp_compositor
 */
#define COMP_WARN(c, ...) U_LOG_IFL_W(c->settings.log_level, __VA_ARGS__);

/*!
 * Error level logging.
 *
 * @relates comp_compositor
 */
#define COMP_ERROR(c, ...) U_LOG_IFL_E(c->settings.log_level, __VA_ARGS__);

/*!
 * Mode printing.
 *
 * @relates comp_compositor
 */
#define COMP_PRINT_MODE(c, ...)                                                                                        \
	if (c->settings.print_modes) {                                                                                 \
		U_LOG_I(__VA_ARGS__);                                                                                  \
	}


#ifdef __cplusplus
}
#endif
