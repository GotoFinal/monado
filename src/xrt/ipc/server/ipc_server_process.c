// Copyright 2020-2024, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Server process functions.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Korcan Hussein <korcan.hussein@collabora.com>
 * @ingroup ipc_server
 */

#include "xrt/xrt_device.h"
#include "xrt/xrt_results.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_instance.h"
#include "xrt/xrt_compositor.h"
#include "xrt/xrt_config_have.h"
#include "xrt/xrt_config_os.h"

#include "os/os_time.h"
#include "util/u_device.h"
#include "util/u_var.h"
#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_trace_marker.h"
#include "util/u_verify.h"
#include "util/u_process.h"
#include "util/u_debug_gui.h"
#include "util/u_pretty_print.h"
#include "util/u_pacing.h"
#include "util/u_gpu_load.h"

#include "math/m_api.h"

#include "util/u_git_tag.h"

#include "shared/ipc_protocol.h"
#include "shared/ipc_shmem.h"
#include "shared/ipc_utils.h"
#include "server/ipc_server.h"
#include "server/ipc_server_objects.h"
#include "server/ipc_server_interface.h"
#include "server/ipc_server_thread_shutdown.h"

#include <stdlib.h>
#include <stdbool.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <limits.h>
#include <math.h>

#if defined(XRT_OS_WINDOWS)
#include <timeapi.h>
#endif


/*
 *
 * Defines and helpers.
 *
 */

DEBUG_GET_ONCE_BOOL_OPTION(exit_when_idle, "IPC_EXIT_WHEN_IDLE", false)
DEBUG_GET_ONCE_NUM_OPTION(exit_when_idle_delay_ms, "IPC_EXIT_WHEN_IDLE_DELAY_MS", 5000)
DEBUG_GET_ONCE_LOG_OPTION(ipc_log, "IPC_LOG", U_LOGGING_INFO)
/*
 * How long the clients that were asked to exit get to disconnect on shutdown.
 * Envision's stop button sends SIGTERM and then SIGKILL two seconds later, and
 * the teardown after the clients takes about half a second: a longer wait gets
 * the service killed before it has released the devices and the display.
 */
DEBUG_GET_ONCE_NUM_OPTION(shutdown_client_wait_ms, "IPC_SHUTDOWN_CLIENT_WAIT_MS", 1000)
/*
 * Turn the controllers and trackers off when the service exits, as SteamVR does
 * by default ("Turn off controllers when SteamVR exits").
 */
DEBUG_GET_ONCE_BOOL_OPTION(power_off_on_exit, "IPC_POWER_OFF_ON_EXIT", true)
DEBUG_GET_ONCE_FLOAT_OPTION(app_view_scale_percent, "XRT_COMPOSITOR_APP_VIEW_SCALE_PERCENT", 100.0f)
DEBUG_GET_ONCE_NUM_OPTION(app_frame_divisor, "U_PACING_APP_FRAME_DIVISOR", 1)
DEBUG_GET_ONCE_FLOAT_OPTION(view_scale_dip_percent, "IPC_VIEW_SCALE_DIP_PERCENT", 6.25f)
DEBUG_GET_ONCE_BOOL_OPTION(view_scale_vram_guard, "IPC_VIEW_SCALE_VRAM_GUARD", true)
DEBUG_GET_ONCE_BOOL_OPTION(view_scale_dip_always, "IPC_VIEW_SCALE_DIP_ALWAYS", false)

/*
 * Range of the default render scale. As in SteamVR it is a percentage of the
 * pixel count of the system recommended view size, so each side of a view is
 * scaled by its square root: 150% is 1.22 times the width and the height.
 */
#define IPC_VIEW_SCALE_MIN_PERCENT (10.0f)
#define IPC_VIEW_SCALE_MAX_PERCENT (500.0f)

/*
 * Carrying out a change of the default view scale, see view_scale_change_run.
 */

//! A request is carried out once no new one came in for this long.
#define IPC_VIEW_SCALE_DEBOUNCE_NS ((int64_t)250 * U_TIME_1MS_IN_NS)
//! How often the worker looks at the GPU memory and for new requests.
#define IPC_VIEW_SCALE_POLL_NS ((int64_t)25 * U_TIME_1MS_IN_NS)
//! Without free memory rising by @ref IPC_VIEW_SCALE_REACTION_BYTES in this time the apps don't follow size changes.
#define IPC_VIEW_SCALE_REACTION_NS ((int64_t)600 * U_TIME_1MS_IN_NS)
//! The apps are done freeing memory when it has not risen for this long.
#define IPC_VIEW_SCALE_SETTLE_NS ((int64_t)200 * U_TIME_1MS_IN_NS)
//! Shortest stay at the low resolution: VRChat frees its render targets about 300 ms after the new size.
#define IPC_VIEW_SCALE_DIP_MIN_NS ((int64_t)450 * U_TIME_1MS_IN_NS)
//! Longest stay at the low resolution.
#define IPC_VIEW_SCALE_DIP_MAX_NS ((int64_t)2500 * U_TIME_1MS_IN_NS)
//! Stay at the low resolution when the GPU memory can't be read.
#define IPC_VIEW_SCALE_DIP_BLIND_NS ((int64_t)700 * U_TIME_1MS_IN_NS)
//! How long after a change the resulting memory use is logged.
#define IPC_VIEW_SCALE_REPORT_NS ((int64_t)1500 * U_TIME_1MS_IN_NS)
#define IPC_VIEW_SCALE_REACTION_BYTES (64ull * 1024 * 1024)
#define IPC_VIEW_SCALE_GROWTH_BYTES (16ull * 1024 * 1024)
//! Less freed memory than this is not enough to estimate anything from.
#define IPC_VIEW_SCALE_MIN_MEASURE_BYTES (256ull * 1024 * 1024)
//! GPU memory left alone by the estimate.
#define IPC_VIEW_SCALE_RESERVE_BYTES (1024ull * 1024 * 1024)
//! Apps were seen to need up to a third more per pixel at a larger size than at a smaller one.
#define IPC_VIEW_SCALE_ESTIMATE_FACTOR (1.5)
//! What the apps are taken to need per 100% of scale before anything was measured: VRChat with 8x MSAA took 5.4 GiB.
#define IPC_VIEW_SCALE_UNMEASURED_BYTES_PER_UNIT (6.0 * 1024.0 * 1024.0 * 1024.0)
//! A change of less than this much of the scale says too little about the memory per unit of scale.
#define IPC_VIEW_SCALE_MIN_MEASURE_UNITS (0.1)

static void *
view_scale_change_thread(void *ptr);

//! How often dynamic resolution looks at the frames of the app.
#define IPC_DYNRES_TICK_NS ((int64_t)500 * U_TIME_1MS_IN_NS)

static void *
dynres_thread(void *ptr);

/*
 * "XRT_NO_STDIN" option disables stdin and prevents monado-service from terminating.
 * This could be useful for situations where there is no proper or in a non-interactive shell.
 * Two example scenarios are:
 *    * IDE terminals,
 *    * Some scripting environments where monado-service is spawned in the background
 */
DEBUG_GET_ONCE_BOOL_OPTION(no_stdin, "XRT_NO_STDIN", false)


/*
 *
 * Idev functions.
 *
 */

static int32_t
find_xdev_index(struct ipc_server *s, struct xrt_device *xdev)
{
	if (xdev == NULL) {
		return -1;
	}

	for (int32_t i = 0; i < XRT_SYSTEM_MAX_DEVICES; i++) {
		if (s->xsysd->static_xdevs[i] == xdev) {
			return i;
		}
	}

	IPC_WARN(s, "Could not find index for xdev: '%s'", xdev->str);

	return -1;
}


/*
 *
 * Static functions.
 *
 */

/*!
 * @todo These banners name the Monado service and its tools, which is wrong for other services built on the IPC
 * server. The name of the service needs to be passed in.
 */
XRT_MAYBE_UNUSED static void
print_linux_end_user_failed_information(enum u_logging_level log_level)
{
	struct u_pp_sink_stack_only sink;
	u_pp_delegate_t dg = u_pp_sink_stack_only_init(&sink);

	// Print Newline
#define PN() u_pp(dg, "\n")
	// Print Newline, Hash, Space
#define PNH() u_pp(dg, "\n#")
	// Print Newline, Hash, Space
#define PNHS(...) u_pp(dg, "\n# "__VA_ARGS__)
	// Print Newline, 80 Hashes
#define PN80H()                                                                                                        \
	do {                                                                                                           \
		PN();                                                                                                  \
		for (uint32_t i = 0; i < 8; i++) {                                                                     \
			u_pp(dg, "##########");                                                                        \
		}                                                                                                      \
	} while (false)

	PN80H();
	PNHS("                                                                             #");
	PNHS("                 The Monado service has failed to start.                     #");
	PNHS("                                                                             #");
	PNHS("If you want to report please upload the logs of the service as a text file.  #");
	PNHS("You can also capture the output the monado-cli info command to provide more  #");
	PNHS("information about your system, that will help diagnosing your problem. The   #");
	PNHS("below commands is how you best capture the information from the commands.    #");
	PNHS("                                                                             #");
	PNHS("    monado-cli info 2>&1 | tee info.txt                                      #");
	PNHS("    monado-service 2>&1 | tee logs.txt                                       #");
	PNHS("                                                                             #");
	PN80H();

	U_LOG_IFL_I(log_level, "%s", sink.buffer);
}

XRT_MAYBE_UNUSED static void
print_linux_end_user_started_information(enum u_logging_level log_level)
{
	struct u_pp_sink_stack_only sink;
	u_pp_delegate_t dg = u_pp_sink_stack_only_init(&sink);


	PN80H();
	PNHS("                                                                             #");
	PNHS("                       The Monado service has started.                       #");
	PNHS("                                                                             #");
	PN80H();

#undef PN
#undef PNH
#undef PNHS
#undef PN80H

	U_LOG_IFL_I(log_level, "%s", sink.buffer);
}

static void
teardown_all(struct ipc_server *s)
{
	u_var_remove_root(s);

	// Use the clients and the system compositor, and the first one the second.
	os_thread_helper_destroy(&s->dynres.oth);
	s->dynres.started = false;
	os_thread_helper_destroy(&s->view_scale_change.oth);
	s->view_scale_change.started = false;

	// Client threads reference the resources destroyed below; wait them out first.
	ipc_server_stop_and_join_client_threads(s);

	s->xsysc = NULL;
	s->xso = NULL;
	s->xsysd = NULL;
	xrt_system_destroy(&s->xsys);

	xrt_instance_destroy(&s->xinst);

	ipc_server_mainloop_deinit(&s->ml);

	u_process_destroy(s->process);

	ipc_server_settings_fini(&s->settings);

	// Destroyed last.
	os_mutex_destroy(&s->global_state.lock);
}

XRT_CHECK_RESULT static xrt_result_t
init_shm_and_instance_state(struct ipc_server *s, volatile struct ipc_client_state *ics)
{
	const size_t size = sizeof(struct ipc_shared_memory);
	xrt_shmem_handle_t handle;

	xrt_result_t xret = ipc_shmem_create(size, &handle, (void **)&s->isms[ics->server_thread_index]);
	IPC_CHK_AND_RET(s, xret, "ipc_shmem_create");

	// we have a filehandle, we will pass this to our client
	ics->ism_handle = handle;

	// Convenience
	struct ipc_shared_memory *ism = s->isms[ics->server_thread_index];

	// Clients expect git version info and timestamp available upon connect.
	snprintf(ism->u_git_tag, IPC_VERSION_NAME_LEN, "%s", u_git_tag);

	// Same for all clients, see ipc_server::start_of_time_timestamp_ns.
	ism->startup_timestamp = s->start_of_time_timestamp_ns;

	return XRT_SUCCESS;
}

