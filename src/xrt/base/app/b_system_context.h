// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Base implementation of @ref xrt_system_context.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup base
 */

#pragma once

#include "xrt/xrt_system_context.h"

#include "os/os_threading.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


/*!
 * Maximum number of nodes a @ref b_system_context can hold, adding more nodes
 * fails with @ref XRT_ERROR_SYSTEM_CONTEXT_LIMIT_REACHED.
 *
 * @ingroup base
 */
#define B_SYSTEM_CONTEXT_MAX_NODES (4096)

/*!
 * Lifecycle state of a @ref b_system_context.
 *
 * @ingroup base
 */
enum b_system_context_state
{
	//! Normal operation; node mutations and change sections are allowed.
	B_SYSTEM_CONTEXT_STATE_RUNNING = 0,
	//! Teardown started; waiting for active change sections to finish.
	B_SYSTEM_CONTEXT_STATE_DRAINING,
	//! All change sections drained; running break_apart and destroy.
	B_SYSTEM_CONTEXT_STATE_BREAKING_APART,
};

/*!
 * Base implementation of @ref xrt_system_context.
 *
 * Intended to be embedded in a system implementation and initialized/finalized
 * via @ref b_system_context_init and @ref b_system_context_fini.
 *
 * @ingroup base
 * @implements xrt_system_context
 */
struct b_system_context
{
	struct xrt_system_context base;

	struct os_mutex mutex;
	struct os_cond cond;

	enum b_system_context_state state;
	uint32_t change_count;

	struct xrt_system_node **nodes;
	size_t node_count;
	size_t node_capacity;
};

/*!
 * Initialize a @ref b_system_context struct.
 *
 * Zeroes the struct, initializes synchronization primitives, and sets up the
 * @ref xrt_system_context interface callbacks.
 *
 * @param bsctx Pointer to the struct to initialize.
 *
 * @return true on success, false if synchronization initialization failed.
 *
 * @public @memberof b_system_context
 * @ingroup base
 */
XRT_NONNULL_ALL bool
b_system_context_init(struct b_system_context *bsctx);

/*!
 * Finalize a @ref b_system_context struct and tear down all registered nodes.
 *
 * Transitions from `RUNNING` to `DRAINING`, waits until all active change
 * sections call @ref xrt_system_context_change_leave, transitions to
 * `BREAKING_APART`, then invokes `break_apart` on every registered node in LIFO
 * order followed by `destroy` on every registered node in LIFO order. Finally
 * releases internal storage and synchronization primitives.
 *
 * @param bsctx Pointer to the initialized struct to finalize.
 *
 * @public @memberof b_system_context
 * @ingroup base
 */
XRT_NONNULL_ALL void
b_system_context_fini(struct b_system_context *bsctx);


#ifdef __cplusplus
}
#endif
