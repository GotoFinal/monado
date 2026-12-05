// Copyright 2022-2023, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Default implementation helpers for @ref xrt_system_devices.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup base
 */

#pragma once

#include "xrt/xrt_frame.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_system_context.h"
#include "xrt/xrt_tracking.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xrt_session_event_sink;

/*!
 * Helper struct to manage devices by implementing the @ref xrt_system_devices.
 *
 * Registered with @ref xrt_system_context on allocation; teardown destroys all
 * of the @ref xrt_device and then destroys all nodes in the
 * @ref xrt_frame_context.
 *
 * @ingroup base
 */
struct b_system_devices
{
	struct xrt_system_devices base;

	//! System node for coordinated teardown.
	struct xrt_system_node node;

	//! Optional frame context for visual tracking.
	struct xrt_frame_context xfctx;

	//! Optional shared tracking origin, initialized by the allocate functions.
	struct xrt_tracking_origin origin;
};

/*!
 * Small inline helper to cast from @ref xrt_system_devices.
 *
 * @ingroup base
 */
static inline struct b_system_devices *
b_system_devices(struct xrt_system_devices *xsysd)
{
	return (struct b_system_devices *)xsysd;
}

/*!
 * Allocates an empty @ref b_system_devices to be filled in by the caller and
 * registers it with @p xsctx for teardown.
 *
 * @param[out] out_bsysd Pointer to receive the allocated system devices.
 *
 * @ingroup base
 */
xrt_result_t
b_system_devices_allocate(struct xrt_system_context *xsctx, struct b_system_devices **out_bsysd);

/*!
 * Destroys all devices and clears out the frame context, doesn't free the
 * struct itself, useful for code embedding the system devices struct into
 * other objects where it's not the first member or C++ classes.
 *
 * @ingroup base
 */
void
b_system_devices_close(struct xrt_system_devices *xsysd);


/*
 *
 * Static helper.
 *
 */

/*!
 * Helper struct to manage devices by implementing the @ref xrt_system_devices,
 * this has only static device roles.
 *
 * @ingroup base
 */
struct b_system_devices_static
{
	struct b_system_devices base;

	//! Is automatically returned.
	struct xrt_system_roles cached;

	//! Tracks usage of device features.
	struct xrt_reference feature_use[XRT_DEVICE_FEATURE_MAX_ENUM];
};

/*!
 * Small inline helper to cast from @ref xrt_system_devices.
 *
 * @ingroup base
 */
static inline struct b_system_devices_static *
b_system_devices_static(struct xrt_system_devices *xsysd)
{
	return (struct b_system_devices_static *)xsysd;
}

/*!
 * Allocates an empty @ref b_system_devices_static to be filled in by the caller
 * and registers it with @p xsctx for teardown.
 *
 * @param[out] out_bsysds Pointer to receive the allocated system devices.
 *
 * @ingroup base
 */
xrt_result_t
b_system_devices_static_allocate(struct xrt_system_context *xsctx, struct b_system_devices_static **out_bsysds);

/*!
 * Finalizes the static struct with the given input devices, the system devices
 * will always return these devices for the left and right role. This function
 * must be called before @ref xrt_system_devices_get_roles is called.
 *
 * The @ref xrt_system_devices::static_roles must be set before calling this,
 * as it also fills in @ref xrt_system_devices::supported from them.
 *
 * The tracking origins of all of the static devices must already have been
 * initialized with an ID, see @ref u_tracking_origin_init. This is checked.
 *
 * @ingroup base
 */
xrt_result_t
b_system_devices_static_finalize(struct b_system_devices_static *bsysds,
                                 struct xrt_device *left,
                                 struct xrt_device *right,
                                 struct xrt_device *gamepad);

#ifdef __cplusplus
}
#endif