static void
init_system_shm_state(struct ipc_server *s, volatile struct ipc_client_state *ics)
{
	struct ipc_shared_memory *ism = get_ism(ics);
	xrt_result_t xret = XRT_SUCCESS;

	/*
	 * Loop over all of the devices to pre-populate the device IDs,
	 * this also populates the tracking origins.
	 */
	xret = ipc_server_objects_register_xsysd_devices(ics, NULL);
	if (xret != XRT_SUCCESS) {
		IPC_ERROR(s, "Failed to register devices for client");
	}

	// Setup the HMD
	// set view count
	const struct xrt_device *xhead = s->xsysd->static_roles.head;
	const struct xrt_hmd_parts *xhmd = xhead != NULL ? xhead->hmd : NULL;
	U_ZERO(&ism->hmd);
	if (xhmd != NULL) {
		ism->hmd.view_count = xhmd->view_count;
		for (uint32_t view = 0; view < xhmd->view_count; ++view) {
			ism->hmd.views[view].display.w_pixels = xhmd->views[view].display.w_pixels;
			ism->hmd.views[view].display.h_pixels = xhmd->views[view].display.h_pixels;
		}

		for (uint32_t i = 0; i < xhmd->blend_mode_count; i++) {
			// Not super necessary, we also do this assert in oxr_system.c
			assert(u_verify_blend_mode_valid(xhmd->blend_modes[i]));
			ism->hmd.blend_modes[i] = xhmd->blend_modes[i];
		}
		ism->hmd.blend_mode_count = xhmd->blend_mode_count;
	}

	// Assign all of the roles.
	ism->roles.head = find_xdev_index(s, s->xsysd->static_roles.head);
	ism->roles.eyes = find_xdev_index(s, s->xsysd->static_roles.eyes);
	ism->roles.face = find_xdev_index(s, s->xsysd->static_roles.face);
	ism->roles.body = find_xdev_index(s, s->xsysd->static_roles.body);

#define SET_HT_ROLE(SRC)                                                                                               \
	ism->roles.hand_tracking.SRC.left = find_xdev_index(s, s->xsysd->static_roles.hand_tracking.SRC.left);         \
	ism->roles.hand_tracking.SRC.right = find_xdev_index(s, s->xsysd->static_roles.hand_tracking.SRC.right);
	SET_HT_ROLE(unobstructed)
	SET_HT_ROLE(conforming)
#undef SET_HT_ROLE

	ism->supported = s->xsysd->supported;
}

static void
init_server_state(struct ipc_server *s)
{
	// set up initial state for global vars, and each client state

	s->global_state.active_client_index = -1; // we start off with no active client.
	s->global_state.last_active_client_index = -1;
	s->global_state.connected_client_count = 0; // No clients connected initially
	s->current_slot_index = 0;

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;
		ics->server = s;
		ics->server_thread_index = -1;
	}
}

static xrt_result_t
init_all(struct ipc_server *s,
         enum u_logging_level log_level,
         const struct ipc_server_callbacks *callbacks,
         void *callback_data,
         const struct ipc_server_main_info *ismi)
{
	xrt_result_t xret = XRT_SUCCESS;
	int ret;

	// First order of business set the log level.
	s->log_level = log_level;

	// Store callbacks and data
	s->callbacks = callbacks;
	s->callback_data = callback_data;

	// This should never fail.
	ret = os_mutex_init(&s->global_state.lock);
	if (ret < 0) {
		IPC_ERROR(s, "Global state lock mutex failed to init!");
		// Do not call teardown_all here, os_mutex_destroy will assert.
		return XRT_ERROR_SYNC_PRIMITIVE_CREATION_FAILED;
	}

	// Started further down, teardown_all destroys it either way.
	ret = os_thread_helper_init(&s->view_scale_change.oth);
	if (ret < 0) {
		IPC_ERROR(s, "View scale change thread helper failed to init!");
		os_mutex_destroy(&s->global_state.lock);
		return XRT_ERROR_SYNC_PRIMITIVE_CREATION_FAILED;
	}

	ret = os_thread_helper_init(&s->dynres.oth);
	if (ret < 0) {
		IPC_ERROR(s, "Dynamic resolution thread helper failed to init!");
		os_thread_helper_destroy(&s->view_scale_change.oth);
		os_mutex_destroy(&s->global_state.lock);
		return XRT_ERROR_SYNC_PRIMITIVE_CREATION_FAILED;
	}

	/*!
	 * @todo NULL is also returned when the pidfile can't be created, for example without a runtime dir, which is
	 * then reported as an already running service.
	 */
	s->process = u_process_create_if_not_running(ismi->pid_filename);
	if (!s->process) {
		IPC_ERROR(s, "Another service instance is already running! Use XRT_LOG=trace for more information.");
		xret = XRT_ERROR_IPC_SERVICE_ALREADY_RUNNING;
	}
	IPC_CHK_WITH_GOTO(s, xret, "u_process_create_if_not_running", error);

	// Yes we should be running.
	s->running = true;
	s->exit_on_disconnect = ismi->exit_on_disconnect;
	s->exit_when_idle = debug_get_bool_option_exit_when_idle();
	s->last_client_disconnect_ns = 0;
	uint64_t delay_ms = debug_get_num_option_exit_when_idle_delay_ms();
	s->exit_when_idle_delay_ns = delay_ms * U_TIME_1MS_IN_NS;

	// What was set while the service ran last time goes before what it starts with.
	ipc_server_settings_init(&s->settings);
	float kept[3];

	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_HOLD_POSE_WHEN_OFF, kept)) {
		u_device_set_hold_pose_when_off(kept[0] != 0.0f);
	}

	// Runtime controllable client defaults, see monado-ctl.
	float view_scale = debug_get_float_option_app_view_scale_percent();
	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_VIEW_SCALE, kept)) {
		view_scale = kept[0];
	}
	if (!isfinite(view_scale)) {
		view_scale = 100.0f;
	}
	if (view_scale < IPC_VIEW_SCALE_MIN_PERCENT || view_scale > IPC_VIEW_SCALE_MAX_PERCENT) {
		float clamped = CLAMP(view_scale, IPC_VIEW_SCALE_MIN_PERCENT, IPC_VIEW_SCALE_MAX_PERCENT);
		IPC_WARN(s, "XRT_COMPOSITOR_APP_VIEW_SCALE_PERCENT=%.1f out of range, using %.1f", view_scale, clamped);
		view_scale = clamped;
	}
	s->client_defaults.view_scale_percent = view_scale;
	s->view_scale_change.reported_percent = view_scale;
	s->view_scale_change.manual_percent = view_scale;

	ipc_dynres_default_settings(&s->dynres.settings);
	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_DYNAMIC_RESOLUTION, kept)) {
		s->dynres.settings.enabled = kept[0] != 0.0f;
		s->dynres.settings.target_fps = kept[1];
		s->dynres.settings.gpu_target_percent = kept[2];
	}
	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_RANGE, kept)) {
		s->dynres.settings.min_percent = kept[0];
		s->dynres.settings.max_percent = kept[1];
	}
	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_DYNAMIC_RESOLUTION_HOLD, kept)) {
		s->dynres.settings.lower_after_s = kept[0];
		s->dynres.settings.raise_after_s = kept[1];
	}
	if (!ipc_dynres_sanitize_settings(&s->dynres.settings)) {
		ipc_dynres_default_settings(&s->dynres.settings);
	}

	long divisor = debug_get_num_option_app_frame_divisor();
	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_FRAME_DIVISOR, kept)) {
		divisor = lroundf(kept[0]);
	}
	if (divisor < 1 || divisor > U_PACING_APP_MAX_FRAME_DIVISOR) {
		long clamped = CLAMP(divisor, 1, U_PACING_APP_MAX_FRAME_DIVISOR);
		IPC_WARN(s, "U_PACING_APP_FRAME_DIVISOR=%ld out of range, using %ld", divisor, clamped);
		divisor = clamped;
	}
	s->client_defaults.frame_divisor = (uint32_t)divisor;

	// See the comment in ipc_server.h for more details.
	const int64_t offset = (int64_t)(42 * 60) * U_TIME_1S_IN_NS;
	s->start_of_time_timestamp_ns = os_monotonic_get_ns() - offset;

	xret = xrt_instance_create(NULL, &s->xinst);
	IPC_CHK_WITH_GOTO(s, xret, "xrt_instance_create", error);

	ret = ipc_server_mainloop_init(&s->ml, ismi->socket_filename, s->no_stdin);
	if (ret < 0) {
		xret = XRT_ERROR_IPC_MAINLOOP_FAILED_TO_INIT;
	}
	IPC_CHK_WITH_GOTO(s, xret, "ipc_server_mainloop_init", error);

	// Never fails, do this second last.
	init_server_state(s);

	// Without the worker a change of the default view scale is applied at once.
	ret = os_thread_helper_start(&s->view_scale_change.oth, view_scale_change_thread, s);
	if (ret < 0) {
		IPC_WARN(s, "Failed to start the view scale change thread, changes are applied without checks");
	} else {
		s->view_scale_change.started = true;
	}

	ret = os_thread_helper_start(&s->dynres.oth, dynres_thread, s);
	if (ret < 0) {
		IPC_WARN(s, "Failed to start the dynamic resolution thread, the render scale is not changed by it");
	} else {
		s->dynres.started = true;
	}

	u_var_add_root(s, "IPC Server", false);
	u_var_add_log_level(s, &s->log_level, "Log level");
	u_var_add_bool(s, &s->exit_on_disconnect, "exit_on_disconnect");
	u_var_add_bool(s, &s->exit_when_idle, "exit_when_idle");
	u_var_add_u64(s, &s->exit_when_idle_delay_ns, "exit_when_idle_delay_ns");
	u_var_add_bool(s, (bool *)&s->running, "running");

	return XRT_SUCCESS;

error:
	teardown_all(s);

	return xret;
}

/*!
 * Turn off every device that can be (wireless controllers and trackers), see
 * IPC_POWER_OFF_ON_EXIT. Done as soon as the service is told to stop, not in
 * the teardown: the driver then still runs normally while the devices are told,
 * and Envision's SIGKILL two seconds after SIGTERM can't come first.
 */
static void
power_off_devices_on_exit(struct ipc_server *s)
{
	if (!debug_get_bool_option_power_off_on_exit() || s->xsysd == NULL) {
		return;
	}

	struct xrt_system_devices *xsysd = s->xsysd;
	// Drivers fill in a device slot before bumping the count, see ipc_server_objects.c.
#if defined(__GNUC__) || defined(__clang__)
	uint32_t count = __atomic_load_n(&xsysd->static_xdev_count, __ATOMIC_ACQUIRE);
#else
	uint32_t count = xsysd->static_xdev_count;
#endif
	if (count > XRT_SYSTEM_MAX_DEVICES) {
		count = XRT_SYSTEM_MAX_DEVICES;
	}

	uint32_t asked = 0;
	for (uint32_t i = 0; i < count; i++) {
		struct xrt_device *xdev = xsysd->static_xdevs[i];
		if (xdev == NULL || !xdev->supported.power_off) {
			continue;
		}
		if (xrt_device_power_off(xdev) == XRT_SUCCESS) {
			asked++;
		}
	}

	if (asked > 0) {
		IPC_INFO(
		    s, "Turning off %u controller(s) and tracker(s) on exit (IPC_POWER_OFF_ON_EXIT=0 to keep them on)",
		    asked);
	}
}

