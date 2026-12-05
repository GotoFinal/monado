// Copyright 2020-2023, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared default implementation of the instance with compositor.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 */

#include "xrt/xrt_system.h"
#include "xrt/xrt_instance.h"
#include "xrt/xrt_config_drivers.h"

#include "util/u_misc.h"
#include "util/u_trace_marker.h"
#include "util/u_system_devices.h"
#include "util/u_system_helpers.h"

#include "b_system.h"
#include "b_body_tracker.h"
#include "b_hand_tracker.h"
#include "b_io_cache.h"

#include "target_builder_helpers.h"

#include "sdl_internal.h"

#if 0 && defined(XRT_BUILD_DRIVER_SIMULATED)
#include "simulated/simulated_interface.h"
#define USE_SIMULATED
#endif


/*
 *
 * System devices functions.
 *
 */

static xrt_result_t
sdl_system_devices_get_roles(struct xrt_system_devices *xsysd, struct xrt_system_roles *out_roles)
{
	struct xrt_system_roles roles = XRT_SYSTEM_ROLES_INIT;
	roles.generation_id = 1; // Never changes.

	*out_roles = roles;

	return XRT_SUCCESS;
}

static xrt_result_t
sdl_system_devices_create_body_tracker(struct xrt_system_devices *xsysd,
                                       const struct xrt_body_tracker_create_info *info,
                                       struct xrt_body_tracker **out_xbt)
{
	return b_body_tracker_create(xsysd, info, out_xbt);
}

static xrt_result_t
sdl_system_devices_create_hand_tracker(struct xrt_system_devices *xsysd,
                                       const struct xrt_hand_tracker_create_info *info,
                                       struct xrt_hand_tracker **out_xht)
{
	return b_hand_tracker_create(xsysd, info, out_xht);
}

static xrt_result_t
sdl_system_devices_create_io_cache(struct xrt_system_devices *xsysd,
                                   struct xrt_space_overseer *xso,
                                   struct xrt_io_cache **out_xic)
{
	return b_io_cache_create(xsysd, xso, out_xic);
}

static void
sdl_system_devices_node_break_apart(struct xrt_system_node *node)
{
	// NO-OP: Static SDL device has no threads or cross-component references to stop.
	(void)node;
}

static void
sdl_system_devices_node_destroy(struct xrt_system_node *node)
{
	struct sdl_program *sp = container_of(node, struct sdl_program, xsysd_node);
	struct xrt_system_devices *xsysd = &sp->xsysd_base;

	for (size_t i = 0; i < xsysd->static_xdev_count; i++) {
		xrt_device_destroy(&xsysd->static_xdevs[i]);
	}

	// We are part of sdl_program, do not free.
}


/*
 *
 * Instance functions.
 *
 */

static xrt_result_t
sdl_instance_get_prober(struct xrt_instance *xinst, struct xrt_prober **out_xp)
{
	return XRT_ERROR_PROBER_NOT_SUPPORTED;
}

static xrt_result_t
sdl_instance_create_system(struct xrt_instance *xinst,
                           struct xrt_system **out_xsys,
                           struct xrt_system_devices **out_xsysd,
                           struct xrt_space_overseer **out_xso,
                           struct xrt_system_compositor **out_xsysc)
{
	assert(out_xsys != NULL);
	assert(*out_xsys == NULL);
	assert(out_xsysd != NULL);
	assert(*out_xsysd == NULL);
	assert(out_xso != NULL);
	assert(*out_xso == NULL);
	assert(out_xsysc == NULL || *out_xsysc == NULL);

	struct sdl_program *sp = from_xinst(xinst);
	assert(sp->bsys != NULL); // Only one system can be created.

	struct xrt_system_compositor *xsysc = NULL;
	xrt_result_t xret = XRT_SUCCESS;
	if (out_xsysc != NULL) {
		xret = sdl_compositor_create_system(sp, &sp->bsys->ctx.base, &xsysc);
		U_LOG_CHK_WITH_GOTO(sp->log_level, xret, "sdl_compositor_create_system", err_destroy);
	}

	struct b_system *bsys = sp->bsys;
	sp->bsys = NULL;

