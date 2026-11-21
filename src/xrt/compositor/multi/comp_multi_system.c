// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Multi client wrapper compositor.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Korcan Hussein <korcan.hussein@collabora.com>
 * @ingroup comp_multi
 */

#include "xrt/xrt_config_os.h"
#include "xrt/xrt_defines.h"
#include "xrt/xrt_results.h"
#include "xrt/xrt_session.h"

#include "os/os_time.h"
#include "os/os_threading.h"

#include "util/u_var.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_wait.h"
#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_trace_marker.h"
#include "util/u_distortion_mesh.h"
#include "util/u_thread_priority.h"

#include "multi/comp_multi_private.h"
#include "multi/comp_multi_interface.h"

#include <math.h>
#include <stdio.h>
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifdef XRT_GRAPHICS_SYNC_HANDLE_IS_FD
#include <unistd.h>
#endif


/*
 *
 * Render thread.
 *
 */

static void
do_projection_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = layer->xdev;

	// Cast away
	struct xrt_layer_data *data = (struct xrt_layer_data *)&layer->data;

	// Do not need to copy the reference, but should verify the pointers for consistency
	for (uint32_t j = 0; j < data->view_count; j++) {
		if (layer->xscs[j] == NULL) {
			U_LOG_E("Invalid swap chain for projection layer #%u!", i);
			return;
		}
	}

	if (xdev == NULL) {
		U_LOG_E("Invalid xdev for projection layer #%u!", i);
		return;
	}

	xrt_comp_layer_projection(xc, xdev, layer->xscs, data);
}

static void
do_projection_layer_depth(struct xrt_compositor *xc,
                          struct multi_compositor *mc,
                          struct multi_layer_entry *layer,
                          uint32_t i)
{
	struct xrt_device *xdev = layer->xdev;

	struct xrt_swapchain *xsc[XRT_MAX_VIEWS];
	struct xrt_swapchain *d_xsc[XRT_MAX_VIEWS];
	// Cast away
	struct xrt_layer_data *data = (struct xrt_layer_data *)&layer->data;

	for (uint32_t j = 0; j < data->view_count; j++) {
		xsc[j] = layer->xscs[j];
		d_xsc[j] = layer->xscs[j + data->view_count];

		if (xsc[j] == NULL || d_xsc[j] == NULL) {
			U_LOG_E("Invalid swap chain for projection layer #%u!", i);
			return;
		}
	}

	if (xdev == NULL) {
		U_LOG_E("Invalid xdev for projection layer #%u!", i);
		return;
	}


	xrt_comp_layer_projection_depth(xc, xdev, xsc, d_xsc, data);
}

static bool
do_single(struct xrt_compositor *xc,
          struct multi_compositor *mc,
          struct multi_layer_entry *layer,
          uint32_t i,
          const char *name,
          struct xrt_device **out_xdev,
          struct xrt_swapchain **out_xcs,
          struct xrt_layer_data **out_data)
{
	struct xrt_device *xdev = layer->xdev;
	struct xrt_swapchain *xcs = layer->xscs[0];

	if (xcs == NULL) {
		U_LOG_E("Invalid swapchain for layer #%u '%s'!", i, name);
		return false;
	}

	if (xdev == NULL) {
		U_LOG_E("Invalid xdev for layer #%u '%s'!", i, name);
		return false;
	}

	// Cast away
	struct xrt_layer_data *data = (struct xrt_layer_data *)&layer->data;

	*out_xdev = xdev;
	*out_xcs = xcs;
	*out_data = data;

	return true;
}

static void
do_quad_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = NULL;
	struct xrt_swapchain *xcs = NULL;
	struct xrt_layer_data *data = NULL;

	if (!do_single(xc, mc, layer, i, "quad", &xdev, &xcs, &data)) {
		return;
	}

	xrt_comp_layer_quad(xc, xdev, xcs, data);
}

static void
do_cube_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = NULL;
	struct xrt_swapchain *xcs = NULL;
	struct xrt_layer_data *data = NULL;

	if (!do_single(xc, mc, layer, i, "cube", &xdev, &xcs, &data)) {
		return;
	}

	xrt_comp_layer_cube(xc, xdev, xcs, data);
}

static void
do_cylinder_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = NULL;
	struct xrt_swapchain *xcs = NULL;
	struct xrt_layer_data *data = NULL;

	if (!do_single(xc, mc, layer, i, "cylinder", &xdev, &xcs, &data)) {
		return;
	}

	xrt_comp_layer_cylinder(xc, xdev, xcs, data);
}

static void
do_equirect1_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = NULL;
	struct xrt_swapchain *xcs = NULL;
	struct xrt_layer_data *data = NULL;

	if (!do_single(xc, mc, layer, i, "equirect1", &xdev, &xcs, &data)) {
		return;
	}

	xrt_comp_layer_equirect1(xc, xdev, xcs, data);
}

static void
do_equirect2_layer(struct xrt_compositor *xc, struct multi_compositor *mc, struct multi_layer_entry *layer, uint32_t i)
{
	struct xrt_device *xdev = NULL;
	struct xrt_swapchain *xcs = NULL;
	struct xrt_layer_data *data = NULL;

	if (!do_single(xc, mc, layer, i, "equirect2", &xdev, &xcs, &data)) {
		return;
	}

	xrt_comp_layer_equirect2(xc, xdev, xcs, data);
}

static int
overlay_sort_func(const void *a, const void *b)
{
	struct multi_compositor *mc_a = *(struct multi_compositor **)a;
	struct multi_compositor *mc_b = *(struct multi_compositor **)b;

	if (mc_a->state.z_order < mc_b->state.z_order) {
		return -1;
	}

	if (mc_a->state.z_order > mc_b->state.z_order) {
		return 1;
	}

	return 0;
}