static void
shutdown_clients(struct ipc_server *s)
{
	// The clients asked to exit, the only ones worth waiting for.
	bool asked[IPC_MAX_CLIENTS] = {false};

	os_mutex_lock(&s->global_state.lock);
	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		struct ipc_thread *it = &s->threads[i];
		volatile struct ipc_client_state *ics = &it->ics;
		if (it->state == IPC_THREAD_READY) {
			continue;
		}
		if (ics->client_state.info.immediate_disconnect) {
			// instantly disconnect clients with this flag
			// some clients (e.g. libmonado) have no session or event polling to respond to an exit request
			IPC_INFO(s, "Disconnecting client (Client %d): %s", ics->client_state.id,
			         ics->client_state.info.application_name);
			it->state = IPC_THREAD_STOPPING;
			continue;
		}

		if (it->state == IPC_THREAD_READY || it->state == IPC_THREAD_STOPPING || ics->xs == NULL)
			continue;

		IPC_INFO(s, "Requesting application %s exit", ics->client_state.info.application_name);
		xrt_result_t xret = xrt_session_request_exit(ics->xs);
		if (xret != XRT_SUCCESS) {
			U_LOG_E("Failed to request exit for %s!", ics->client_state.info.application_name);
			continue;
		}
		asked[i] = true;
	}
	os_mutex_unlock(&s->global_state.lock);

	/*
	 * A client without a session was not told anything and stays until it
	 * is cut off below, waiting for it only uses up the time there is.
	 */
	int64_t wait_ms = (int64_t)debug_get_num_option_shutdown_client_wait_ms();
	uint32_t still_connected = 0;
	int64_t end = os_monotonic_get_ns() + wait_ms * U_TIME_1MS_IN_NS;
	while (true) {
		still_connected = 0;
		os_mutex_lock(&s->global_state.lock);
		for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
			enum ipc_thread_state state = s->threads[i].state;
			if (asked[i] && (state == IPC_THREAD_STARTING || state == IPC_THREAD_RUNNING)) {
				still_connected++;
			}
		}
		os_mutex_unlock(&s->global_state.lock);

		if (still_connected == 0 || os_monotonic_get_ns() >= end) {
			break;
		}
		os_nanosleep((int64_t)10 * U_TIME_1MS_IN_NS);
	}

	if (still_connected != 0) {
		IPC_WARN(s, "%u client(s) asked to exit are still connected after %" PRIi64 " ms, disconnecting them.",
		         still_connected, wait_ms);
	}

	ipc_server_stop_and_join_client_threads(s);
}

static int
main_loop(struct ipc_server *s)
{
	while (s->running) {
		os_nanosleep(U_TIME_1S_IN_NS / 20);

		// Check polling.
		ipc_server_mainloop_poll(s, &s->ml);
	}

	power_off_devices_on_exit(s);
	shutdown_clients(s);

	return 0;
}


/*
 *
 * Client management functions.
 *
 */

static void
handle_overlay_client_events(volatile struct ipc_client_state *ics, int active_id, int prev_active_id)
{
	// Is an overlay session?
	if (!ics->client_state.session_overlay) {
		return;
	}

	// Does this client have a compositor yet, if not return?
	if (ics->xc == NULL) {
		return;
	}

	// Switch between main applications
	if (active_id >= 0 && prev_active_id >= 0) {
		xrt_syscomp_set_main_app_visibility(ics->server->xsysc, ics->xc, false);
		xrt_syscomp_set_main_app_visibility(ics->server->xsysc, ics->xc, true);
	}

	// Switch from idle to active application
	if (active_id >= 0 && prev_active_id < 0) {
		xrt_syscomp_set_main_app_visibility(ics->server->xsysc, ics->xc, true);
	}

	// Switch from active application to idle
	if (active_id < 0 && prev_active_id >= 0) {
		xrt_syscomp_set_main_app_visibility(ics->server->xsysc, ics->xc, false);
	}
}

static void
handle_focused_client_events(volatile struct ipc_client_state *ics, int active_id, int prev_active_id)
{
	// Set start z_order at the bottom.
	int64_t z_order = INT64_MIN;

	// Set visibility/focus to false on all applications.
	bool focused = false;
	bool visible = false;

	// Set visible + focused if we are the primary application
	if (ics->server_thread_index == active_id) {
		visible = true;
		focused = true;
		z_order = INT64_MIN;
	}

	// Set all overlays to always active and focused.
	if (ics->client_state.session_overlay) {
		visible = true;
		focused = true;
		z_order = ics->client_state.z_order;
	}

	ics->client_state.session_visible = visible;
	ics->client_state.session_focused = focused;
	ics->client_state.z_order = z_order;

	if (ics->xc != NULL) {
		xrt_syscomp_set_state(ics->server->xsysc, ics->xc, visible, focused, os_monotonic_get_ns());
		xrt_syscomp_set_z_order(ics->server->xsysc, ics->xc, z_order);
	}
}

static void
flush_state_to_all_clients_locked(struct ipc_server *s)
{
	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;

		// Not running?
		if (ics->server_thread_index < 0) {
			continue;
		}

		handle_focused_client_events(ics, s->global_state.active_client_index,
		                             s->global_state.last_active_client_index);
		handle_overlay_client_events(ics, s->global_state.active_client_index,
		                             s->global_state.last_active_client_index);
	}
}

static void
update_server_state_locked(struct ipc_server *s)
{
	// if our client that is set to active is still active,
	// and it is the same as our last active client, we can
	// early-out, as no events need to be sent

	if (s->global_state.active_client_index >= 0) {

		volatile struct ipc_client_state *ics = &s->threads[s->global_state.active_client_index].ics;

		if (ics->client_state.session_active &&
		    s->global_state.active_client_index == s->global_state.last_active_client_index) {
			return;
		}
	}


	// our active application has changed - this would typically be
	// switched by the monado-ctl application or other app making a
	// 'set active application' ipc call, or it could be a
	// connection loss resulting in us needing to 'fall through' to
	// the first active application
	//, or finally to the idle 'wallpaper' images.


	bool set_idle = true;
	int fallback_active_application = -1;

	// do we have a fallback application?
	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;
		if (ics->client_state.session_overlay == false && ics->server_thread_index >= 0 &&
		    ics->client_state.session_active) {
			fallback_active_application = i;
			set_idle = false;
		}
	}

	// if there is a currently-set active primary application and it is not
	// actually active/displayable, use the fallback application
	// instead.
	if (s->global_state.active_client_index >= 0) {
		volatile struct ipc_client_state *ics = &s->threads[s->global_state.active_client_index].ics;
		if (!(ics->client_state.session_overlay == false && ics->client_state.session_active)) {
			s->global_state.active_client_index = fallback_active_application;
		}
	}


	// if we have no applications to fallback to, enable the idle
	// wallpaper.
	if (set_idle) {
		s->global_state.active_client_index = -1;
	}

	flush_state_to_all_clients_locked(s);

	s->global_state.last_active_client_index = s->global_state.active_client_index;
}

static volatile struct ipc_client_state *
find_client_locked(struct ipc_server *s, uint32_t client_id)
{
	// Check for invalid IDs.
	if (client_id == 0 || client_id > INT_MAX) {
		IPC_WARN(s, "Invalid ID '%u', failing operation.", client_id);
		return NULL;
	}

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;

		// Is this the client we are looking for?
		if (ics->client_state.id != client_id) {
			continue;
		}

		// Just in case of state data.
		if (!xrt_ipc_handle_is_valid(ics->imc.ipc_handle)) {
			IPC_WARN(s, "Encountered invalid state while searching for client with ID '%d'", client_id);
			return NULL;
		}

		return ics;
	}

	IPC_WARN(s, "No client with ID '%u', failing operation.", client_id);

	return NULL;
}

static xrt_result_t
get_client_app_state_locked(struct ipc_server *s, uint32_t client_id, struct ipc_app_state *out_ias)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	struct ipc_app_state ias = ics->client_state;

	// @todo: track this data in the ipc_client_state struct
	ias.primary_application = false;

	// The active client is decided by index, so get that from the ics.
	int index = ics->server_thread_index;

	if (s->global_state.active_client_index == index) {
		ias.primary_application = true;
	}

	*out_ias = ias;

	return XRT_SUCCESS;
}

static xrt_result_t
set_active_client_locked(struct ipc_server *s, uint32_t client_id)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	// The active client is decided by index, so get that from the ics.
	int index = ics->server_thread_index;

	if (index != s->global_state.active_client_index) {
		s->global_state.active_client_index = index;
		update_server_state_locked(s);
	}

	return XRT_SUCCESS;
}

/*!
 * Work out the IO modes that apply to @p ics from its io_blocks and the modes
 * clients asked for it, and the controller freeze from those and its own
 * request.
 */
static void
update_io_modes_locked(volatile struct ipc_client_state *ics)
{
	volatile struct ipc_client_io_blocks *iob = &ics->client_state.io_blocks;
	struct ipc_client_io_modes modes = {0};
	const uint32_t zero = IPC_IO_MODE_ZERO;
	modes.modes[IPC_IO_CATEGORY_POSES] = iob->block_poses ? zero : IPC_IO_MODE_PASS;
	modes.modes[IPC_IO_CATEGORY_HAND_TRACKING] = iob->block_hand_tracking ? zero : IPC_IO_MODE_PASS;
	modes.modes[IPC_IO_CATEGORY_BUTTONS] = iob->block_inputs ? zero : IPC_IO_MODE_PASS;
	modes.modes[IPC_IO_CATEGORY_TRIGGERS] = iob->block_inputs ? zero : IPC_IO_MODE_PASS;
	modes.modes[IPC_IO_CATEGORY_THUMBSTICKS] = iob->block_inputs ? zero : IPC_IO_MODE_PASS;
	modes.modes[IPC_IO_CATEGORY_OUTPUTS] = iob->block_outputs ? zero : IPC_IO_MODE_PASS;

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		for (uint32_t c = 0; c < IPC_IO_CATEGORY_COUNT; c++) {
			uint32_t requested = ics->io_mode_requests[i].modes[c];
			if (requested > modes.modes[c]) {
				modes.modes[c] = requested;
			}
		}
	}

	for (uint32_t c = 0; c < IPC_IO_CATEGORY_COUNT; c++) {
		// Bumped before the mode is, so a reader seeing the new mode never takes the last hold's values.
		if (modes.modes[c] == IPC_IO_MODE_HOLD && ics->client_state.io_modes.modes[c] != IPC_IO_MODE_HOLD) {
			ics->io_hold_epoch[c]++;
		}
		ics->client_state.io_modes.modes[c] = modes.modes[c];
	}

	bool freeze = ics->freeze_requested || modes.modes[IPC_IO_CATEGORY_POSES] == IPC_IO_MODE_HOLD;
	if (freeze && !ics->freeze_controllers) {
		ics->freeze_epoch++;
	}
	ics->freeze_controllers = freeze;
}

static xrt_result_t
toggle_io_client_locked(struct ipc_server *s, uint32_t client_id)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	volatile struct ipc_client_io_blocks *iob = &ics->client_state.io_blocks;
	bool io_active = iob->block_poses && iob->block_hand_tracking && iob->block_inputs && iob->block_outputs;
	iob->block_poses = iob->block_hand_tracking = iob->block_inputs = iob->block_outputs = !io_active;
	update_io_modes_locked(ics);

	return XRT_SUCCESS;
}