	b_system_fill_properties(bsys, sp->xsysd_base.static_roles.head->str);
	if (xsysc != NULL) {
		// Tell the system about the system compositor.
		b_system_set_system_compositor(bsys, xsysc);
		*out_xsysc = xsysc;
	}

	*out_xsys = &bsys->base;
	*out_xsysd = &sp->xsysd_base;
	*out_xso = sp->xso;
	sp->xso = NULL;

	return XRT_SUCCESS;

err_destroy:
	b_system_destroy(&sp->bsys);
	sp->xso = NULL;

	return xret;
}

static void
sdl_instance_destroy(struct xrt_instance *xinst)
{
	struct sdl_program *sp = from_xinst(xinst);

	// Frees struct.
	sdl_program_plus_destroy(sp->spp);
}


/*
 *
 * Exported function(s).
 *
 */

void
sdl_system_init(struct sdl_program *sp)
{
	struct b_system *bsys = b_system_create();
	assert(bsys != NULL); // Should never fail.

	sp->bsys = bsys;
}

void
sdl_system_devices_init(struct sdl_program *sp)
{
	u_system_devices_populate_function_pointers(&sp->xsysd_base, sdl_system_devices_get_roles);
	sp->xsysd_base.create_body_tracker = sdl_system_devices_create_body_tracker;
	sp->xsysd_base.create_hand_tracker = sdl_system_devices_create_hand_tracker;
	sp->xsysd_base.create_io_cache = sdl_system_devices_create_io_cache;

#ifdef USE_SIMULATED
	const struct xrt_pose center = XRT_POSE_IDENTITY;
	struct xrt_device *head = simulated_hmd_create(SIMULATED_MOVEMENT_WOBBLE, &center);
#else
	struct xrt_device *head = &sp->xdev_base;
#endif

	// Setup the device base as the only device.
	sp->xsysd_base.static_xdevs[0] = head;
	sp->xsysd_base.static_xdev_count = 1;
	sp->xsysd_base.static_roles.head = head;

	u_system_devices_supported_from_static_roles(&sp->xsysd_base, &sp->xsysd_base.supported);

	sp->xsysd_node.break_apart = sdl_system_devices_node_break_apart;
	sp->xsysd_node.destroy = sdl_system_devices_node_destroy;
	XRT_MAYBE_UNUSED xrt_result_t xret = xrt_system_context_node_add(&sp->bsys->ctx.base, &sp->xsysd_node);
	assert(xret == XRT_SUCCESS);

	struct xrt_pose T_stage_local = XRT_POSE_IDENTITY;
	T_stage_local.position.y = 1.6;

	xret = t_builder_create_space_overseer_legacy( //
	    &sp->bsys->ctx.base,                       // xsctx
	    &sp->bsys->broadcast,                      // broadcast
	    head,                                      // head
	    NULL,                                      // eyes
	    NULL,                                      // left
	    NULL,                                      // right
	    NULL,                                      // gamepad
	    sp->xsysd_base.static_xdevs,               // xdevs
	    sp->xsysd_base.static_xdev_count,          // xdev_count
	    false,                                     // root_is_unbounded
	    &T_stage_local,                            // T_stage_local
	    true,                                      // per_app_local_spaces
	    &sp->xso);                                 // out_xso
	assert(xret == XRT_SUCCESS);
}

static xrt_result_t
sdl_is_system_available(struct xrt_instance *xinst, bool *out_available)
{
	XRT_TRACE_MARKER();

	assert(out_available != NULL);

	*out_available = true;

	return XRT_SUCCESS;
}

void
sdl_instance_init(struct sdl_program *sp)
{
	sp->xinst_base.create_system = sdl_instance_create_system;
	sp->xinst_base.get_prober = sdl_instance_get_prober;
	sp->xinst_base.destroy = sdl_instance_destroy;
	sp->xinst_base.is_system_available = sdl_is_system_available;
}

xrt_result_t
xrt_instance_create(struct xrt_instance_info *ii, struct xrt_instance **out_xinst)
{
	u_trace_marker_init();

	struct sdl_program *sp = sdl_program_plus_create();

	*out_xinst = &sp->xinst_base;

	return XRT_SUCCESS;
}