static enum xrt_blend_mode
find_active_blend_mode(struct multi_compositor **overlay_sorted_clients, size_t size)
{
	if (overlay_sorted_clients == NULL)
		return XRT_BLEND_MODE_OPAQUE;

	const struct multi_compositor *first_visible = NULL;
	for (size_t k = 0; k < size; ++k) {
		const struct multi_compositor *mc = overlay_sorted_clients[k];
		assert(mc != NULL);

		// if a focused client is found just return, "first_visible" has lower priority and can be ignored.
		if (mc->state.focused) {
			assert(mc->state.visible);
			return mc->delivered.data.env_blend_mode;
		}

		if (first_visible == NULL && mc->state.visible) {
			first_visible = mc;
		}
	}
	if (first_visible != NULL)
		return first_visible->delivered.data.env_blend_mode;
	return XRT_BLEND_MODE_OPAQUE;
}

//! Length of the app frame summary window.
#define FRAME_LOG_WINDOW_NS (60 * (int64_t)U_TIME_1S_IN_NS)

/*!
 * Counts whether an app (not an overlay, those only draw when something
 * changes) had a new frame for this refresh. A refresh without one shows its
 * older frame again, moved only by the compositor's reprojection.
 */
static void
frame_log_count_locked(struct multi_compositor *mc, int64_t display_time_ns)
{
	if (!mc->state.is_base_session) {
		return;
	}

	int64_t frame_id = mc->delivered.data.frame_id;
	if (frame_id == mc->frame_log.last_frame_id) {
		mc->frame_log.reused++;
		mc->frame_log.reuse_run++;
		if (mc->frame_log.reuse_run > mc->frame_log.longest_reuse_run) {
			mc->frame_log.longest_reuse_run = mc->frame_log.reuse_run;
		}
		return;
	}

	mc->frame_log.last_frame_id = frame_id;
	mc->frame_log.new_frames++;
	mc->frame_log.reuse_run = 0;

	// Rendered for an earlier refresh than the one it is shown at.
	if (mc->delivered.data.display_time_ns + U_TIME_HALF_MS_IN_NS < display_time_ns) {
		mc->frame_log.late++;
	}
}

static void
frame_log_summary_locked(struct multi_system_compositor *msc, int64_t now_ns)
{
	if (msc->frame_log_window_start_ns == 0) {
		msc->frame_log_window_start_ns = now_ns;
		return;
	}

	int64_t window_ns = now_ns - msc->frame_log_window_start_ns;
	if (window_ns < FRAME_LOG_WINDOW_NS) {
		return;
	}
	msc->frame_log_window_start_ns = now_ns;

	for (size_t k = 0; k < ARRAY_SIZE(msc->clients); k++) {
		struct multi_compositor *mc = msc->clients[k];
		if (mc == NULL) {
			continue;
		}

		if (mc->frame_log.reused > 0 || mc->frame_log.late > 0) {
			U_LOG_I(
			    "App frames, last %.0f s, client slot %zu: %u new frame(s), %u of them rendered for an "
			    "earlier refresh, %u refresh(es) showed an older frame again (longest run %u)",
			    time_ns_to_s(window_ns), k, mc->frame_log.new_frames, mc->frame_log.late,
			    mc->frame_log.reused, mc->frame_log.longest_reuse_run);
		}

		mc->frame_log.new_frames = 0;
		mc->frame_log.late = 0;
		mc->frame_log.reused = 0;
		mc->frame_log.longest_reuse_run = mc->frame_log.reuse_run;
	}
}