static xrt_result_t
set_client_io_blocks_locked(struct ipc_server *s, uint32_t client_id, const struct ipc_client_io_blocks *blocks)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	volatile struct ipc_client_io_blocks *iob = &ics->client_state.io_blocks;
	*iob = *blocks;
	update_io_modes_locked(ics);

	return XRT_SUCCESS;
}

static xrt_result_t
set_client_io_modes_locked(struct ipc_server *s,
                           volatile struct ipc_client_state *owner,
                           uint32_t client_id,
                           const struct ipc_client_io_modes *modes)
{
	for (uint32_t c = 0; c < IPC_IO_CATEGORY_COUNT; c++) {
		uint32_t mode = modes->modes[c];
		bool holdable = c != IPC_IO_CATEGORY_HAND_TRACKING && c != IPC_IO_CATEGORY_OUTPUTS;
		if (mode > IPC_IO_MODE_ZERO || (mode == IPC_IO_MODE_HOLD && !holdable)) {
			IPC_WARN(s, "Invalid io mode %u for category %u.", mode, c);
			return XRT_ERROR_IPC_FAILURE;
		}
	}

	if (owner->server_thread_index < 0 || owner->server_thread_index >= IPC_MAX_CLIENTS) {
		return XRT_ERROR_IPC_FAILURE;
	}

	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	ics->io_mode_requests[owner->server_thread_index] = *modes;
	update_io_modes_locked(ics);

	return XRT_SUCCESS;
}

static xrt_result_t
set_client_controller_freeze_locked(struct ipc_server *s, uint32_t client_id, bool freeze)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	// Bump the epoch on each enable so already-tagged controller spaces re-snapshot
	// their current pose on the next locate, instead of replaying a stale hold.
	if (freeze) {
		ics->freeze_epoch++;
	}
	ics->freeze_requested = freeze;
	update_io_modes_locked(ics);

	return XRT_SUCCESS;
}

static xrt_result_t
get_client_session_running_state_locked(struct ipc_server *s,
                                        uint32_t client_id,
                                        struct xrt_compositor_session_running_state *out_running_state)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	xrt_result_t xret = xrt_syscomp_session_get_running_state(s->xsysc, ics->xc, out_running_state);
	if (xret != XRT_SUCCESS) {
		IPC_ERROR(s, "Failed to get session running state for client '%u', error: '%s'", client_id,
		          u_str_xrt_result_or_null(xret));
		return xret;
	}

	return XRT_SUCCESS;
}

static xrt_result_t
get_client_view_config_locked(struct ipc_server *s,
                              uint32_t client_id,
                              enum xrt_view_type view_type,
                              struct xrt_view_config *out_default_view_config,
                              struct xrt_recommended_view_config *out_recommended_view_config)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	// The default view config comes from the system compositor, not from the client, so it is always available.
	xrt_result_t xret = xrt_syscomp_get_view_config(s->xsysc, view_type, out_default_view_config);
	if (xret != XRT_SUCCESS) {
		IPC_ERROR(s, "Failed to get default view config for client '%u' and view type '%d', error: '%s'",
		          client_id, view_type, u_str_xrt_result_or_null(xret));
		return xret;
	}

	// A client without any app system has no recommendation.
	(*out_recommended_view_config) = (struct xrt_recommended_view_config){
	    .valid = false,
	};

	for (uint32_t i = 0; i < ARRAY_SIZE(ics->objects.xasys); i++) {
		struct xrt_app_system *xasys = ics->objects.xasys[i];
		if (xasys == NULL) {
			continue;
		}

		xret = xrt_app_system_get_recommended_view_configuration( //
		    xasys,                                                //
		    view_type,                                            //
		    out_recommended_view_config);
		if (xret != XRT_SUCCESS) {
			IPC_ERROR(
			    s, "Failed to get recommended view config for client '%u' and view type '%d', error: '%s'",
			    client_id, view_type, u_str_xrt_result_or_null(xret));
			return xret;
		}

		// Only return the first system's view config
		break;
	}

	return XRT_SUCCESS;
}

/*!
 * Calculate a recommended view configuration that is @p percent of the system
 * compositor's recommendation, never exceeding the system's max.
 */
static void
calc_scaled_view_config(const struct xrt_view_config *view_config,
                        float percent,
                        struct xrt_recommended_view_config *out_recommended)
{
	(*out_recommended) = (struct xrt_recommended_view_config){
	    .valid = true,
	    .view_count = view_config->view_count,
	};

	// Percent of the pixel count, see IPC_VIEW_SCALE_MIN_PERCENT.
	const double scale = sqrt((double)percent / 100.0);

	for (uint32_t i = 0; i < view_config->view_count && i < XRT_MAX_VIEWS; i++) {
		const struct xrt_view_config_properties *props = &view_config->views[i];

		double w = (double)props->recommended.width_pixels * scale + 0.5;
		double h = (double)props->recommended.height_pixels * scale + 0.5;

		out_recommended->views[i] = (struct xrt_recommended_view_config_view){
		    .width_pixels = CLAMP((uint32_t)w, 1u, MAX(props->max.width_pixels, 1u)),
		    .height_pixels = CLAMP((uint32_t)h, 1u, MAX(props->max.height_pixels, 1u)),
		    .sample_count = MIN(props->recommended.sample_count, props->max.sample_count),
		};
	}
}

/*!
 * Set the recommendation of every view type of the given app system to
 * @p percent of the system recommendation. At 100 percent the recommendation
 * is cleared, so the client uses the plain system recommendation. Each set
 * queues a recommended-view-configuration-changed event on the app system.
 */
static void
apply_view_scale_to_app_system_locked(struct ipc_server *s, struct xrt_app_system *xasys, float percent)
{
	if (s->xsysc == NULL || xasys == NULL) {
		return;
	}

	const struct xrt_system_compositor_info *info = &s->xsysc->info;

	for (uint32_t i = 0; i < info->view_type_count; i++) {
		enum xrt_view_type view_type = info->view_types[i];

		struct xrt_recommended_view_config recommended = {
		    .valid = false,
		};

		if (percent != 100.0f) {
			struct xrt_view_config view_config;
			xrt_result_t xret = xrt_syscomp_get_view_config(s->xsysc, view_type, &view_config);
			if (xret != XRT_SUCCESS) {
				IPC_WARN(s, "Failed to get view config for view type '%d', error: '%s'", view_type,
				         u_str_xrt_result_or_null(xret));
				continue;
			}

			calc_scaled_view_config(&view_config, percent, &recommended);
		}

		xrt_result_t xret = xrt_app_system_set_recommended_view_configuration(xasys, view_type, &recommended);
		if (xret != XRT_SUCCESS) {
			IPC_WARN(s, "Failed to set recommended view config for view type '%d', error: '%s'", view_type,
			         u_str_xrt_result_or_null(xret));
		}
	}
}

static void
apply_view_scale_to_client_locked(struct ipc_server *s, volatile struct ipc_client_state *ics, float percent)
{
	for (uint32_t i = 0; i < ARRAY_SIZE(ics->objects.xasys); i++) {
		apply_view_scale_to_app_system_locked(s, ics->objects.xasys[i], percent);
	}
}

static uint32_t
get_client_frame_divisor_locked(struct ipc_server *s, volatile struct ipc_client_state *ics)
{
	if (ics->frame_divisor_override != 0) {
		return ics->frame_divisor_override;
	}

	return s->client_defaults.frame_divisor;
}

static void
apply_frame_divisor_to_client_locked(struct ipc_server *s, volatile struct ipc_client_state *ics)
{
	if (s->xsysc == NULL || ics->xc == NULL) {
		return;
	}

	uint32_t divisor = get_client_frame_divisor_locked(s, ics);

	xrt_result_t xret = xrt_syscomp_set_frame_divisor(s->xsysc, ics->xc, divisor);
	if (xret != XRT_SUCCESS) {
		IPC_WARN(s, "Failed to set frame divisor %u for client '%u', error: '%s'", divisor,
		         ics->client_state.id, u_str_xrt_result_or_null(xret));
	}
}

static xrt_result_t
set_client_recommended_view_config_locked(struct ipc_server *s,
                                          uint32_t client_id,
                                          enum xrt_view_type view_type,
                                          const struct xrt_recommended_view_config *recommended_view_config)
{
	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	/*
	 * An invalid recommendation clears the per-client override, the client
	 * then follows the server's default view scale again.
	 */
	if (!recommended_view_config->valid) {
		ics->view_config_overridden = false;
		apply_view_scale_to_client_locked(s, ics, s->client_defaults.view_scale_percent);
		return XRT_SUCCESS;
	}

	for (uint32_t i = 0; i < ARRAY_SIZE(ics->objects.xasys); i++) {
		struct xrt_app_system *xasys = ics->objects.xasys[i];
		if (xasys == NULL) {
			continue;
		}

		xrt_result_t xret = xrt_app_system_set_recommended_view_configuration( //
		    xasys,                                                             //
		    view_type,                                                         //
		    recommended_view_config);
		if (xret != XRT_SUCCESS) {
			IPC_ERROR(
			    s, "Failed to set recommended view config for client '%u' and view type '%d', error: '%s'",
			    client_id, view_type, u_str_xrt_result_or_null(xret));
			return xret;
		}

		// Changes to the default view scale no longer apply to this client.
		ics->view_config_overridden = true;

		// Only set the first system's view config
		break;
	}

	return XRT_SUCCESS;
}

static uint32_t
allocate_id_locked(struct ipc_server *s)
{
	uint32_t id = 0;
	while (id == 0) {
		// Allocate a new one.
		id = ++s->id_generator;

		for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
			volatile struct ipc_client_state *ics = &s->threads[i].ics;

			// If we find the ID, get a new one by setting to zero.
			if (ics->client_state.id == id) {
				id = 0;
				break;
			}
		}
	}

	// Paranoia.
	if (id == 0) {
		U_LOG_E("Got app(client) id 0, not allowed!");
		assert(id > 0);
	}

	return id;
}


/*
 *
 * Exported functions.
 *
 */

xrt_result_t
ipc_server_init_system_if_available_locked(struct ipc_server *s,
                                           volatile struct ipc_client_state *ics,
                                           bool *out_available)
{
	xrt_result_t xret = XRT_SUCCESS;

	bool available = false;

	if (s->xsys) {
		available = true;
	} else {
		xret = xrt_instance_is_system_available(s->xinst, &available);
		IPC_CHK_WITH_GOTO(s, xret, "xrt_instance_is_system_available", error);

		if (available) {
			xret = xrt_instance_create_system(s->xinst, &s->xsys, &s->xsysd, &s->xso, &s->xsysc);
			IPC_CHK_WITH_GOTO(s, xret, "xrt_instance_create_system", error);
		}
	}

	if (available && ics != NULL && !ics->has_init_shm_system) {
		init_system_shm_state(s, ics);
		ics->has_init_shm_system = true;
	}

	if (out_available) {
		*out_available = available;
	}

	return XRT_SUCCESS;

error:
	return xret;
}

