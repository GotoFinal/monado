// Copyright 2020-2023, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Common server side code.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @ingroup ipc_server
 */

#pragma once

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_limits.h"
#include "xrt/xrt_space.h"
#include "xrt/xrt_system.h"

#include "os/os_threading.h"

#include "util/u_logging.h"
#include "util/u_hashmap.h"

#include "shared/ipc_protocol.h"
#include "shared/ipc_message_channel.h"

#include "ipc_server_interface.h"
#include "ipc_server_settings.h"
#include "ipc_server_dynamic_resolution.h"

#include <stdio.h>


#ifdef __cplusplus
extern "C" {
#endif

/*
 *
 * Logging
 *
 */

#define IPC_TRACE(d, ...) U_LOG_IFL_T(d->log_level, __VA_ARGS__)
#define IPC_DEBUG(d, ...) U_LOG_IFL_D(d->log_level, __VA_ARGS__)
#define IPC_INFO(d, ...) U_LOG_IFL_I(d->log_level, __VA_ARGS__)
#define IPC_WARN(d, ...) U_LOG_IFL_W(d->log_level, __VA_ARGS__)
#define IPC_ERROR(d, ...) U_LOG_IFL_E(d->log_level, __VA_ARGS__)

#define IPC_CHK_AND_RET(S, ...) U_LOG_CHK_AND_RET((S)->log_level, __VA_ARGS__)
#define IPC_CHK_WITH_GOTO(S, ...) U_LOG_CHK_WITH_GOTO((S)->log_level, __VA_ARGS__)
#define IPC_CHK_WITH_RET(S, ...) U_LOG_CHK_WITH_RET((S)->log_level, __VA_ARGS__)
#define IPC_CHK_ONLY_PRINT(S, ...) U_LOG_CHK_ONLY_PRINT((S)->log_level, __VA_ARGS__)
#define IPC_CHK_ALWAYS_RET(S, ...) U_LOG_CHK_ALWAYS_RET((S)->log_level, __VA_ARGS__)


/*
 *
 * Structs
 *
 */

#define IPC_MAX_CLIENT_BODY_TRACKERS 16
#define IPC_MAX_CLIENT_HAND_TRACKERS 16
#define IPC_MAX_CLIENT_APP_INSTANCES 4
#define IPC_MAX_CLIENT_APP_SYSTEMS (IPC_MAX_CLIENT_APP_INSTANCES * 4)
#define IPC_MAX_CLIENT_IO_CACHES 16
#define IPC_MAX_CLIENT_SEMAPHORES 8
#define IPC_MAX_CLIENT_SWAPCHAINS (XRT_MAX_LAYERS * 2)
#define IPC_MAX_CLIENT_ALLOCATION_COLLECTIONS IPC_MAX_CLIENT_SWAPCHAINS
#define IPC_MAX_CLIENT_SPACES 128
#define IPC_MAX_CLIENT_FUTURES 128
//! Devices and io caches a client reads inputs from.
#define IPC_MAX_CLIENT_HELD_INPUT_SOURCES (XRT_SYSTEM_MAX_DEVICES + IPC_MAX_CLIENT_IO_CACHES)

struct xrt_instance;
struct xrt_body_tracker;
struct xrt_hand_tracker;
struct xrt_io_cache;
struct xrt_compositor;
struct xrt_app_system;
struct xrt_compositor_native;
struct xrt_allocation_collection;


/*!
 * Information about a single swapchain.
 *
 * @ingroup ipc_server
 */
struct ipc_swapchain_data
{
	uint32_t width;
	uint32_t height;
	uint64_t format;
	uint32_t image_count;

	bool active;
};

/*!
 * The input values a client is held at, for one device or io cache it reads
 * inputs from, see @ref IPC_IO_MODE_HOLD.
 *
 * @ingroup ipc_server
 */
struct ipc_held_inputs
{
	//! The xrt_device or xrt_io_cache, NULL if this slot is free.
	const void *source;
	//! The io cache's layout generation the values are for.
	uint64_t generation;
	uint32_t count;
	struct xrt_input *values;
	//! Per input, the io_hold_epoch of its category when its value was taken, zero if never.
	uint32_t *epochs;
};


/*!
 * Holds the state for a single client.
 *
 * @ingroup ipc_server
 */
struct ipc_client_state
{
	//! Link back to the main server.
	struct ipc_server *server;

	//! Has the system part of the shm initialized.
	bool has_init_shm_system;

	struct
	{
		/*!
		 * Allocation collections tracked for IPC by id (weak references;
		 * lifetime owned by e.g. swapchains on the server).
		 */
		struct xrt_allocation_collection *xacs[IPC_MAX_CLIENT_ALLOCATION_COLLECTIONS];

		/*!
		 * Array of tracking origins.
		 *
		 * We don't control the lifetime of the tracking origins,
		 * and we only access it from the per client thread,
		 * so we don't need to lock it.
		 */
		struct xrt_tracking_origin *xtracks[XRT_SYSTEM_MAX_DEVICES];

		/*!
		 * Array of devices.
		 *
		 * We don't control the lifetime of the devices,
		 * and we only access it from the per client thread,
		 * so we don't need to lock it.
		 */
		struct xrt_device *xdevs[XRT_SYSTEM_MAX_DEVICES];

		/*!
		 * Body trackers owned by this client.
		 */
		struct xrt_body_tracker *xbts[IPC_MAX_CLIENT_BODY_TRACKERS];

		/*!
		 * Hand trackers owned by this client.
		 */
		struct xrt_hand_tracker *xhts[IPC_MAX_CLIENT_HAND_TRACKERS];

		/*!
		 * Array of app instances owned by this client.
		 */
		struct xrt_app_instance *xainsts[IPC_MAX_CLIENT_APP_INSTANCES];

		/*!
		 * Array of app systems owned by this client.
		 */
		struct xrt_app_system *xasys[IPC_MAX_CLIENT_APP_SYSTEMS];

		/*!
		 * Input/output caches owned by this client.
		 */
		struct xrt_io_cache *xics[IPC_MAX_CLIENT_IO_CACHES];
	} objects;

	//! Session for this client.
	struct xrt_session *xs;

	//! Compositor for this client.
	struct xrt_compositor *xc;

	//! Number of swapchains in use by client
	uint32_t swapchain_count;

	//! Ptrs to the swapchains
	struct xrt_swapchain *xscs[IPC_MAX_CLIENT_SWAPCHAINS];

	//! Data for the swapchains.
	struct ipc_swapchain_data swapchain_data[IPC_MAX_CLIENT_SWAPCHAINS];

	//! Number of compositor semaphores in use by client
	uint32_t compositor_semaphore_count;

	//! Ptrs to the semaphores.
	struct xrt_compositor_semaphore *xcsems[IPC_MAX_CLIENT_SEMAPHORES];

	//! Ptrs to the futures.
	struct xrt_future *xfts[IPC_MAX_CLIENT_FUTURES];

	struct
	{
		uint32_t root;
		uint32_t local;
		uint32_t stage;
		uint32_t unbounded;
	} semantic_spaces;

	//! Number of spaces.
	uint32_t space_count;
	//! Index of localspace in ipc client.
	uint32_t local_space_index;
	//! Index of localspace in space overseer.
	uint32_t local_space_overseer_index;
	//! Index of localfloorspace in ipc client.
	uint32_t local_floor_space_index;
	//! Index of localfloorspace in space overseer.
	uint32_t local_floor_space_overseer_index;

	//! Ptrs to the spaces.
	struct xrt_space *xspcs[IPC_MAX_CLIENT_SPACES];

	//! Which of the references spaces is the client using.
	bool ref_space_used[XRT_SPACE_REFERENCE_TYPE_COUNT];

	//! Which of the device features is the client using.
	bool device_feature_used[XRT_DEVICE_FEATURE_MAX_ENUM];

	//! Socket fd used for client comms
	struct ipc_message_channel imc;

	struct ipc_app_state client_state;


	uint64_t plane_detection_size;
	uint64_t plane_detection_count;

	//! Array of plane detection ids with plane_detection_size entries.
	uint64_t *plane_detection_ids;

	//! Array of xrt_devices with plane_detection_size entries.
	struct xrt_device **plane_detection_xdev;

	int server_thread_index;

	xrt_shmem_handle_t ism_handle;

	/*!
	 * NemuriXR controller-pose freeze ("hold hands in place").
	 *
	 * When set (by another client via
	 * ipc_handle_system_set_client_controller_freeze targeting this client),
	 * hand-controller pose spaces this client locates are held at the pose
	 * the controller had on the freeze's rising edge, while every other
	 * client keeps tracking the same controllers live. What is held is the
	 * controller's own pose in its tracking origin's space, so the frozen
	 * hands still move with the playspace (tracking origin and reference
	 * space offsets), like the head and body they belong to.
	 *
	 * Only written by the per-client thread (locate/create_pose) except
	 * @ref freeze_controllers and @ref freeze_epoch which are flipped under
	 * the global lock by the controlling client, mirroring io_blocks.
	 */
	bool freeze_controllers;

	//! Bumped on each freeze ON; spaces re-capture when their stored epoch differs.
	uint32_t freeze_epoch;

	//! Per-space: is this a hand-controller (non-head) pose space.
	bool space_is_controller_pose[IPC_MAX_CLIENT_SPACES];

	//! Per-space: the controller and the pose of it a hand-controller pose space is.
	struct xrt_device *space_freeze_xdev[IPC_MAX_CLIENT_SPACES];
	enum xrt_input_name space_freeze_name[IPC_MAX_CLIENT_SPACES];

	//! Per-space: freeze epoch the snapshot below was captured at (0 = none).
	uint32_t space_freeze_epoch[IPC_MAX_CLIENT_SPACES];

	//! Per-space: the controller's held relation (in its tracking origin's
	//! space), located from in place of the live one while frozen.
	struct xrt_space_relation space_freeze_relation[IPC_MAX_CLIENT_SPACES];

	//! Set by system_set_client_controller_freeze; @ref freeze_controllers also follows a held pose mode.
	bool freeze_requested;

	/*!
	 * IO modes other clients asked for this one with system_set_client_io_modes,
	 * indexed by the asking client's server_thread_index, cleared when it
	 * disconnects. client_state.io_modes is what they come to with io_blocks.
	 * Protected by the global lock.
	 */
	struct ipc_client_io_modes io_mode_requests[IPC_MAX_CLIENTS];

	//! Per category: bumped each time it starts being held, so its inputs are taken again.
	uint32_t io_hold_epoch[IPC_IO_CATEGORY_COUNT];

	//! Held input values, only touched by this client's own thread.
	struct ipc_held_inputs held_inputs[IPC_MAX_CLIENT_HELD_INPUT_SOURCES];

	/*!
	 * A per-client recommended view config was set for this client (by
	 * monado-ctl or libmonado), so changes to the server's default view
	 * scale no longer apply to it. Protected by the global lock.
	 */
	bool view_config_overridden;

	/*!
	 * Per-client frame divisor override, zero means follow the server's
	 * default frame divisor. Protected by the global lock.
	 */
	uint32_t frame_divisor_override;
};

enum ipc_thread_state
{
	IPC_THREAD_READY,
	IPC_THREAD_STARTING,
	IPC_THREAD_RUNNING,
	IPC_THREAD_STOPPING,
};

struct ipc_thread
{
	struct os_thread thread;
	volatile enum ipc_thread_state state;
	volatile struct ipc_client_state ics;
};

/*!
 * Platform-specific mainloop object for the IPC server.
 *
 * Contents are essentially implementation details, but are listed in full here so they may be included by value in the
 * main ipc_server struct.
 *
 * @see ipc_design
 *
 * @ingroup ipc_server
 */
struct ipc_server_mainloop
{

#if defined(XRT_OS_ANDROID) || defined(XRT_OS_LINUX) || defined(XRT_DOXYGEN)
	//! For waiting on various events in the main thread.
	int epoll_fd;
#endif

#if defined(XRT_OS_ANDROID) || defined(XRT_DOXYGEN)
	/*!
	 * @name Android Mainloop Members
	 * @{
	 */

	//! File descriptor for the read end of our pipe for submitting new clients
	int pipe_read;

	/*!
	 * File descriptor for the write end of our pipe for submitting new clients
	 *
	 * Must hold client_push_mutex while writing.
	 */
	int pipe_write;

	/*!
	 * Mutex for being able to register oneself as a new client.
	 *
	 * Locked only by threads in `ipc_server_mainloop_add_fd()`.
	 *
	 * This must be locked first, and kept locked the entire time a client is attempting to register and wait for
	 * confirmation. It ensures no acknowledgements of acceptance are lost and moves the overhead of ensuring this
	 * to the client thread.
	 */
	pthread_mutex_t client_push_mutex;


	/*!
	 * The last client fd we accepted, to acknowledge client acceptance.
	 *
	 * Also used as a sentinel during shutdown.
	 *
	 * Must hold accept_mutex while writing.
	 */
	int last_accepted_fd;

	/*!
	 * Condition variable for accepting clients.
	 *
	 * Signalled when @ref last_accepted_fd is updated.
	 *
	 * Associated with @ref accept_mutex
	 */
	pthread_cond_t accept_cond;

	/*!
	 * Mutex for accepting clients.
	 *
	 * Locked by both clients and server: that is, by threads in `ipc_server_mainloop_add_fd()` and in the
	 * server/compositor thread in an implementation function called from `ipc_server_mainloop_poll()`.
	 *
	 * Exists to operate in conjunction with @ref accept_cond - it exists to make sure that the client can be woken
	 * when the server accepts it.
	 */
	pthread_mutex_t accept_mutex;


	/*! @} */
#define XRT_IPC_GOT_IMPL
#endif

#if (defined(XRT_OS_LINUX) && !defined(XRT_OS_ANDROID)) || defined(XRT_DOXYGEN)
	/*!
	 * @name Desktop Linux Mainloop Members
	 * @{
	 */

	//! Socket that we accept connections on.
	int listen_socket;

	//! Were we launched by socket activation, instead of explicitly?
	bool launched_by_socket;

	//! The socket filename we bound to, if any.
	char *socket_filename;

	/*! @} */

#define XRT_IPC_GOT_IMPL
#endif

#if defined(XRT_OS_WINDOWS) || defined(XRT_DOXYGEN)
	/*!
	 * @name Desktop Windows Mainloop Members
	 * @{
	 */

	//! Named Pipe that we accept connections on.
	HANDLE pipe_handle;

	//! Name of the Pipe that we accept connections on.
	char *pipe_name;

	/*! @} */

#define XRT_IPC_GOT_IMPL
#endif

#ifndef XRT_IPC_GOT_IMPL
#error "Need port"
#endif
};

/*!
 * De-initialize the mainloop object.
 * @public @memberof ipc_server_mainloop
 */
void
ipc_server_mainloop_deinit(struct ipc_server_mainloop *ml);

/*!
 * Initialize the mainloop object.
 *
 * @param ml              The mainloop to initialize.
 * @param socket_filename Socket filename (named pipe name on Windows) in the runtime dir, ignored on Android.
 * @param no_stdin        Don't listen on stdin for a request to stop the server.
 * @return <0 on error.
 * @public @memberof ipc_server_mainloop
 */
int
ipc_server_mainloop_init(struct ipc_server_mainloop *ml, const char *socket_filename, bool no_stdin);

/*!
 * @brief Poll the mainloop.
 *
 * Any errors are signalled by calling ipc_server_handle_failure()
 * @public @memberof ipc_server_mainloop
 */
void
ipc_server_mainloop_poll(struct ipc_server *vs, struct ipc_server_mainloop *ml);

/*!
 * Main IPC object for the server.
 *
 * @ingroup ipc_server
 */
struct ipc_server
{
	struct xrt_instance *xinst;

	//! Handle for the current process, e.g. pidfile on linux
	struct u_process *process;

	struct u_debug_gui *debug_gui;

	//! The @ref xrt_iface level system.
	struct xrt_system *xsys;

	//! System devices.
	struct xrt_system_devices *xsysd;

	//! Space overseer.
	struct xrt_space_overseer *xso;

	//! System compositor.
	struct xrt_system_compositor *xsysc;

	struct ipc_shared_memory *isms[IPC_MAX_CLIENTS];

	struct ipc_server_mainloop ml;

	// Is the mainloop supposed to run.
	volatile bool running;

	// Should we exit when a client disconnects.
	bool exit_on_disconnect;

	// Should we exit when no clients are connected.
	bool exit_when_idle;

	// Timestamp when last client disconnected (for exit_when_idle delay)
	uint64_t last_client_disconnect_ns;

	// How long to wait after all clients disconnect before exiting (in nanoseconds)
	uint64_t exit_when_idle_delay_ns;

	/*!
	 * Global start of time timestamp, the epoch of XrTime returned to apps.
	 * Offset 42 minutes into the past from the start of the runtime, so
	 * timestamps of events and other tracked data stay within the valid
	 * range of XrTime.
	 *
	 * Used as every client's xrt_instance::startup_timestamp, the OpenXR
	 * spec requires the same epoch for all simultaneous applications, see
	 * the "Time" section of the "Fundamentals" chapter (fundamentals-time).
	 */
	int64_t start_of_time_timestamp_ns;

	enum u_logging_level log_level;

	struct ipc_thread threads[IPC_MAX_CLIENTS];

	volatile uint32_t current_slot_index;

	//! Generator for IDs.
	uint32_t id_generator;

	struct
	{
		int active_client_index;
		int last_active_client_index;

		// Counter for total number of connected clients
		uint32_t connected_client_count;

		/*!
		 * Never hold this across client socket I/O (ipc_send, ipc_receive and
		 * the handle variants). Every client loop, new connections and the
		 * shutdown path that cancels blocked I/O take this lock, so a client
		 * that stops mid-message would stall the whole server.
		 */
		struct os_mutex lock;
	} global_state;

	/*!
	 * Callbacks for server events.
	 */
	const struct ipc_server_callbacks *callbacks;

	/*!
	 * User data passed to callbacks.
	 */
	void *callback_data;

	//! Disable listening on stdin for server stop.
	bool no_stdin;

	/*!
	 * Defaults applied to every client, changeable at runtime through
	 * monado-ctl or libmonado. Protected by the global lock.
	 */
	struct
	{
		/*!
		 * Render scale in percent of the pixel count of the system
		 * compositor's recommended view size, as in SteamVR: 100 means
		 * the plain system recommendation, 200 twice the pixels.
		 */
		float view_scale_percent;

		//! The app renders every Nth display frame, 1 means no cap.
		uint32_t frame_divisor;
	} client_defaults;

	/*!
	 * Changes of the default view scale are carried out by a worker
	 * thread, see ipc_server_set_default_view_scale. Protected by the
	 * lock of @ref oth, which is never held together with the global lock.
	 */
	struct
	{
		struct os_thread_helper oth;

		//! The worker thread runs, without it changes are applied at once.
		bool started;

		//! A request the worker has not picked up yet.
		bool pending;

		//! The latest request, in percent.
		float requested_percent;

		//! When the latest request came in.
		int64_t requested_ns;

		/*!
		 * What ipc_server_get_default_view_scale returns: the latest
		 * request while it is being carried out, then what was applied
		 * (lower than the request if it didn't fit into GPU memory).
		 */
		float reported_percent;

		/*!
		 * The scale that was last set by hand, which is not the one in
		 * use while dynamic resolution moves it.
		 */
		float manual_percent;

		/*!
		 * GPU memory the apps freed per unit of pixel count (the one at
		 * 100% is one unit) when the last change took them to the low
		 * resolution, zero until measured. Only used by the worker.
		 */
		double bytes_per_scale_unit;
	} view_scale_change;

	/*!
	 * Dynamic resolution, see ipc_server_set_dynamic_resolution: a thread
	 * that looks at the frames of the main app twice a second and asks
	 * for another default view scale when that is called for. It sleeps
	 * while there is nothing for it to do. Protected by the lock of
	 * @ref oth, which is never held together with another lock.
	 */
	struct
	{
		struct os_thread_helper oth;

		//! The thread runs, without it the settings are kept but nothing is done.
		bool started;

		struct ipc_dynres_settings settings;

		//! Told to leave the scale alone for now, see ipc_server_set_dynamic_resolution_suspended.
		bool suspended;

		//! What the thread last made of the app, for those who ask.
		enum ipc_dynres_state state;
		float fps;
		float load;
	} dynres;

	/*!
	 * What was last asked for of the settings that are changed while the
	 * service runs, read when it starts and written on every change.
	 */
	struct ipc_server_settings settings;

	//! Not zero once the kept settings of the system compositor were handed to it.
	xrt_atomic_s32_t settings_applied_to_system;
};

/*!
 * Hand the kept settings that are the system compositor's (colour gain,
 * supersample filter, refresh rate) to it, once, after it was created. Not
 * with the global lock held: a change of the refresh rate waits for the
 * render thread.
 *
 * @ingroup ipc_server
 */
void
ipc_server_apply_kept_settings_to_system(struct ipc_server *s);

/*!
 * Finish setting up the server by creating the system, compositor and devices.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_init_system_if_available_locked(struct ipc_server *s,
                                           volatile struct ipc_client_state *ics,
                                           bool *out_available);

/*!
 * Get the current state of a client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_client_app_state(struct ipc_server *s, uint32_t client_id, struct ipc_app_state *out_ias);

/*!
 * Set the new active client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_active_client(struct ipc_server *s, uint32_t client_id);

/*!
 * Toggle the io for this client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_toggle_io_client(struct ipc_server *s, uint32_t client_id);

/*!
 * Block certain types of IO for this client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_client_io_blocks(struct ipc_server *s, uint32_t client_id, const struct ipc_client_io_blocks *blocks);

/*!
 * Set the IO modes @p owner asks for the client @p client_id. They last until
 * changed or until @p owner disconnects; the strictest mode any client asks
 * for applies.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_client_io_modes(struct ipc_server *s,
                               volatile struct ipc_client_state *owner,
                               uint32_t client_id,
                               const struct ipc_client_io_modes *modes);

/*!
 * Drop the IO modes @p owner asked for any client, when it disconnects.
 * Called with the global lock held.
 *
 * @ingroup ipc_server
 */
void
ipc_server_drop_io_mode_requests_locked(struct ipc_server *s, volatile struct ipc_client_state *owner);

/*!
 * Zero the inputs whose mode is @ref IPC_IO_MODE_ZERO for this client and put
 * in the held values of those whose mode is @ref IPC_IO_MODE_HOLD, in place.
 * Per-client thread only.
 *
 * @param source     The xrt_device or xrt_io_cache the inputs are from.
 * @param generation The io cache's layout generation, zero for a device.
 *
 * @ingroup ipc_server
 */
void
ipc_server_client_filter_inputs(volatile struct ipc_client_state *ics,
                                const void *source,
                                uint64_t generation,
                                struct xrt_input *inputs,
                                uint32_t input_count);

/*!
 * Forget the held input values from @p source, NULL for all of them.
 * Per-client thread only.
 *
 * @ingroup ipc_server
 */
void
ipc_server_client_forget_held_inputs(volatile struct ipc_client_state *ics, const void *source);

/*!
 * Freeze (hold in place) or unfreeze the hand-controller poses delivered to this
 * client, while other clients keep tracking the same controllers live.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_client_controller_freeze(struct ipc_server *s, uint32_t client_id, bool freeze);

/*!
 * Remember whether the pose space in @p space_id is a hand-controller space that
 * @ref ipc_server_set_client_controller_freeze holds still. Per-client thread only.
 *
 * @ingroup ipc_server
 */
void
ipc_server_tag_controller_pose_space(volatile struct ipc_client_state *ics,
                                     uint32_t space_id,
                                     struct xrt_device *xdev,
                                     enum xrt_input_name name);

/*!
 * Get the session running state for this client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_client_session_running_state(struct ipc_server *s,
                                            uint32_t client_id,
                                            struct xrt_compositor_session_running_state *out_running_state);

/*!
 * Get the view configuration for this client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_client_view_config(struct ipc_server *s,
                                  uint32_t client_id,
                                  enum xrt_view_type view_type,
                                  struct xrt_view_config *out_default_view_config,
                                  struct xrt_recommended_view_config *out_recommended_view_config);

/*!
 * Set the recommended view configuration for this client.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_client_recommended_view_config(struct ipc_server *s,
                                              uint32_t client_id,
                                              enum xrt_view_type view_type,
                                              const struct xrt_recommended_view_config *recommended_view_config);

/*!
 * Get the default render scale (percent of the pixel count of the system
 * recommended view size) that is applied to clients.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_default_view_scale(struct ipc_server *s, float *out_percent);

/*!
 * Set the default render scale (percent of the pixel count of the system
 * recommended view size, 10 to 500), re-applied to all connected clients
 * without a per-client override, and to every client that connects afterwards.
 *
 * Returns at once, a worker thread carries the change out once no new request
 * has come in for a moment (a slider being dragged is one change, not one per
 * step). Apps allocate their new render targets before they free the old
 * ones, so the worker first takes the clients to a low resolution, which also
 * tells it how much GPU memory they use per pixel, and then to the requested
 * one, or to the largest one that fits into the free GPU memory.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_default_view_scale(struct ipc_server *s, float percent);

/*!
 * The settings and the state of dynamic resolution.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_dynamic_resolution(struct ipc_server *s, struct ipc_dynamic_resolution *out_dynres);

/*!
 * Set dynamic resolution up (the fields that are only read and suspended are
 * not looked at). While it is on the service lowers the default view scale
 * when the main app is below the frame rate for long enough and the GPU is
 * what holds it back, and raises it when the GPU has room for long enough,
 * between the two scales given. A scale set by hand with
 * @ref ipc_server_set_default_view_scale is where it goes on from, and is
 * what comes back when it is turned off.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_dynamic_resolution(struct ipc_server *s, const struct ipc_dynamic_resolution *dynres);

/*!
 * Have dynamic resolution leave the scale alone until told otherwise, for
 * something that wants a scale of its own for a while (a low one while the
 * user sleeps). Not kept over a restart, and without effect on whether it is
 * turned on.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_dynamic_resolution_suspended(struct ipc_server *s, bool suspended);

/*!
 * Seed a freshly created app system of a client with the server's default
 * render scale, called before the client gets to read any view configuration.
 *
 * @ingroup ipc_server
 */
void
ipc_server_apply_default_view_scale_to_new_app_system(volatile struct ipc_client_state *ics,
                                                      struct xrt_app_system *xasys);

/*!
 * Get the default frame divisor applied to clients.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_get_default_frame_divisor(struct ipc_server *s, uint32_t *out_divisor);

/*!
 * Set the default frame divisor, re-applied to all connected clients without a
 * per-client override, and to every client that creates a session afterwards.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_default_frame_divisor(struct ipc_server *s, uint32_t divisor);

/*!
 * Set the frame divisor for one client, zero clears the override so the client
 * follows the server default again.
 *
 * @ingroup ipc_server
 */
xrt_result_t
ipc_server_set_client_frame_divisor(struct ipc_server *s, uint32_t client_id, uint32_t divisor);

/*!
 * Apply the client's effective frame divisor to its compositor, called when
 * the client's session and compositor have been created.
 *
 * @ingroup ipc_server
 */
void
ipc_server_apply_frame_divisor_to_new_compositor(volatile struct ipc_client_state *ics);

/*!
 * Called by client threads to set a session to active.
 *
 * @ingroup ipc_server
 */
void
ipc_server_activate_session(volatile struct ipc_client_state *ics);

/*!
 * Called by client threads to set a session to deactivate.
 *
 * @ingroup ipc_server
 */
void
ipc_server_deactivate_session(volatile struct ipc_client_state *ics);

/*!
 * Called by client threads to recalculate active client.
 *
 * @ingroup ipc_server
 */
void
ipc_server_update_state(struct ipc_server *s);

/*!
 * Thread function for the client side dispatching.
 *
 * @ingroup ipc_server
 */
void *
ipc_server_client_thread(void *_ics);

/*!
 * This destroys the native compositor for this client and any extra objects
 * created from it, like all of the swapchains.
 */
void
ipc_server_client_destroy_session_and_compositor(volatile struct ipc_client_state *ics);

/*!
 * @defgroup ipc_server_internals Server Internals
 * @brief These are only called by the platform-specific mainloop polling code.
 * @ingroup ipc_server
 * @{
 */
/*!
 * Called when a client has connected, it takes the client's ipc handle.
 * Handles all things needed to be done for a client connecting, like starting
 * it's thread.
 *
 * @param vs         The IPC server.
 * @param ipc_handle Handle to communicate over.
 * @memberof ipc_server
 */
void
ipc_server_handle_client_connected(struct ipc_server *vs, xrt_ipc_handle_t ipc_handle);

/*!
 * Perform whatever needs to be done when the mainloop polling encounters a failure.
 * @memberof ipc_server
 */
void
ipc_server_handle_failure(struct ipc_server *vs);

/*!
 * Perform whatever needs to be done when the mainloop polling identifies that the server should be shut down.
 *
 * Does something like setting a flag or otherwise signalling for shutdown: does not itself explicitly exit.
 * @memberof ipc_server
 */
void
ipc_server_handle_shutdown_signal(struct ipc_server *vs);

xrt_result_t
ipc_server_get_system_properties(struct ipc_server *vs, struct xrt_system_properties *out_properties);
//! @}

/*
 *
 * Helpers
 *
 */

/*!
 * Get the data in the shared memory of the given client.
 */
static inline struct ipc_shared_memory *
get_ism(volatile struct ipc_client_state *ics)
{
	return ics->server->isms[ics->server_thread_index];
}

/*!
 * Get the handle for the shared memory of the given client.
 */
static inline xrt_shmem_handle_t
get_ism_handle(volatile struct ipc_client_state *ics)
{
	return ics->ism_handle;
}

#ifdef __cplusplus
}
#endif