static void
transfer_layers_locked(struct multi_system_compositor *msc, int64_t display_time_ns, int64_t system_frame_id)
{
	COMP_TRACE_MARKER();

	struct xrt_compositor *xc = &msc->xcn->base;

	struct multi_compositor *array[MULTI_MAX_CLIENTS] = {0};

	// To mark latching.
	int64_t now_ns = os_monotonic_get_ns();

	size_t count = 0;
	for (size_t k = 0; k < ARRAY_SIZE(array); k++) {
		struct multi_compositor *mc = msc->clients[k];

		// Array can be empty
		if (mc == NULL) {
			continue;
		}

		// Even if it's not shown, make sure that frames are delivered.
		multi_compositor_deliver_any_frames(mc, display_time_ns);

		// None of the data in this slot is valid, don't check access it.
		if (!mc->delivered.active) {
			continue;
		}

		// The client isn't visible, do not submit it's layers.
		if (!mc->state.visible) {
			// Need to drop delivered frame as it shouldn't be reused.
			multi_compositor_retire_delivered_locked(mc, now_ns);
			continue;
		}

		// Just in case.
		if (!mc->state.session_active) {
			U_LOG_W("Session is visible but not active.");

			// Need to drop delivered frame as it shouldn't be reused.
			multi_compositor_retire_delivered_locked(mc, now_ns);
			continue;
		}

		// The list_and_timing_lock is held when callign this function.
		multi_compositor_latch_frame_locked(mc, now_ns, system_frame_id);
		frame_log_count_locked(mc, display_time_ns);

		array[count++] = msc->clients[k];
	}

	frame_log_summary_locked(msc, now_ns);

	// Sort the stack array
	qsort(array, count, sizeof(struct multi_compositor *), overlay_sort_func);

	// Find base compositor using multiple criteria
	struct multi_compositor *base_comp = NULL;
	for (size_t k = 0; k < count; k++) {
		struct multi_compositor *mc = array[k];
		if (mc->state.is_base_session && // Explicit flag
		    mc->state.visible &&         // Must be visible
		    mc->state.session_active &&  // Must be active
		    mc->delivered.active) {      // Must have valid data
			base_comp = mc;
			break;
		}
	}

	bool chroma_key_enabled = msc->chroma_key.curve > 0.f;

	if (chroma_key_enabled && base_comp != NULL) {
		base_comp->delivered.data.env_blend_mode = XRT_BLEND_MODE_ALPHA_BLEND;

		for (uint32_t i = 0; i < base_comp->delivered.layer_count; i++) {
			struct multi_layer_entry *layer = &base_comp->delivered.layers[i];

			if (layer->data.type == XRT_LAYER_PROJECTION) {
				layer->data.proj.chroma_key.hsv_min = msc->chroma_key.hsv_min;
				layer->data.proj.chroma_key.hsv_max = msc->chroma_key.hsv_max;
				layer->data.proj.chroma_key.curve = msc->chroma_key.curve;
				layer->data.proj.chroma_key.despill = msc->chroma_key.despill;
			} else if (layer->data.type == XRT_LAYER_PROJECTION_DEPTH) {
				layer->data.depth.chroma_key.hsv_min = msc->chroma_key.hsv_min;
				layer->data.depth.chroma_key.hsv_max = msc->chroma_key.hsv_max;
				layer->data.depth.chroma_key.curve = msc->chroma_key.curve;
				layer->data.depth.chroma_key.despill = msc->chroma_key.despill;
			}
		}
	}

	// find first (ordered by bottom to top) active client to retrieve xrt_layer_frame_data
	const enum xrt_blend_mode blend_mode = find_active_blend_mode(array, count);

	const struct xrt_layer_frame_data data = {
	    .frame_id = system_frame_id,
	    .display_time_ns = display_time_ns,
	    .env_blend_mode = blend_mode,
	};
	xrt_comp_layer_begin(xc, &data);

	// Copy all active layers.
	for (size_t k = 0; k < count; k++) {
		struct multi_compositor *mc = array[k];
		assert(mc != NULL);

		for (uint32_t i = 0; i < mc->delivered.layer_count; i++) {
			struct multi_layer_entry *layer = &mc->delivered.layers[i];

			switch (layer->data.type) {
			case XRT_LAYER_PROJECTION: do_projection_layer(xc, mc, layer, i); break;
			case XRT_LAYER_PROJECTION_DEPTH: do_projection_layer_depth(xc, mc, layer, i); break;
			case XRT_LAYER_QUAD: do_quad_layer(xc, mc, layer, i); break;
			case XRT_LAYER_CUBE: do_cube_layer(xc, mc, layer, i); break;
			case XRT_LAYER_CYLINDER: do_cylinder_layer(xc, mc, layer, i); break;
			case XRT_LAYER_EQUIRECT1: do_equirect1_layer(xc, mc, layer, i); break;
			case XRT_LAYER_EQUIRECT2: do_equirect2_layer(xc, mc, layer, i); break;
			default: U_LOG_E("Unhandled layer type '%i'!", layer->data.type); break;
			}
		}
	}
}

static void
broadcast_timings_to_clients(struct multi_system_compositor *msc, int64_t predicted_display_time_ns)
{
	COMP_TRACE_MARKER();

	os_mutex_lock(&msc->list_and_timing_lock);

	for (size_t i = 0; i < ARRAY_SIZE(msc->clients); i++) {
		struct multi_compositor *mc = msc->clients[i];
		if (mc == NULL) {
			continue;
		}

		os_mutex_lock(&mc->slot_lock);
		mc->slot_next_frame_display = predicted_display_time_ns;
		os_mutex_unlock(&mc->slot_lock);
	}

	os_mutex_unlock(&msc->list_and_timing_lock);
}

static void
broadcast_timings_to_pacers(struct multi_system_compositor *msc,
                            int64_t predicted_display_time_ns,
                            int64_t predicted_display_period_ns,
                            int64_t diff_ns)
{
	COMP_TRACE_MARKER();

	os_mutex_lock(&msc->list_and_timing_lock);

	for (size_t i = 0; i < ARRAY_SIZE(msc->clients); i++) {
		struct multi_compositor *mc = msc->clients[i];
		if (mc == NULL) {
			continue;
		}

		u_pa_info(                       //
		    mc->upa,                     //
		    predicted_display_time_ns,   //
		    predicted_display_period_ns, //
		    diff_ns);                    //

		os_mutex_lock(&mc->slot_lock);
		mc->slot_next_frame_display = predicted_display_time_ns;
		os_mutex_unlock(&mc->slot_lock);
	}

	msc->last_timings.predicted_display_time_ns = predicted_display_time_ns;
	msc->last_timings.predicted_display_period_ns = predicted_display_period_ns;
	msc->last_timings.diff_ns = diff_ns;

	os_mutex_unlock(&msc->list_and_timing_lock);
}

static void
wait_frame(struct os_precise_sleeper *sleeper, struct xrt_compositor *xc, int64_t frame_id, int64_t wake_up_time_ns)
{
	COMP_TRACE_MARKER();

	// Wait until the given wake up time.
	u_wait_until(sleeper, wake_up_time_ns);

	int64_t now_ns = os_monotonic_get_ns();

	// Signal that we woke up.
	xrt_comp_mark_frame(xc, frame_id, XRT_COMPOSITOR_FRAME_POINT_WOKE, now_ns);
}