void
ipc_server_apply_kept_settings_to_system(struct ipc_server *s)
{
	if (s->xsysc == NULL || xrt_atomic_s32_cmpxchg(&s->settings_applied_to_system, 0, 1) != 0) {
		return;
	}

	float kept[3];

	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_COLOR_GAIN, kept)) {
		const struct xrt_colour_rgb_f32 gain = {kept[0], kept[1], kept[2]};
		xrt_result_t xret = xrt_syscomp_set_display_color_gain(s->xsysc, &gain);
		if (xret != XRT_SUCCESS) {
			IPC_WARN(s, "Kept display colour gain %f, %f, %f not taken: %d", gain.r, gain.g, gain.b, xret);
		} else {
			IPC_INFO(s, "Kept display colour gain %f, %f, %f is back", gain.r, gain.g, gain.b);
		}
	}

	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_SUPERSAMPLE_FILTER, kept)) {
		xrt_result_t xret = xrt_syscomp_set_supersample_filter(s->xsysc, kept[0] != 0.0f);
		if (xret != XRT_SUCCESS) {
			IPC_WARN(s, "Kept supersample filter setting not taken: %d", xret);
		} else {
			IPC_INFO(s, "Kept supersample filter setting is back: %s", kept[0] != 0.0f ? "on" : "off");
		}
	}

	if (ipc_server_settings_get(&s->settings, IPC_SERVER_SETTING_REFRESH_RATE, kept)) {
		// Only if it is not what the display runs at anyway: a change of mode takes a moment.
		float current_hz = 0.0f;
		xrt_result_t xret = xrt_syscomp_get_display_refresh_rate(s->xsysc, &current_hz);
		if (xret == XRT_SUCCESS && fabsf(current_hz - kept[0]) >= 0.5f) {
			xret = xrt_syscomp_request_display_refresh_rate(s->xsysc, kept[0]);
			if (xret != XRT_SUCCESS) {
				IPC_WARN(s, "Kept display refresh rate %.2f Hz not taken: %d", kept[0], xret);
			} else {
				IPC_INFO(s, "Kept display refresh rate %.2f Hz is back", kept[0]);
			}
		}
	}
}

xrt_result_t
ipc_server_get_client_app_state(struct ipc_server *s, uint32_t client_id, struct ipc_app_state *out_ias)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = get_client_app_state_locked(s, client_id, out_ias);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_set_active_client(struct ipc_server *s, uint32_t client_id)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = set_active_client_locked(s, client_id);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_toggle_io_client(struct ipc_server *s, uint32_t client_id)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = toggle_io_client_locked(s, client_id);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_set_client_io_blocks(struct ipc_server *s, uint32_t client_id, const struct ipc_client_io_blocks *blocks)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = set_client_io_blocks_locked(s, client_id, blocks);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_set_client_io_modes(struct ipc_server *s,
                               volatile struct ipc_client_state *owner,
                               uint32_t client_id,
                               const struct ipc_client_io_modes *modes)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = set_client_io_modes_locked(s, owner, client_id, modes);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

void
ipc_server_drop_io_mode_requests_locked(struct ipc_server *s, volatile struct ipc_client_state *owner)
{
	int32_t index = owner->server_thread_index;
	if (index < 0 || index >= IPC_MAX_CLIENTS) {
		return;
	}

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;
		volatile struct ipc_client_io_modes *requested = &ics->io_mode_requests[index];

		bool any = false;
		for (uint32_t c = 0; c < IPC_IO_CATEGORY_COUNT; c++) {
			any = any || requested->modes[c] != IPC_IO_MODE_PASS;
		}
		if (!any) {
			continue;
		}

		U_ZERO((struct ipc_client_io_modes *)requested);
		if (ics->client_state.id != 0) {
			IPC_INFO(s, "Dropping the io modes client %u asked for client %u.", owner->client_state.id,
			         ics->client_state.id);
			update_io_modes_locked(ics);
		}
	}
}

xrt_result_t
ipc_server_set_client_controller_freeze(struct ipc_server *s, uint32_t client_id, bool freeze)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = set_client_controller_freeze_locked(s, client_id, freeze);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_get_client_session_running_state(struct ipc_server *s,
                                            uint32_t client_id,
                                            struct xrt_compositor_session_running_state *out_running_state)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = get_client_session_running_state_locked(s, client_id, out_running_state);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_get_client_view_config(struct ipc_server *s,
                                  uint32_t client_id,
                                  enum xrt_view_type view_type,
                                  struct xrt_view_config *out_default_view_config,
                                  struct xrt_recommended_view_config *out_recommended_view_config)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = get_client_view_config_locked(s, client_id, view_type, out_default_view_config,
	                                                  out_recommended_view_config);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

xrt_result_t
ipc_server_set_client_recommended_view_config(struct ipc_server *s,
                                              uint32_t client_id,
                                              enum xrt_view_type view_type,
                                              const struct xrt_recommended_view_config *recommended_view_config)
{
	os_mutex_lock(&s->global_state.lock);
	xrt_result_t xret = set_client_recommended_view_config_locked(s, client_id, view_type, recommended_view_config);
	os_mutex_unlock(&s->global_state.lock);

	return xret;
}

/*
 *
 * Changing the default view scale.
 *
 */

//! The pixel count at @p percent, in units of the one at 100%.
static double
view_scale_unit(float percent)
{
	return (double)percent / 100.0;
}

static double
bytes_to_gib(uint64_t bytes)
{
	return (double)bytes / (1024.0 * 1024.0 * 1024.0);
}

static bool
view_scale_get_free_gpu_memory(struct ipc_server *s, uint64_t *out_bytes)
{
	if (s->xsysc == NULL) {
		return false;
	}

	struct xrt_gpu_memory_info info = {0};
	if (xrt_syscomp_get_gpu_memory_info(s->xsysc, &info) != XRT_SUCCESS) {
		return false;
	}

	*out_bytes = info.available_bytes;

	return true;
}

/*!
 * Size of the first view at @p percent, for the log.
 */
static void
view_scale_get_view_size(struct ipc_server *s, float percent, uint32_t *out_w, uint32_t *out_h)
{
	*out_w = 0;
	*out_h = 0;

	if (s->xsysc == NULL || s->xsysc->info.view_type_count == 0) {
		return;
	}

	struct xrt_view_config view_config;
	if (xrt_syscomp_get_view_config(s->xsysc, s->xsysc->info.view_types[0], &view_config) != XRT_SUCCESS) {
		return;
	}

	struct xrt_recommended_view_config recommended;
	calc_scaled_view_config(&view_config, percent, &recommended);
	if (recommended.view_count > 0) {
		*out_w = recommended.views[0].width_pixels;
		*out_h = recommended.views[0].height_pixels;
	}
}

/*!
 * Apply @p percent to every connected client that follows the default,
 * returns how many of them have an app system (so will see the change).
 */
static uint32_t
view_scale_apply_to_followers(struct ipc_server *s, float percent, bool set_default)
{
	uint32_t count = 0;

	os_mutex_lock(&s->global_state.lock);

	if (set_default) {
		s->client_defaults.view_scale_percent = percent;
	}

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;

		// Not running, or the user picked a size for this client.
		if (ics->server_thread_index < 0 || ics->view_config_overridden) {
			continue;
		}

		for (uint32_t k = 0; k < ARRAY_SIZE(ics->objects.xasys); k++) {
			if (ics->objects.xasys[k] != NULL) {
				count++;
				break;
			}
		}

		apply_view_scale_to_client_locked(s, ics, percent);
	}

	os_mutex_unlock(&s->global_state.lock);

	return count;
}

/*!
 * Takes a request that came in while the worker was busy, returns true if
 * there was one. @p inout_last_request_ns is when the latest request came in.
 */
static bool
view_scale_take_newer_request(struct ipc_server *s, float *inout_target, int64_t *inout_last_request_ns)
{
	bool newer = false;

	os_thread_helper_lock(&s->view_scale_change.oth);
	if (s->view_scale_change.pending) {
		s->view_scale_change.pending = false;
		*inout_target = s->view_scale_change.requested_percent;
		*inout_last_request_ns = s->view_scale_change.requested_ns;
		newer = true;
	}
	os_thread_helper_unlock(&s->view_scale_change.oth);

	return newer;
}

static bool
view_scale_should_stop(struct ipc_server *s)
{
	return !os_thread_helper_is_running(&s->view_scale_change.oth);
}

/*!
 * Carry out one change of the default view scale, on the worker thread.
 *
 * An app that is told a new size allocates its new render targets before it
 * frees the old ones (VRChat was measured to hold both for about a third of a
 * second), so going straight from one large size to another needs the memory
 * of both, and running out of GPU memory there takes the app down. Going
 * through a low resolution in between makes it free the old ones first.
 *
 * That stop is a flash of a blurry picture in the headset, so it is only made
 * when the free GPU memory is not enough to hold the new render targets next
 * to the old ones, or when the memory can not be read.
 *
 * What the apps need per pixel is measured from what a change frees or takes,
 * with or without the stop, and is what the requested scale is checked
 * against before it is applied.
 */
static void
view_scale_change_run(struct ipc_server *s, float target, int64_t last_request_ns)
{
	const float dip = debug_get_float_option_view_scale_dip_percent();
	const bool guard = debug_get_bool_option_view_scale_vram_guard();

	os_mutex_lock(&s->global_state.lock);
	const float from = s->client_defaults.view_scale_percent;
	os_mutex_unlock(&s->global_state.lock);

	// Asked for what is there already: nothing to resize.
	if (from == target) {
		return;
	}

	uint64_t free_before = 0;
	uint64_t free_low = 0;
	uint64_t freed = 0;
	bool have_memory = view_scale_get_free_gpu_memory(s, &free_before);
	bool dipped = false;
	int64_t dip_ns = 0;

	/*
	 * Do the new render targets fit next to the old ones? While the apps
	 * hold both, the whole new size comes on top of what is in use now.
	 * Without a measurement of these apps a generous guess stands in.
	 */
	bool side_by_side = false;
	double side_by_side_bytes = 0.0;
	if (have_memory && !debug_get_bool_option_view_scale_dip_always()) {
		const double measured = s->view_scale_change.bytes_per_scale_unit;
		const double per_unit = measured > 0.0 ? measured * IPC_VIEW_SCALE_ESTIMATE_FACTOR
		                                       : IPC_VIEW_SCALE_UNMEASURED_BYTES_PER_UNIT;

		side_by_side_bytes = per_unit * view_scale_unit(target);
		side_by_side = (double)free_before >= side_by_side_bytes + (double)IPC_VIEW_SCALE_RESERVE_BYTES;
	}

	/*
	 * To the low resolution if they don't, unless one end of the change is
	 * that low already.
	 */
	if (!side_by_side && isfinite(dip) && dip >= 1.0f && from > dip && target > dip && from != target) {
		uint32_t followers = view_scale_apply_to_followers(s, dip, false);

		if (followers > 0) {
			dipped = true;

			const int64_t start_ns = os_monotonic_get_ns();
			int64_t last_growth_ns = start_ns;
			uint64_t free_max = free_before;
			bool reacted = false;

			while (!view_scale_should_stop(s)) {
				os_nanosleep(IPC_VIEW_SCALE_POLL_NS);

				// A slider that is still moving: stay low until it rests.
				view_scale_take_newer_request(s, &target, &last_request_ns);

				const int64_t now_ns = os_monotonic_get_ns();
				const int64_t elapsed_ns = now_ns - start_ns;
				const bool resting = now_ns - last_request_ns >= IPC_VIEW_SCALE_DEBOUNCE_NS;

				uint64_t free_now = 0;
				if (have_memory && view_scale_get_free_gpu_memory(s, &free_now)) {
					if (free_now > free_max + IPC_VIEW_SCALE_GROWTH_BYTES) {
						free_max = free_now;
						last_growth_ns = now_ns;
					}
					if (free_max > free_before + IPC_VIEW_SCALE_REACTION_BYTES) {
						reacted = true;
					}

					const bool settled = reacted && elapsed_ns >= IPC_VIEW_SCALE_DIP_MIN_NS &&
					                     now_ns - last_growth_ns >= IPC_VIEW_SCALE_SETTLE_NS;
					const bool no_reaction = !reacted && elapsed_ns >= IPC_VIEW_SCALE_REACTION_NS;
					if (resting && (settled || no_reaction)) {
						break;
					}
				} else if (resting && elapsed_ns >= IPC_VIEW_SCALE_DIP_BLIND_NS) {
					break;
				}

				if (resting && elapsed_ns >= IPC_VIEW_SCALE_DIP_MAX_NS) {
					break;
				}
			}

			dip_ns = os_monotonic_get_ns() - start_ns;
			free_low = free_max;
			freed = free_max > free_before ? free_max - free_before : 0;

			// What the apps use per unit of pixel count, kept for changes without a stop.
			if (have_memory && freed >= IPC_VIEW_SCALE_MIN_MEASURE_BYTES) {
				s->view_scale_change.bytes_per_scale_unit =
				    (double)freed / (view_scale_unit(from) - view_scale_unit(dip));
			}
		}
	}

	/*
	 * Does the requested scale fit? Only checked on the way up, and only
	 * with a measurement to go by.
	 */
	float effective = target;
	double estimate_bytes = 0.0;
	const float base = dipped ? dip : from;
	uint64_t free_base = dipped ? free_low : free_before;

	if (guard && have_memory && target > base && s->view_scale_change.bytes_per_scale_unit > 0.0) {
		const double per_unit = s->view_scale_change.bytes_per_scale_unit * IPC_VIEW_SCALE_ESTIMATE_FACTOR;
		const double budget =
		    free_base > IPC_VIEW_SCALE_RESERVE_BYTES ? (double)(free_base - IPC_VIEW_SCALE_RESERVE_BYTES) : 0.0;

		estimate_bytes = per_unit * (view_scale_unit(target) - view_scale_unit(base));

		if (estimate_bytes > budget) {
			// The largest scale that fits, in whole percent.
			double fit = 100.0 * (view_scale_unit(base) + budget / per_unit);
			fit = floor(fit);

			// What was running before the change ran, so that is the least to go back to.
			float floor_percent = MIN(from, target);
			effective = (float)fit;
			if (effective < floor_percent) {
				effective = floor_percent;
			}
			if (effective > target) {
				effective = target;
			}
			effective = CLAMP(effective, IPC_VIEW_SCALE_MIN_PERCENT, IPC_VIEW_SCALE_MAX_PERCENT);
		}
	}

	// For the log: what was asked for, and what is applied.
	const double requested_estimate_bytes = estimate_bytes;
	if (effective != target && effective > base) {
		estimate_bytes = s->view_scale_change.bytes_per_scale_unit * IPC_VIEW_SCALE_ESTIMATE_FACTOR *
		                 (view_scale_unit(effective) - view_scale_unit(base));
	}

	uint32_t followers = view_scale_apply_to_followers(s, effective, true);

	os_thread_helper_lock(&s->view_scale_change.oth);
	if (!s->view_scale_change.pending) {
		s->view_scale_change.reported_percent = effective;
	}
	os_thread_helper_unlock(&s->view_scale_change.oth);

	uint32_t w = 0, h = 0;
	view_scale_get_view_size(s, effective, &w, &h);

	if (effective != target) {
		IPC_WARN(s,
		         "Default view scale %.0f%% does not fit into the GPU memory: about %.1f GiB needed, %.1f GiB "
		         "free. Using %.0f%% instead.",
		         target, bytes_to_gib((uint64_t)requested_estimate_bytes), bytes_to_gib(free_base), effective);
	}

	if (dipped && have_memory) {
		IPC_INFO(s,
		         "Default view scale %.0f%% -> %.0f%%: %ux%u per eye (%.1f megapixels), %u client(s). "
		         "%.0f ms at %.4g%% freed %.1f GiB, %.1f GiB free before the change, estimate for the new "
		         "size %.1f GiB.",
		         from, effective, w, h, (double)w * (double)h / 1e6, followers, (double)dip_ns / 1e6, dip,
		         bytes_to_gib(freed), bytes_to_gib(free_before), bytes_to_gib((uint64_t)estimate_bytes));
	} else if (side_by_side) {
		IPC_INFO(
		    s,
		    "Default view scale %.0f%% -> %.0f%%: %ux%u per eye (%.1f megapixels), %u client(s). No stop at "
		    "a low resolution: %.1f GiB free, at most %.1f GiB needed while the apps hold both sizes.",
		    from, effective, w, h, (double)w * (double)h / 1e6, followers, bytes_to_gib(free_before),
		    bytes_to_gib((uint64_t)side_by_side_bytes));
	} else {
		IPC_INFO(s, "Default view scale %.0f%% -> %.0f%%: %ux%u per eye (%.1f megapixels), %u client(s).", from,
		         effective, w, h, (double)w * (double)h / 1e6, followers);
	}

	// What it came to, for the log. Cut short by the next request.
	if (followers == 0 || !have_memory) {
		return;
	}

	const int64_t applied_ns = os_monotonic_get_ns();
	while (os_monotonic_get_ns() - applied_ns < IPC_VIEW_SCALE_REPORT_NS) {
		os_nanosleep(IPC_VIEW_SCALE_POLL_NS);

		bool pending = false;
		os_thread_helper_lock(&s->view_scale_change.oth);
		pending =
		    s->view_scale_change.pending || !os_thread_helper_is_running_locked(&s->view_scale_change.oth);
		os_thread_helper_unlock(&s->view_scale_change.oth);
		if (pending) {
			return;
		}
	}

	uint64_t free_after = 0;
	if (view_scale_get_free_gpu_memory(s, &free_after)) {
		// Without the stop this is the measure of what the apps use per unit of pixel count.
		const double units = view_scale_unit(effective) - view_scale_unit(from);
		const bool took = units > 0.0 && free_after < free_before;
		const bool gave = units < 0.0 && free_after > free_before;
		const uint64_t bytes = took ? free_before - free_after : (gave ? free_after - free_before : 0);
		if (!dipped && fabs(units) >= IPC_VIEW_SCALE_MIN_MEASURE_UNITS &&
		    bytes >= IPC_VIEW_SCALE_MIN_MEASURE_BYTES) {
			s->view_scale_change.bytes_per_scale_unit = (double)bytes / fabs(units);
		}

		const bool less = free_base >= free_after;
		IPC_INFO(s, "Default view scale %.0f%%: %.1f GiB of GPU memory free now, %.1f GiB %s than %s.",
		         effective, bytes_to_gib(free_after),
		         bytes_to_gib(less ? free_base - free_after : free_after - free_base), less ? "less" : "more",
		         dipped ? "at the low resolution" : "before the change");
	}
}

static void *
view_scale_change_thread(void *ptr)
{
	struct ipc_server *s = (struct ipc_server *)ptr;
	struct os_thread_helper *oth = &s->view_scale_change.oth;

	os_thread_name_self("View Scale");

	os_thread_helper_lock(oth);

	while (os_thread_helper_is_running_locked(oth)) {
		if (!s->view_scale_change.pending) {
			os_thread_helper_wait_locked(oth);
			continue;
		}

		// Wait for the requests to stop coming.
		const int64_t now_ns = os_monotonic_get_ns();
		if (now_ns - s->view_scale_change.requested_ns < IPC_VIEW_SCALE_DEBOUNCE_NS) {
			os_thread_helper_unlock(oth);
			os_nanosleep(IPC_VIEW_SCALE_POLL_NS);
			os_thread_helper_lock(oth);
			continue;
		}

		const float target = s->view_scale_change.requested_percent;
		const int64_t requested_ns = s->view_scale_change.requested_ns;
		s->view_scale_change.pending = false;

		os_thread_helper_unlock(oth);
		view_scale_change_run(s, target, requested_ns);
		os_thread_helper_lock(oth);
	}

	os_thread_helper_unlock(oth);

	return NULL;
}

xrt_result_t
ipc_server_get_default_view_scale(struct ipc_server *s, float *out_percent)
{
	os_thread_helper_lock(&s->view_scale_change.oth);
	*out_percent = s->view_scale_change.reported_percent;
	os_thread_helper_unlock(&s->view_scale_change.oth);

	return XRT_SUCCESS;
}

/*!
 * Ask for a default view scale: @p by_hand for one that was set from outside,
 * which is the one to go back to, not for one dynamic resolution picked.
 */