static void
update_session_state_locked(struct multi_system_compositor *msc)
{
	struct xrt_compositor *xc = &msc->xcn->base;

	//! @todo Make this not be hardcoded.
	const struct xrt_begin_session_info begin_session_info = {
	    .view_type = XRT_VIEW_TYPE_STEREO,
	    .ext_hand_tracking_enabled = false,
	    .ext_hand_tracking_data_source_enabled = false,
	    .ext_eye_gaze_interaction_enabled = false,
	    .ext_hand_interaction_enabled = false,
	    .htc_facial_tracking_enabled = false,
	    .fb_body_tracking_enabled = false,
	    .fb_face_tracking2_enabled = false,
	    .meta_body_tracking_full_body_enabled = false,
	    .meta_body_tracking_calibration_enabled = false,
	    .meta_body_tracking_fidelity_enabled = false,
	    .android_face_tracking_enabled = false,
	};

	switch (msc->sessions.state) {
	case MULTI_SYSTEM_STATE_INIT_WARM_START:
		// Produce at least one frame on init.
		if (xrt_comp_begin_session(xc, &begin_session_info) == XRT_SUCCESS) {
			msc->sessions.state = MULTI_SYSTEM_STATE_STOPPING;
			U_LOG_I("Doing warm start, %u active app session(s).", (uint32_t)msc->sessions.active_count);
		} else {
			msc->sessions.state = MULTI_SYSTEM_STATE_STOPPED;
			U_LOG_E(
			    "Native compositor failed to begin session on warm start; will retry once a "
			    "client actually connects.");
		}
		break;

	case MULTI_SYSTEM_STATE_STOPPED:
		if (msc->sessions.active_count == 0) {
			break;
		}

		if (xrt_comp_begin_session(xc, &begin_session_info) == XRT_SUCCESS) {
			msc->sessions.state = MULTI_SYSTEM_STATE_RUNNING;
			U_LOG_I("Started native session, %u active app session(s).",
			        (uint32_t)msc->sessions.active_count);
		} else {
			U_LOG_E(
			    "Native compositor failed to begin session, %u active app session(s) still "
			    "waiting.",
			    (uint32_t)msc->sessions.active_count);
		}
		break;

	case MULTI_SYSTEM_STATE_RUNNING:
		if (msc->sessions.active_count > 0) {
			break;
		}

		msc->sessions.state = MULTI_SYSTEM_STATE_STOPPING;
		U_LOG_D("Stopping native session, %u active app session(s).", (uint32_t)msc->sessions.active_count);
		break;

	case MULTI_SYSTEM_STATE_STOPPING:
		// Just in case
		if (msc->sessions.active_count > 0) {
			msc->sessions.state = MULTI_SYSTEM_STATE_RUNNING;
			U_LOG_D("Restarting native session, %u active app session(s).",
			        (uint32_t)msc->sessions.active_count);
			break;
		}

		msc->sessions.state = MULTI_SYSTEM_STATE_STOPPED;
		xrt_comp_end_session(xc);
		U_LOG_I("Stopped native session, %u active app session(s).", (uint32_t)msc->sessions.active_count);
		break;

	case MULTI_SYSTEM_STATE_INVALID:
	default:
		U_LOG_E("Got invalid state %u", msc->sessions.state);
		msc->sessions.state = MULTI_SYSTEM_STATE_STOPPING;
		assert(false);
	}
}

/*
 *
 * Display refresh rate switching, render thread side.
 *
 */

//! How long a client thread waits for the render thread to service a request.
#define REFRESH_REQUEST_TIMEOUT_NS (3 * (int64_t)U_TIME_1S_IN_NS)

//! Granularity of the (lock free) wait in the client thread.
#define REFRESH_REQUEST_POLL_NS ((int64_t)U_TIME_1MS_IN_NS)

static bool
refresh_rate_supported(struct multi_system_compositor *msc, float hz)
{
	const struct xrt_system_compositor_info *info = &msc->base.info;

	for (uint32_t i = 0; i < info->refresh_rate_count; i++) {
		// Same tolerance as the OpenXR layer: two decimals.
		if ((int)(info->refresh_rates_hz[i] * 100.0f) == (int)(hz * 100.0f)) {
			return true;
		}
	}

	return false;
}

static void
notify_display_refresh_changed_all(struct multi_system_compositor *msc, float from_hz, float to_hz)
{
	os_mutex_lock(&msc->list_and_timing_lock);

	for (size_t i = 0; i < ARRAY_SIZE(msc->clients); i++) {
		struct multi_compositor *mc = msc->clients[i];
		if (mc == NULL) {
			continue;
		}

		union xrt_session_event xse = XRT_STRUCT_INIT;
		xse.type = XRT_SESSION_EVENT_DISPLAY_REFRESH_RATE_CHANGE;
		xse.display.from_display_refresh_rate_hz = from_hz;
		xse.display.to_display_refresh_rate_hz = to_hz;

		xrt_result_t xret = multi_compositor_push_event(mc, &xse);
		if (xret != XRT_SUCCESS) {
			U_LOG_W("Failed to push refresh rate change event to client %u", (uint32_t)i);
		}
	}

	os_mutex_unlock(&msc->list_and_timing_lock);
}

/*!
 * Called by the render thread between frames (msc->oth must not be held):
 * performs a posted refresh rate request on the native compositor and wakes
 * the requester. Returns true if a request was serviced.
 */
static bool
service_refresh_request(struct multi_system_compositor *msc)
{
	struct xrt_compositor *xc = &msc->xcn->base;

	os_mutex_lock(&msc->refresh.lock);
	if (!msc->refresh.pending) {
		os_mutex_unlock(&msc->refresh.lock);
		return false;
	}
	float requested_hz = msc->refresh.requested_hz;
	float from_hz = msc->refresh.current_hz;
	msc->refresh.pending = false;
	msc->refresh.in_flight = true;
	os_mutex_unlock(&msc->refresh.lock);

	U_LOG_I("Servicing display refresh rate request: %.3f Hz -> %.3f Hz (state %u, %u active session(s))",
	        from_hz, requested_hz, msc->sessions.state, (uint32_t)msc->sessions.active_count);

	int64_t start_ns = os_monotonic_get_ns();

	// The actual switch, may take a while (swapchain and surface recreate).
	xrt_result_t xret = XRT_ERROR_NOT_IMPLEMENTED;
	if (xc->request_display_refresh_rate != NULL) {
		xret = xrt_comp_request_display_refresh_rate(xc, requested_hz);
	}

	float to_hz = from_hz;
	if (xc->get_display_refresh_rate != NULL) {
		xrt_comp_get_display_refresh_rate(xc, &to_hz);
	}

	os_mutex_lock(&msc->refresh.lock);
	msc->refresh.current_hz = to_hz;
	msc->refresh.result = xret;
	msc->refresh.in_flight = false;
	msc->refresh.serial++;
	os_mutex_unlock(&msc->refresh.lock);

	if (xret == XRT_SUCCESS) {
		U_LOG_I("Display refresh rate request done in %.2f ms, now %.3f Hz",
		        time_ns_to_ms_f(os_monotonic_get_ns() - start_ns), to_hz);
	} else {
		U_LOG_E("Display refresh rate request for %.3f Hz failed (%d) after %.2f ms, now %.3f Hz", requested_hz,
		        xret, time_ns_to_ms_f(os_monotonic_get_ns() - start_ns), to_hz);
	}

	// Even a failed/reverted switch recreated the swapchain, only tell apps if the rate changed.
	if (fabsf(to_hz - from_hz) >= 0.01f) {
		notify_display_refresh_changed_all(msc, from_hz, to_hz);
	}

	return true;
}

/*!
 * Turns a rate typed into the debug GUI into a posted request, render thread.
 */
static void
check_debug_refresh_request(struct multi_system_compositor *msc)
{
	float hz = msc->refresh.debug_request_hz;
	if (hz <= 0.f) {
		return;
	}
	msc->refresh.debug_request_hz = 0.f;

	os_mutex_lock(&msc->refresh.lock);
	bool busy = msc->refresh.pending || msc->refresh.in_flight;
	if (!busy) {
		msc->refresh.pending = true;
		msc->refresh.requested_hz = hz;
	}
	os_mutex_unlock(&msc->refresh.lock);

	if (busy) {
		U_LOG_W("Debug refresh rate request for %.2f Hz ignored, a request is already pending", hz);
		return;
	}

	U_LOG_I("Debug GUI requested %.2f Hz", hz);
}

static inline bool
refresh_request_pending(struct multi_system_compositor *msc)
{
	os_mutex_lock(&msc->refresh.lock);
	bool pending = msc->refresh.pending;
	os_mutex_unlock(&msc->refresh.lock);
	return pending;
}

static int
multi_main_loop(struct multi_system_compositor *msc)
{
	U_TRACE_SET_THREAD_NAME("Multi Client Module");
	os_thread_name_self("Multi Client Module");

	// Try to raise priority of this thread.
	u_try_to_set_realtime_priority_on_thread(U_LOGGING_INFO, "Multi Client Module");

	struct xrt_compositor *xc = &msc->xcn->base;

	// For wait frame.
	struct os_precise_sleeper sleeper = {0};
	os_precise_sleeper_init(&sleeper);

	// Protect the thread state and the sessions state.
	os_thread_helper_lock(&msc->oth);

	while (os_thread_helper_is_running_locked(&msc->oth)) {

		// Updates msc->sessions.active depending on active client sessions.
		update_session_state_locked(msc);

		if (msc->sessions.state == MULTI_SYSTEM_STATE_STOPPED) {
			/*
			 * No session: refresh rate requests still need to be
			 * serviced (monado-ctl before an app starts), do it
			 * without holding the thread lock, the requester
			 * signals oth to wake us up.
			 */
			if (refresh_request_pending(msc)) {
				os_thread_helper_unlock(&msc->oth);
				service_refresh_request(msc);
				os_thread_helper_lock(&msc->oth);
				continue;
			}

			// Sleep and wait to be signaled.
			os_thread_helper_wait_locked(&msc->oth);

			// Loop back to running and session check.
			continue;
		}

		// Unlock the thread after the checks has been done.
		os_thread_helper_unlock(&msc->oth);

		int64_t frame_id = -1;
		int64_t wake_up_time_ns = 0;
		int64_t predicted_gpu_time_ns = 0;
		int64_t predicted_display_time_ns = 0;
		int64_t predicted_display_period_ns = 0;

		// Get the information for the next frame.
		xrt_comp_predict_frame(            //
		    xc,                            //
		    &frame_id,                     //
		    &wake_up_time_ns,              //
		    &predicted_gpu_time_ns,        //
		    &predicted_display_time_ns,    //
		    &predicted_display_period_ns); //

		// Do this as soon as we have the new display time.
		broadcast_timings_to_clients(msc, predicted_display_time_ns);

		// Now we can wait.
		wait_frame(&sleeper, xc, frame_id, wake_up_time_ns);

		int64_t now_ns = os_monotonic_get_ns();
		int64_t diff_ns = predicted_display_time_ns - now_ns;

		// Now we know the diff, broadcast to pacers.
		broadcast_timings_to_pacers(msc, predicted_display_time_ns, predicted_display_period_ns, diff_ns);

		xrt_comp_begin_frame(xc, frame_id);

		// Make sure that the clients doesn't go away while we transfer layers.
		os_mutex_lock(&msc->list_and_timing_lock);
		transfer_layers_locked(msc, predicted_display_time_ns, frame_id);
		os_mutex_unlock(&msc->list_and_timing_lock);

		xrt_comp_layer_commit(xc, XRT_GRAPHICS_SYNC_HANDLE_INVALID);

		/*
		 * Between frames: no frame is waited or being rendered on the
		 * native compositor, so this is the safe point to recreate the
		 * target for a refresh rate change.
		 */
		check_debug_refresh_request(msc);
		service_refresh_request(msc);

		// Re-lock the thread for check in while statement.
		os_thread_helper_lock(&msc->oth);
	}

	// Clean up the sessions state.
	switch (msc->sessions.state) {
	case MULTI_SYSTEM_STATE_RUNNING:
	case MULTI_SYSTEM_STATE_STOPPING:
		U_LOG_I("Stopped native session, shutting down.");
		xrt_comp_end_session(xc);
		break;
	case MULTI_SYSTEM_STATE_STOPPED: U_LOG_I("Already stopped, nothing to clean up."); break;
	case MULTI_SYSTEM_STATE_INIT_WARM_START:
		U_LOG_I("Cleaning up from warm start state.");
		xrt_comp_end_session(xc);
		break;
	case MULTI_SYSTEM_STATE_INVALID:
		U_LOG_W("Cleaning up from invalid state.");
		// Best effort cleanup
		xrt_comp_end_session(xc);
		break;
	default: U_LOG_E("Unknown session state during cleanup: %d", msc->sessions.state); assert(false);
	}

	os_thread_helper_unlock(&msc->oth);

	os_precise_sleeper_deinit(&sleeper);

	return 0;
}