static xrt_result_t
view_scale_request(struct ipc_server *s, float percent, bool by_hand)
{
	if (!isfinite(percent) || percent < IPC_VIEW_SCALE_MIN_PERCENT || percent > IPC_VIEW_SCALE_MAX_PERCENT) {
		IPC_WARN(s, "View scale %.1f%% out of range [%.0f, %.0f]", percent, IPC_VIEW_SCALE_MIN_PERCENT,
		         IPC_VIEW_SCALE_MAX_PERCENT);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	os_thread_helper_lock(&s->view_scale_change.oth);

	const bool started = s->view_scale_change.started;
	s->view_scale_change.reported_percent = percent;
	if (by_hand) {
		s->view_scale_change.manual_percent = percent;
	}
	if (started) {
		s->view_scale_change.requested_percent = percent;
		s->view_scale_change.requested_ns = os_monotonic_get_ns();
		s->view_scale_change.pending = true;
		os_thread_helper_signal_locked(&s->view_scale_change.oth);
	}

	os_thread_helper_unlock(&s->view_scale_change.oth);

	IPC_DEBUG(s, "Default view scale %.1f%% requested", percent);

	// No worker: at once, as it comes.
	if (!started) {
		view_scale_apply_to_followers(s, percent, true);
		IPC_INFO(s, "Default view scale set to %.1f%%", percent);
	}

	return XRT_SUCCESS;
}

xrt_result_t
ipc_server_set_default_view_scale(struct ipc_server *s, float percent)
{
	return view_scale_request(s, percent, true);
}

/*
 *
 * Dynamic resolution.
 *
 */

//! The frame count of the app that was looked at last, to tell what came since.
struct dynres_last
{
	bool valid;
	uint32_t app_id;
	struct xrt_compositor_frame_stats stats;
};

/*!
 * What the main app rendered since the last call, the scale it has and how
 * busy the GPU is.
 */
static void
dynres_take_sample(struct ipc_server *s,
                   struct dynres_last *last,
                   struct u_gpu_load *gpu_load,
                   struct ipc_dynres_sample *out_sample)
{
	struct xrt_compositor_frame_stats stats = {0};
	bool present = false;
	uint32_t app_id = 0;

	os_mutex_lock(&s->global_state.lock);

	const float scale = s->client_defaults.view_scale_percent;
	const int index = s->global_state.active_client_index;

	if (index >= 0 && s->xsysc != NULL) {
		volatile struct ipc_client_state *ics = &s->threads[index].ics;

		// Not one with a size of its own: the default scale does nothing for it.
		if (ics->server_thread_index >= 0 && ics->xc != NULL && ics->client_state.session_active &&
		    !ics->view_config_overridden) {
			present = xrt_syscomp_get_frame_stats(s->xsysc, ics->xc, &stats) == XRT_SUCCESS;
			app_id = ics->client_state.id;
		}
	}

	os_mutex_unlock(&s->global_state.lock);

	os_thread_helper_lock(&s->view_scale_change.oth);
	const float manual = s->view_scale_change.manual_percent;
	os_thread_helper_unlock(&s->view_scale_change.oth);

	*out_sample = (struct ipc_dynres_sample){
	    .now_ns = os_monotonic_get_ns(),
	    .app_present = present,
	    .app_id = app_id,
	    .scale_percent = scale,
	    .start_percent = manual,
	    .gpu_load = -1.0f,
	};

	float load = 0.0f;
	if (u_gpu_load_get(gpu_load, &load)) {
		out_sample->gpu_load = load;
	}

	if (!present) {
		last->valid = false;
		return;
	}

	// The first look at this app, or at a new session of it: nothing to compare with yet.
	const bool same = last->valid && last->app_id == app_id && stats.frame_count >= last->stats.frame_count;
	if (same) {
		out_sample->frames = (uint32_t)(stats.frame_count - last->stats.frame_count);
	}

	if (stats.display_period_ns > 0) {
		const uint32_t divisor = stats.frame_divisor > 0 ? stats.frame_divisor : 1;
		out_sample->display_fps =
		    (float)((double)U_TIME_1S_IN_NS / ((double)stats.display_period_ns * (double)divisor));
	}

	last->valid = true;
	last->app_id = app_id;
	last->stats = stats;
}

//! Sleep until signalled, but not longer than @p ns. Call with the lock held.
static void
dynres_wait_locked(struct os_thread_helper *oth, int64_t ns)
{
#ifdef XRT_OS_WINDOWS
	os_thread_helper_unlock(oth);
	os_nanosleep(ns);
	os_thread_helper_lock(oth);
#else
	struct timespec until;
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(ns / U_TIME_1S_IN_NS);
	until.tv_nsec += (long)(ns % U_TIME_1S_IN_NS);
	if (until.tv_nsec >= U_TIME_1S_IN_NS) {
		until.tv_sec++;
		until.tv_nsec -= U_TIME_1S_IN_NS;
	}

	pthread_cond_timedwait(&oth->cond, &oth->mutex, &until);
#endif
}

static void *
dynres_thread(void *ptr)
{
	struct ipc_server *s = (struct ipc_server *)ptr;
	struct os_thread_helper *oth = &s->dynres.oth;

	os_thread_name_self("Dynamic Res");

	struct ipc_dynres dynres = {0};
	struct dynres_last last = {0};
	int64_t last_tick_ns = 0;

	// Opened when it is first needed, and kept.
	struct u_gpu_load *gpu_load = NULL;
	bool gpu_load_tried = false;

	os_thread_helper_lock(oth);

	while (os_thread_helper_is_running_locked(oth)) {
		const struct ipc_dynres_settings settings = s->dynres.settings;
		const bool suspended = s->dynres.suspended;

		// Nothing to do: asleep until that changes, nothing is looked at.
		if (!settings.enabled || suspended) {
			U_ZERO(&dynres);
			U_ZERO(&last);
			s->dynres.state = settings.enabled ? IPC_DYNRES_STATE_SUSPENDED : IPC_DYNRES_STATE_OFF;
			s->dynres.fps = 0.0f;
			s->dynres.load = 0.0f;
			os_thread_helper_wait_locked(oth);
			continue;
		}

		// Woken early by a change of the settings: the look is not due yet.
		const int64_t since_ns = os_monotonic_get_ns() - last_tick_ns;
		if (since_ns < IPC_DYNRES_TICK_NS) {
			dynres_wait_locked(oth, IPC_DYNRES_TICK_NS - since_ns);
			continue;
		}

		os_thread_helper_unlock(oth);

		if (!gpu_load_tried) {
			char name[128] = {0};
			gpu_load_tried = true;
			gpu_load = u_gpu_load_create(name, sizeof(name));
			if (gpu_load != NULL) {
				IPC_INFO(s, "Dynamic resolution goes by the load of %s.", name);
			} else {
				IPC_WARN(s,
				         "Dynamic resolution does nothing: there is no way to read how busy the GPU "
				         "is (only NVIDIA's NVML is known).");
			}
		}

		struct ipc_dynres_sample sample;
		struct ipc_dynres_decision decision;
		dynres_take_sample(s, &last, gpu_load, &sample);
		last_tick_ns = sample.now_ns;
		ipc_dynres_tick(&dynres, &settings, false, &sample, &decision);

		if (decision.text[0] != '\0') {
			IPC_INFO(s, "%s", decision.text);
		}
		if (decision.change) {
			view_scale_request(s, decision.percent, false);
		}

		os_thread_helper_lock(oth);

		s->dynres.state = dynres.state;
		s->dynres.fps = dynres.fps;
		s->dynres.load = dynres.load;
	}

	os_thread_helper_unlock(oth);

	u_gpu_load_destroy(&gpu_load);

	return NULL;
}

xrt_result_t
ipc_server_get_dynamic_resolution(struct ipc_server *s, struct ipc_dynamic_resolution *out_dynres)
{
	os_thread_helper_lock(&s->dynres.oth);

	*out_dynres = (struct ipc_dynamic_resolution){
	    .enabled = s->dynres.settings.enabled,
	    .suspended = s->dynres.suspended,
	    .target_fps = s->dynres.settings.target_fps,
	    .min_percent = s->dynres.settings.min_percent,
	    .max_percent = s->dynres.settings.max_percent,
	    .lower_after_s = s->dynres.settings.lower_after_s,
	    .raise_after_s = s->dynres.settings.raise_after_s,
	    .gpu_target_percent = s->dynres.settings.gpu_target_percent,
	    .state = (uint32_t)s->dynres.state,
	    .fps = s->dynres.fps,
	    .gpu_load_percent = s->dynres.load * 100.0f,
	};

	// Before the thread got to say so itself.
	if (!s->dynres.settings.enabled) {
		out_dynres->state = (uint32_t)IPC_DYNRES_STATE_OFF;
	} else if (s->dynres.suspended) {
		out_dynres->state = (uint32_t)IPC_DYNRES_STATE_SUSPENDED;
	}

	os_thread_helper_unlock(&s->dynres.oth);

	return XRT_SUCCESS;
}

xrt_result_t
ipc_server_set_dynamic_resolution(struct ipc_server *s, const struct ipc_dynamic_resolution *dynres)
{
	struct ipc_dynres_settings settings = {
	    .enabled = dynres->enabled,
	    .target_fps = dynres->target_fps,
	    .min_percent = dynres->min_percent,
	    .max_percent = dynres->max_percent,
	    .lower_after_s = dynres->lower_after_s,
	    .raise_after_s = dynres->raise_after_s,
	    .gpu_target_percent = dynres->gpu_target_percent,
	};

	if (!ipc_dynres_sanitize_settings(&settings)) {
		IPC_WARN(s, "Dynamic resolution settings that are not numbers");
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	os_thread_helper_lock(&s->dynres.oth);

	const struct ipc_dynres_settings old = s->dynres.settings;
	const bool suspended = s->dynres.suspended;
	s->dynres.settings = settings;
	os_thread_helper_signal_locked(&s->dynres.oth);

	os_thread_helper_unlock(&s->dynres.oth);

	// A slider that is dragged sets these many times: only turning it on or off is worth a line.
	if (old.enabled != settings.enabled) {
		IPC_INFO(s,
		         "Dynamic resolution %s: target %.0f fps, scale %.0f%% to %.0f%%, lower after %.1f s, raise "
		         "after %.1f s, GPU up to %.0f%% busy.",
		         settings.enabled ? "on" : "off", settings.target_fps, settings.min_percent,
		         settings.max_percent, settings.lower_after_s, settings.raise_after_s,
		         settings.gpu_target_percent);
	} else {
		IPC_DEBUG(s,
		          "Dynamic resolution settings: target %.0f fps, scale %.0f%% to %.0f%%, lower after %.1f s, "
		          "raise after %.1f s, GPU up to %.0f%% busy.",
		          settings.target_fps, settings.min_percent, settings.max_percent, settings.lower_after_s,
		          settings.raise_after_s, settings.gpu_target_percent);
	}

	// Turned off: back to the scale that was set by hand. Not while something else has the scale.
	if (old.enabled && !settings.enabled && !suspended) {
		os_thread_helper_lock(&s->view_scale_change.oth);
		const float manual = s->view_scale_change.manual_percent;
		const float reported = s->view_scale_change.reported_percent;
		os_thread_helper_unlock(&s->view_scale_change.oth);

		if (manual != reported) {
			IPC_INFO(s, "Dynamic resolution off: %.0f%% -> %.0f%%, the scale that was set by hand.",
			         reported, manual);
			view_scale_request(s, manual, false);
		}
	}

	return XRT_SUCCESS;
}

xrt_result_t
ipc_server_set_dynamic_resolution_suspended(struct ipc_server *s, bool suspended)
{
	os_thread_helper_lock(&s->dynres.oth);

	const bool was = s->dynres.suspended;
	s->dynres.suspended = suspended;
	os_thread_helper_signal_locked(&s->dynres.oth);

	os_thread_helper_unlock(&s->dynres.oth);

	if (was != suspended) {
		IPC_INFO(s, "Dynamic resolution %s.",
		         suspended ? "suspended: the scale is left alone" : "no longer suspended");
	}

	return XRT_SUCCESS;
}

void
ipc_server_apply_default_view_scale_to_new_app_system(volatile struct ipc_client_state *ics,
                                                      struct xrt_app_system *xasys)
{
	struct ipc_server *s = ics->server;

	os_mutex_lock(&s->global_state.lock);

	float percent = s->client_defaults.view_scale_percent;

	/*
	 * Nothing to do at 100%, the client uses the system recommendation.
	 * Otherwise seed the recommendation, this happens before the client
	 * creating the app system has read any view configuration, so even
	 * apps that only read the size once at startup get it.
	 */
	if (!ics->view_config_overridden && percent != 100.0f) {
		apply_view_scale_to_app_system_locked(s, xasys, percent);

		/*
		 * Drop the changed events queued by the above, nothing has been
		 * read yet so there is nothing changed to tell the app about. The
		 * app system was just created and isn't visible to the client yet,
		 * so these are the only events in the queue.
		 */
		struct xrt_app_system_event xasyse;
		do {
			xasyse.type = XRT_APP_SYSTEM_EVENT_NONE;
			if (xrt_app_system_poll_events(xasys, &xasyse) != XRT_SUCCESS) {
				break;
			}
		} while (xasyse.type != XRT_APP_SYSTEM_EVENT_NONE);
	}

	os_mutex_unlock(&s->global_state.lock);
}

xrt_result_t
ipc_server_get_default_frame_divisor(struct ipc_server *s, uint32_t *out_divisor)
{
	os_mutex_lock(&s->global_state.lock);
	*out_divisor = s->client_defaults.frame_divisor;
	os_mutex_unlock(&s->global_state.lock);

	return XRT_SUCCESS;
}

xrt_result_t
ipc_server_set_default_frame_divisor(struct ipc_server *s, uint32_t divisor)
{
	if (divisor < 1 || divisor > U_PACING_APP_MAX_FRAME_DIVISOR) {
		IPC_WARN(s, "Frame divisor %u out of range [1, %u]", divisor, U_PACING_APP_MAX_FRAME_DIVISOR);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	os_mutex_lock(&s->global_state.lock);

	s->client_defaults.frame_divisor = divisor;

	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *ics = &s->threads[i].ics;

		// Not running, or the user picked a divisor for this client.
		if (ics->server_thread_index < 0 || ics->frame_divisor_override != 0) {
			continue;
		}

		apply_frame_divisor_to_client_locked(s, ics);
	}

	os_mutex_unlock(&s->global_state.lock);

	IPC_INFO(s, "Default frame divisor set to %u", divisor);

	return XRT_SUCCESS;
}

xrt_result_t
ipc_server_set_client_frame_divisor(struct ipc_server *s, uint32_t client_id, uint32_t divisor)
{
	if (divisor > U_PACING_APP_MAX_FRAME_DIVISOR) {
		IPC_WARN(s, "Frame divisor %u out of range [0, %u]", divisor, U_PACING_APP_MAX_FRAME_DIVISOR);
		return XRT_ERROR_INVALID_ARGUMENT;
	}

	os_mutex_lock(&s->global_state.lock);

	volatile struct ipc_client_state *ics = find_client_locked(s, client_id);
	if (ics == NULL) {
		os_mutex_unlock(&s->global_state.lock);
		return XRT_ERROR_IPC_FAILURE;
	}

	// Zero clears the override.
	ics->frame_divisor_override = divisor;
	apply_frame_divisor_to_client_locked(s, ics);

	os_mutex_unlock(&s->global_state.lock);

	return XRT_SUCCESS;
}

void
ipc_server_apply_frame_divisor_to_new_compositor(volatile struct ipc_client_state *ics)
{
	struct ipc_server *s = ics->server;

	os_mutex_lock(&s->global_state.lock);
	apply_frame_divisor_to_client_locked(s, ics);
	os_mutex_unlock(&s->global_state.lock);
}

void
ipc_server_activate_session(volatile struct ipc_client_state *ics)
{
	struct ipc_server *s = ics->server;

	// Already active, noop.
	if (ics->client_state.session_active) {
		return;
	}

	assert(ics->server_thread_index >= 0);

	// Multiple threads could call this at the same time.
	os_mutex_lock(&s->global_state.lock);

	ics->client_state.session_active = true;

	if (ics->client_state.session_overlay) {
		// For new active overlay sessions only update this session.
		handle_focused_client_events(ics, s->global_state.active_client_index,
		                             s->global_state.last_active_client_index);
		handle_overlay_client_events(ics, s->global_state.active_client_index,
		                             s->global_state.last_active_client_index);
	} else {
		// Update active client
		set_active_client_locked(s, ics->client_state.id);
	}

	os_mutex_unlock(&s->global_state.lock);
}

void
ipc_server_deactivate_session(volatile struct ipc_client_state *ics)
{
	struct ipc_server *s = ics->server;

	// Multiple threads could call this at the same time.
	os_mutex_lock(&s->global_state.lock);

	ics->client_state.session_active = false;

	update_server_state_locked(s);

	os_mutex_unlock(&s->global_state.lock);
}

void
ipc_server_update_state(struct ipc_server *s)
{
	// Multiple threads could call this at the same time.
	os_mutex_lock(&s->global_state.lock);

	update_server_state_locked(s);

	os_mutex_unlock(&s->global_state.lock);
}

void
ipc_server_handle_failure(struct ipc_server *vs)
{
	// Right now handled just the same as a graceful shutdown.
	vs->running = false;
}

void
ipc_server_handle_shutdown_signal(struct ipc_server *vs)
{
	vs->running = false;
}

void
ipc_server_handle_client_connected(struct ipc_server *vs, xrt_ipc_handle_t ipc_handle)
{
	volatile struct ipc_client_state *ics = NULL;
	int32_t cs_index = -1;

	os_mutex_lock(&vs->global_state.lock);

	// Increment the connected client counter
	vs->global_state.connected_client_count++;

	// A client connected, so we're no longer in a delayed exit state
	// (The delay thread will still check the client count before exiting)
	vs->last_client_disconnect_ns = 0;

	// find the next free thread in our array (server_thread_index is -1)
	// and have it handle this connection
	for (uint32_t i = 0; i < IPC_MAX_CLIENTS; i++) {
		volatile struct ipc_client_state *_cs = &vs->threads[i].ics;
		if (_cs->server_thread_index < 0) {
			ics = _cs;
			cs_index = i;
			break;
		}
	}
	if (ics == NULL) {
		xrt_ipc_handle_close(ipc_handle);

		// Unlock when we are done.
		os_mutex_unlock(&vs->global_state.lock);

		U_LOG_E("Max client count reached!");
		return;
	}

	struct ipc_thread *it = &vs->threads[cs_index];
	if (it->state != IPC_THREAD_READY && it->state != IPC_THREAD_STOPPING) {
		// we should not get here
		xrt_ipc_handle_close(ipc_handle);

		// Unlock when we are done.
		os_mutex_unlock(&vs->global_state.lock);

		U_LOG_E("Client state management error!");
		return;
	}

	if (it->state != IPC_THREAD_READY) {
		os_thread_join(&it->thread);
		os_thread_destroy(&it->thread);
		it->state = IPC_THREAD_READY;
	}

	it->state = IPC_THREAD_STARTING;

	// Allocate a new ID, avoid zero.
	uint32_t id = allocate_id_locked(vs);

	// Reset everything.
	U_ZERO((struct ipc_client_state *)ics);

	// Set state.
	ics->local_space_overseer_index = UINT32_MAX;
	ics->client_state.id = id;
	ics->imc.ipc_handle = ipc_handle;
	ics->server = vs;
	ics->server_thread_index = cs_index;

	ics->plane_detection_size = 0;
	ics->plane_detection_count = 0;
	ics->plane_detection_ids = NULL;
	ics->plane_detection_xdev = NULL;

	xrt_result_t xret = init_shm_and_instance_state(vs, ics);
	if (xret != XRT_SUCCESS) {

		// Unlock when we are done.
		os_mutex_unlock(&vs->global_state.lock);

		U_LOG_E("Failed to allocate shared memory!");
		return;
	}

	os_thread_start(&it->thread, ipc_server_client_thread, (void *)ics);

	// Unlock when we are done.
	os_mutex_unlock(&vs->global_state.lock);
}

xrt_result_t
ipc_server_get_system_properties(struct ipc_server *vs, struct xrt_system_properties *out_properties)
{
	memcpy(out_properties, &vs->xsys->properties, sizeof(*out_properties));
	return XRT_SUCCESS;
}

int
ipc_server_main_common(const struct ipc_server_main_info *ismi,
                       const struct ipc_server_callbacks *callbacks,
                       void *data)
{
	xrt_result_t xret = XRT_SUCCESS;
	int ret = -1;

	// Get log level first.
	enum u_logging_level log_level = debug_get_log_option_ipc_log();

	// Log very early who we are.
	U_LOG_IFL_I(log_level, "%s '%s' starting up...", u_runtime_description, u_git_tag);

#ifndef XRT_OS_ANDROID
	if (ismi->socket_filename == NULL || ismi->pid_filename == NULL) {
		U_LOG_IFL_E(log_level, "Both socket_filename and pid_filename must be set in ipc_server_main_info!");
		callbacks->init_failed(XRT_ERROR_INVALID_ARGUMENT, data);
		return -1;
	}

	U_LOG_IFL_I(log_level, "Using socket '%s' and pidfile '%s'", ismi->socket_filename, ismi->pid_filename);
#endif

	// Allocate the server itself.
	struct ipc_server *s = U_TYPED_CALLOC(struct ipc_server);

	// Can be set by either.
	s->no_stdin = ismi->no_stdin || debug_get_bool_option_no_stdin();

#ifdef XRT_OS_WINDOWS
	timeBeginPeriod(1);

	// Windows 11 ignores timeBeginPeriod if the process isn't visible or audible.
	PROCESS_POWER_THROTTLING_STATE throttling = {
	    .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
	    .ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
	    .StateMask = 0,
	};
	if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling))) {
		DWORD err = GetLastError();
		U_LOG_IFL_I(log_level,
		            "SetProcessInformation(ProcessPowerThrottling) failed (expected before Windows 11): %lu %s",
		            err, ipc_winerror(err));
	}