static void *
thread_func(void *ptr)
{
	return (void *)(intptr_t)multi_main_loop((struct multi_system_compositor *)ptr);
}


/*
 *
 * System multi compositor functions.
 *
 */

static xrt_result_t
system_compositor_set_state(
    struct xrt_system_compositor *xsc, struct xrt_compositor *xc, bool visible, bool focused, int64_t timestamp_ns)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	//! @todo Locking?
	if (mc->state.visible != visible || mc->state.focused != focused) {
		mc->state.visible = visible;
		mc->state.focused = focused;

		union xrt_session_event xse = XRT_STRUCT_INIT;
		xse.type = XRT_SESSION_EVENT_STATE_CHANGE;
		xse.state.visible = visible;
		xse.state.focused = focused;
		xse.state.timestamp_ns = timestamp_ns;

		return multi_compositor_push_event(mc, &xse);
	}

	return XRT_SUCCESS;
}

static xrt_result_t
system_compositor_set_z_order(struct xrt_system_compositor *xsc, struct xrt_compositor *xc, int64_t z_order)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	//! @todo Locking?
	mc->state.z_order = z_order;

	return XRT_SUCCESS;
}

static xrt_result_t
system_compositor_set_base_chroma_key_params(struct xrt_system_compositor *xsc,
                                             struct xrt_colour_hsv_f32 hsv_min,
                                             struct xrt_colour_hsv_f32 hsv_max,
                                             float curve,
                                             float despill)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	os_mutex_lock(&msc->list_and_timing_lock);
	msc->chroma_key.hsv_min = hsv_min;
	msc->chroma_key.hsv_max = hsv_max;
	msc->chroma_key.curve = curve;
	msc->chroma_key.despill = despill;
	os_mutex_unlock(&msc->list_and_timing_lock);

	return XRT_SUCCESS;
}

static xrt_result_t
system_compositor_set_main_app_visibility(struct xrt_system_compositor *xsc, struct xrt_compositor *xc, bool visible)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	mc->state.is_base_session = visible;

	union xrt_session_event xse = XRT_STRUCT_INIT;
	xse.type = XRT_SESSION_EVENT_OVERLAY_CHANGE;
	xse.overlay.visible = visible;

	return multi_compositor_push_event(mc, &xse);
}

static xrt_result_t
system_compositor_notify_loss_pending(struct xrt_system_compositor *xsc,
                                      struct xrt_compositor *xc,
                                      int64_t loss_time_ns)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	union xrt_session_event xse = XRT_STRUCT_INIT;
	xse.type = XRT_SESSION_EVENT_LOSS_PENDING;
	xse.loss_pending.loss_time_ns = loss_time_ns;

	return multi_compositor_push_event(mc, &xse);
}

static xrt_result_t
system_compositor_notify_lost(struct xrt_system_compositor *xsc, struct xrt_compositor *xc)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	union xrt_session_event xse = XRT_STRUCT_INIT;
	xse.type = XRT_SESSION_EVENT_LOST;

	return multi_compositor_push_event(mc, &xse);
}

static xrt_result_t
system_compositor_notify_display_refresh_changed(struct xrt_system_compositor *xsc,
                                                 struct xrt_compositor *xc,
                                                 float from_display_refresh_rate_hz,
                                                 float to_display_refresh_rate_hz)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	union xrt_session_event xse = XRT_STRUCT_INIT;
	xse.type = XRT_SESSION_EVENT_DISPLAY_REFRESH_RATE_CHANGE;
	xse.display.from_display_refresh_rate_hz = from_display_refresh_rate_hz;
	xse.display.to_display_refresh_rate_hz = to_display_refresh_rate_hz;

	return multi_compositor_push_event(mc, &xse);
}

static xrt_result_t
system_compositor_session_get_running_state(struct xrt_system_compositor *xsc,
                                            struct xrt_compositor *xc,
                                            struct xrt_compositor_session_running_state *out_running_state)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	(*out_running_state) = (struct xrt_compositor_session_running_state){
	    .running = mc->state.session_active,
	    .active_view_type = mc->state.session_view_type,
	};

	return XRT_SUCCESS;
}


static xrt_result_t
system_compositor_set_frame_divisor(struct xrt_system_compositor *xsc,
                                    struct xrt_compositor *xc,
                                    uint32_t frame_divisor)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);
	(void)msc;

	// The pacer setter is thread safe, the caller makes sure mc stays alive.
	u_pa_set_frame_divisor(mc->upa, frame_divisor);

	return XRT_SUCCESS;
}

static xrt_result_t
system_compositor_get_frame_stats(struct xrt_system_compositor *xsc,
                                  struct xrt_compositor *xc,
                                  struct xrt_compositor_frame_stats *out_stats)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);
	struct multi_compositor *mc = multi_compositor(xc);

	struct u_pacing_app_stats stats = {0};

	// The pacer is only touched with this lock held, the caller makes sure mc stays alive.
	os_mutex_lock(&msc->list_and_timing_lock);
	bool got = u_pa_get_stats(mc->upa, &stats);
	os_mutex_unlock(&msc->list_and_timing_lock);

	if (!got) {
		return XRT_ERROR_MULTI_SESSION_NOT_IMPLEMENTED;
	}

	*out_stats = (struct xrt_compositor_frame_stats){
	    .frame_count = stats.frame_count,
	    .display_period_ns = stats.display_period_ns,
	    .frame_divisor = stats.frame_divisor,
	};

	return XRT_SUCCESS;
}


/*
 *
 * System compositor functions.
 *
 */

static xrt_result_t
system_compositor_create_native_compositor(struct xrt_system_compositor *xsc,
                                           const struct xrt_session_info *xsi,
                                           struct xrt_session_event_sink *xses,
                                           struct xrt_compositor_native **out_xcn)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return multi_compositor_create(msc, xsi, xses, out_xcn);
}

static xrt_result_t
system_compositor_get_view_config(struct xrt_system_compositor *xsc,
                                  enum xrt_view_type view_type,
                                  struct xrt_view_config *out_view_config)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return msc->get_view_config_callback(msc->xcn, view_type, out_view_config);
}

static xrt_result_t
system_compositor_get_display_refresh_rate(struct xrt_system_compositor *xsc, float *out_display_refresh_rate_hz)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return multi_system_compositor_get_display_refresh_rate(msc, out_display_refresh_rate_hz);
}

static xrt_result_t
system_compositor_request_display_refresh_rate(struct xrt_system_compositor *xsc, float display_refresh_rate_hz)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return multi_system_compositor_request_display_refresh_rate(msc, display_refresh_rate_hz);
}

/*
 * The native compositor's colour gain functions only store or copy a value
 * under their own lock (picked up by the render thread every frame), so unlike
 * the refresh rate they are safe to call straight from client/IPC threads.
 */

static xrt_result_t
system_compositor_set_display_color_gain(struct xrt_system_compositor *xsc, const struct xrt_colour_rgb_f32 *gain)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return xrt_comp_set_display_color_gain(&msc->xcn->base, gain);
}

static xrt_result_t
system_compositor_get_display_color_gain(struct xrt_system_compositor *xsc, struct xrt_colour_rgb_f32 *out_gain)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return xrt_comp_get_display_color_gain(&msc->xcn->base, out_gain);
}

// Only asks the driver, safe from any thread like the colour gain above.
static xrt_result_t
system_compositor_get_gpu_memory_info(struct xrt_system_compositor *xsc, struct xrt_gpu_memory_info *out_info)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return xrt_comp_get_gpu_memory_info(&msc->xcn->base, out_info);
}

// Only stores or reads a value the render thread picks up every frame.
static xrt_result_t
system_compositor_set_supersample_filter(struct xrt_system_compositor *xsc, bool enabled)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return xrt_comp_set_supersample_filter(&msc->xcn->base, enabled);
}

static xrt_result_t
system_compositor_get_supersample_filter(struct xrt_system_compositor *xsc, bool *out_enabled)
{
	struct multi_system_compositor *msc = multi_system_compositor(xsc);

	return xrt_comp_get_supersample_filter(&msc->xcn->base, out_enabled);
}

static void
system_compositor_node_break_apart(struct xrt_system_node *node)
{
	struct multi_system_compositor *msc = container_of(node, struct multi_system_compositor, node);

	// Stop the render thread while sibling nodes remain alive.
	os_thread_helper_stop_and_wait(&msc->oth);
}

static void
system_compositor_node_destroy(struct xrt_system_node *node)
{
	struct multi_system_compositor *msc = container_of(node, struct multi_system_compositor, node);

	u_var_remove_root(msc);

	// Destroy the render thread helper (already stopped in break_apart).
	os_thread_helper_destroy(&msc->oth);

	u_paf_destroy(&msc->upaf);

	xrt_comp_native_destroy(&msc->xcn);

	os_mutex_destroy(&msc->list_and_timing_lock);
	os_mutex_destroy(&msc->refresh.lock);

	free(msc);
}


/*
 *
 * 'Exported' functions.
 *
 */

void
multi_system_compositor_update_session_status(struct multi_system_compositor *msc, bool active)
{
	os_thread_helper_lock(&msc->oth);

	if (active) {
		assert(msc->sessions.active_count < UINT32_MAX);
		msc->sessions.active_count++;

		// If the thread is sleeping wake it up.
		os_thread_helper_signal_locked(&msc->oth);
	} else {
		assert(msc->sessions.active_count > 0);
		msc->sessions.active_count--;
	}

	os_thread_helper_unlock(&msc->oth);
}

xrt_result_t
multi_system_compositor_get_display_refresh_rate(struct multi_system_compositor *msc,
                                                 float *out_display_refresh_rate_hz)
{
	os_mutex_lock(&msc->refresh.lock);
	*out_display_refresh_rate_hz = msc->refresh.current_hz;
	os_mutex_unlock(&msc->refresh.lock);

	return XRT_SUCCESS;
}