#endif

	/*
	 * Need to create early before any vars are added. Not created in
	 * init_all since that function is shared with Android and the debug
	 * GUI isn't supported on Android.
	 */
	u_debug_gui_create(&ismi->udgci, &s->debug_gui);

	xret = init_all(s, log_level, callbacks, data, ismi);
	U_LOG_CHK_ONLY_PRINT(log_level, xret, "init_all");
	if (xret != XRT_SUCCESS) {
		// Propagate the failure.
		callbacks->init_failed(xret, data);
		u_debug_gui_stop(&s->debug_gui);
		free(s);
		return -1;
	}

	// Tell the callbacks we are entering the main-loop.
	callbacks->mainloop_entering(s, s->xinst, data);

	// Early init the system. If not available now, will try again per client request.
	xret = ipc_server_init_system_if_available_locked( //
	    s,                                             //
	    NULL,                                          // optional - ics
	    NULL);                                         // optional - out_available
	if (xret != XRT_SUCCESS) {
		U_LOG_CHK_ONLY_PRINT(log_level, xret, "ipc_server_init_system_if_available_locked");
	}
	ipc_server_apply_kept_settings_to_system(s);

	// Start the debug UI now (if enabled).
	u_debug_gui_start(s->debug_gui, s->xinst, s->xsysd);

	// Main loop.
	ret = main_loop(s);

	// Tell the callbacks we are leaving the main-loop.
	callbacks->mainloop_leaving(s, s->xinst, data);

	// Stop the UI before tearing everything down.
	u_debug_gui_stop(&s->debug_gui);

	// Done after UI stopped.
	teardown_all(s);
	free(s);

#ifdef XRT_OS_WINDOWS
	timeEndPeriod(1);
#endif

	U_LOG_IFL_I(log_level, "Server exiting: '%i'", ret);

	return ret;
}

int
ipc_server_stop(struct ipc_server *s)
{
	s->running = false;
	return 0;
}

#ifndef XRT_OS_ANDROID

static void
init_failed(xrt_result_t xret, void *data)
{
#ifdef XRT_OS_LINUX
	// Print information how to debug issues.
	print_linux_end_user_failed_information(debug_get_log_option_ipc_log());
#endif
}

static void
mainloop_entering(struct ipc_server *s, struct xrt_instance *xinst, void *data)
{
#ifdef XRT_OS_LINUX
	// Print a very clear service started message.
	print_linux_end_user_started_information(s->log_level);
#endif
}

static void
mainloop_leaving(struct ipc_server *s, struct xrt_instance *xinst, void *data)
{
	// No-op
}

void
client_connected(struct ipc_server *s, uint32_t client_id, void *data)
{
	IPC_INFO(s, "Client %u connected", client_id);
}

void
client_disconnected(struct ipc_server *s, uint32_t client_id, void *data)
{
	IPC_INFO(s, "Client %u disconnected", client_id);
}

int
ipc_server_main(int argc, char **argv, const struct ipc_server_main_info *ismi)
{
	const struct ipc_server_callbacks callbacks = {
	    .init_failed = init_failed,
	    .mainloop_entering = mainloop_entering,
	    .mainloop_leaving = mainloop_leaving,
	    .client_connected = client_connected,
	    .client_disconnected = client_disconnected,
	};

	return ipc_server_main_common(ismi, &callbacks, NULL);
}

#endif // !XRT_OS_ANDROID