xrt_result_t
multi_system_compositor_request_display_refresh_rate(struct multi_system_compositor *msc,
                                                     float display_refresh_rate_hz)
{
	if (!refresh_rate_supported(msc, display_refresh_rate_hz)) {
		U_LOG_E("Requested display refresh rate %.2f Hz is not one of the %u supported rate(s)",
		        display_refresh_rate_hz, msc->base.info.refresh_rate_count);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	int64_t deadline_ns = os_monotonic_get_ns() + REFRESH_REQUEST_TIMEOUT_NS;


	/*
	 * Post: one request at a time, wait for any other to finish first.
	 */

	os_mutex_lock(&msc->refresh.lock);
	while (msc->refresh.pending || msc->refresh.in_flight) {
		os_mutex_unlock(&msc->refresh.lock);
		if (os_monotonic_get_ns() > deadline_ns) {
			U_LOG_E("Timed out waiting for a previous display refresh rate request");
			return XRT_TIMEOUT;
		}
		os_nanosleep(REFRESH_REQUEST_POLL_NS);
		os_mutex_lock(&msc->refresh.lock);
	}

	uint64_t want_serial = msc->refresh.serial + 1;
	msc->refresh.pending = true;
	msc->refresh.requested_hz = display_refresh_rate_hz;
	os_mutex_unlock(&msc->refresh.lock);

	U_LOG_I("Posted display refresh rate request for %.3f Hz", display_refresh_rate_hz);

	// Wake the render thread if it is sleeping because no session is running.
	os_thread_helper_lock(&msc->oth);
	os_thread_helper_signal_locked(&msc->oth);
	os_thread_helper_unlock(&msc->oth);


	/*
	 * Wait for the render thread to service it.
	 */

	while (true) {
		os_mutex_lock(&msc->refresh.lock);
		bool done = msc->refresh.serial >= want_serial;
		xrt_result_t xret = msc->refresh.result;
		os_mutex_unlock(&msc->refresh.lock);

		if (done) {
			return xret;
		}

		if (os_monotonic_get_ns() > deadline_ns) {
			U_LOG_E("Timed out waiting for the display refresh rate request for %.3f Hz to be serviced, "
			        "it may still happen later",
			        display_refresh_rate_hz);
			return XRT_TIMEOUT;
		}

		os_nanosleep(REFRESH_REQUEST_POLL_NS);
	}
}

xrt_result_t
comp_multi_create_system_compositor(struct xrt_system_context *xsctx,
                                    struct xrt_compositor_native *xcn,
                                    struct u_pacing_app_factory *upaf,
                                    comp_multi_view_config_callback_func_t get_view_config_callback,
                                    const struct xrt_system_compositor_info *xsci,
                                    bool do_warm_start,
                                    struct xrt_system_compositor **out_xsysc)
{
	struct multi_system_compositor *msc = U_TYPED_CALLOC(struct multi_system_compositor);
	msc->base.create_native_compositor = system_compositor_create_native_compositor;
	msc->base.get_view_config = system_compositor_get_view_config;
	msc->node.break_apart = system_compositor_node_break_apart;
	msc->node.destroy = system_compositor_node_destroy;
	msc->xmcc.set_state = system_compositor_set_state;
	msc->xmcc.set_z_order = system_compositor_set_z_order;
	msc->xmcc.set_base_chroma_key_params = system_compositor_set_base_chroma_key_params;
	msc->xmcc.set_main_app_visibility = system_compositor_set_main_app_visibility;
	msc->xmcc.notify_loss_pending = system_compositor_notify_loss_pending;
	msc->xmcc.notify_lost = system_compositor_notify_lost;
	msc->xmcc.notify_display_refresh_changed = system_compositor_notify_display_refresh_changed;
	msc->xmcc.session_get_running_state = system_compositor_session_get_running_state;
	msc->base.get_display_refresh_rate = system_compositor_get_display_refresh_rate;
	msc->base.request_display_refresh_rate = system_compositor_request_display_refresh_rate;
	msc->base.set_display_color_gain = system_compositor_set_display_color_gain;
	msc->base.get_display_color_gain = system_compositor_get_display_color_gain;
	msc->base.get_gpu_memory_info = system_compositor_get_gpu_memory_info;
	msc->base.set_supersample_filter = system_compositor_set_supersample_filter;
	msc->base.get_supersample_filter = system_compositor_get_supersample_filter;
	msc->xmcc.set_frame_divisor = system_compositor_set_frame_divisor;
	msc->xmcc.get_frame_stats = system_compositor_get_frame_stats;
	msc->base.xmcc = &msc->xmcc;
	msc->base.info = *xsci;
	msc->upaf = upaf;
	msc->xcn = xcn;
	msc->sessions.active_count = 0;
	msc->sessions.state = do_warm_start ? MULTI_SYSTEM_STATE_INIT_WARM_START : MULTI_SYSTEM_STATE_STOPPED;
	msc->get_view_config_callback = get_view_config_callback;

	os_mutex_init(&msc->list_and_timing_lock);
	os_mutex_init(&msc->refresh.lock);

	// Render thread not started yet, safe to ask the native compositor directly.
	if (xcn->base.get_display_refresh_rate != NULL) {
		xrt_comp_get_display_refresh_rate(&xcn->base, &msc->refresh.current_hz);
	}
	U_LOG_I("Display refresh rate at start: %.3f Hz (%u supported)", msc->refresh.current_hz,
	        xsci->refresh_rate_count);

	u_var_add_root(msc, "Multi Client Module", true);
	u_var_add_ro_f32(msc, &msc->refresh.current_hz, "Display refresh rate (Hz)");
	u_var_add_f32(msc, &msc->refresh.debug_request_hz, "Debug: request refresh rate (Hz, 0 = none)");

	//! @todo Make the clients not go from IDLE to READY before we have completed a first frame.
	// Make sure there is at least some sort of valid frame data here.
	msc->last_timings.predicted_display_time_ns = os_monotonic_get_ns();   // As good as any time.
	msc->last_timings.predicted_display_period_ns = U_TIME_1MS_IN_NS * 16; // Just a wild guess.
	msc->last_timings.diff_ns = U_TIME_1MS_IN_NS * 5;                      // Make sure it's not zero at least.

	xrt_result_t xret = XRT_SUCCESS;

	int ret = os_thread_helper_init(&msc->oth);
	if (ret < 0) {
		xret = XRT_ERROR_THREADING_INIT_FAILURE;
		goto err_mutex;
	}

	xret = xrt_system_context_node_add(xsctx, &msc->node);
	U_LOG_CHK_WITH_GOTO(u_log_get_global_level(), xret, "xrt_system_context_node_add", err_oth);

	os_thread_helper_start(&msc->oth, thread_func, msc);

	*out_xsysc = &msc->base;

	return XRT_SUCCESS;

err_oth:
	os_thread_helper_destroy(&msc->oth);
err_mutex:
	os_mutex_destroy(&msc->list_and_timing_lock);
	free(msc);

	return xret;
}
